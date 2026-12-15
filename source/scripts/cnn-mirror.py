"""Play fixed-checkpoint CNN mirror games and save complete, replayable traces."""

import argparse
import ctypes
import json
import time
from pathlib import Path

import numpy as np
import torch

from value_models import RECORD_DTYPE, input_tensors, load_model


BOARD_CELLS = 100
TRACE_STRIDE = 4 * BOARD_CELLS + 3
NEAR_BEST = 0.04
INFERENCE_BATCH = 256


def library(path):
    lib = ctypes.CDLL(str(path.resolve()))
    address = ctypes.c_void_p
    integer = ctypes.c_int
    lib.mirror_create.argtypes = [integer, integer, address, address]
    lib.mirror_create.restype = address
    lib.mirror_prepare.argtypes = [address] * 6 + [integer]
    lib.mirror_prepare.restype = integer
    lib.mirror_apply.argtypes = [address] * 2
    lib.mirror_apply.restype = integer
    lib.mirror_history.argtypes = [address] * 4 + [integer]
    lib.mirror_history.restype = integer
    lib.mirror_destroy.argtypes = [address]
    lib.mirror_destroy.restype = None
    return lib


def read_starts(path):
    starts = []
    seen = set()
    with path.open(encoding="utf-8") as stream:
        for line_number, line in enumerate(stream, 1):
            if not line.strip():
                continue
            start = json.loads(line)
            board = start.get("board", [])
            turn, steps, passed = start.get("turn"), start.get("steps"), start.get("passed")
            if (len(board) != BOARD_CELLS or any(type(cell) is not int or not -2 <= cell <= 2 for cell in board)
                    or turn not in (1, 2) or steps not in (0, 1, 2) or passed not in (False, True)):
                raise ValueError(f"Invalid starting position on line {line_number}")
            if start["id"] in seen:
                raise ValueError(f"Duplicate game ID on line {line_number}")
            seen.add(start["id"])
            exploration = start.get("explore_decisions", 0)
            if type(exploration) is not int or exploration < 0:
                raise ValueError(f"Invalid exploration count on line {line_number}")
            starts.append(start)
    if not starts:
        raise ValueError("No starting positions")
    return starts


def select(values, exact, boundaries, games, exploration, random):
    selected = np.empty(len(boundaries) - 1, dtype=np.intp)
    for index, (first, end) in enumerate(zip(boundaries, boundaries[1:])):
        game = games[first]
        won = np.flatnonzero(exact[first:end] == 1.0)
        local = values[first:end]
        best = np.argmax(local)
        if len(won):
            best = won[0]
        elif exploration[game]:
            nearby = np.flatnonzero(local >= local[best] - NEAR_BEST)
            if len(nearby) > 1:
                best = random[game].choice(nearby)
        if exploration[game]:
            exploration[game] -= 1
        selected[index] = first + best
    return selected


@torch.inference_mode()
def play_chunk(lib, model, starts, shortlist, deadline):
    count = len(starts)
    boards = np.array([start["board"] for start in starts], dtype=np.int8)
    context = np.array([[row["turn"], row["steps"], row["passed"]] for row in starts], dtype=np.uint8)
    session = lib.mirror_create(count, shortlist, boards.ctypes.data, context.ctypes.data)
    if not session:
        raise RuntimeError("Native arena rejected the starting positions")

    capacity = count * shortlist
    records = np.empty(capacity, dtype=RECORD_DTYPE)
    games = np.empty(capacity, dtype=np.int32)
    actions = np.empty(capacity, dtype=np.int32)
    signs = np.empty(capacity, dtype=np.float32)
    exact = np.empty(capacity, dtype=np.float32)
    choices = np.empty(count, dtype=np.int32)
    traces = np.empty((count, TRACE_STRIDE), dtype=np.int16)
    lengths = np.empty(count, dtype=np.int32)
    outcomes = np.empty(count, dtype=np.int32)
    exploration = [row.get("explore_decisions", 0) for row in starts]
    random = {i: np.random.default_rng(row.get("seed", 0))
              for i, row in enumerate(starts) if exploration[i]}

    try:
        while time.perf_counter() < deadline:
            rows = lib.mirror_prepare(session, records.ctypes.data, games.ctypes.data,
                                      actions.ctypes.data, signs.ctypes.data, exact.ctypes.data, capacity)
            if rows < 0:
                raise RuntimeError("Native arena could not prepare moves")
            if not rows:
                break
            values = exact[:rows].copy()
            approximate = np.flatnonzero(np.isnan(values))
            for start in range(0, len(approximate), INFERENCE_BATCH):
                batch = approximate[start:start + INFERENCE_BATCH]
                planes, features = input_tensors(records[batch], "cnn")
                probabilities = model(planes, features).softmax(dim=1)
                values[batch] = signs[batch] * (probabilities[:, 2] - probabilities[:, 0]).numpy()

            boundaries = np.r_[0, np.flatnonzero(games[1:rows] != games[:rows - 1]) + 1, rows]
            selected = select(values, exact, boundaries, games, exploration, random)
            choices.fill(-2)
            choices[games[selected]] = actions[selected]
            if not lib.mirror_apply(session, choices.ctypes.data):
                raise RuntimeError("Native arena rejected a selected move")
        if not lib.mirror_history(session, traces.ctypes.data, lengths.ctypes.data,
                                  outcomes.ctypes.data, TRACE_STRIDE):
            raise RuntimeError("Native arena could not read the replays")
    finally:
        lib.mirror_destroy(session)

    return [dict(row, moves=traces[index, :lengths[index]].tolist(), outcome=int(outcomes[index]))
            for index, row in enumerate(starts) if outcomes[index]]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--library", required=True, type=Path)
    parser.add_argument("--checkpoint", required=True, type=Path)
    parser.add_argument("--starts", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--threads", type=int, default=8)
    parser.add_argument("--shortlist", type=int, default=4)
    parser.add_argument("--chunk-size", type=int, default=256)
    parser.add_argument("--max-seconds", type=float, default=600)
    args = parser.parse_args()
    if args.threads < 1 or not 1 <= args.shortlist <= 16 or not 1 <= args.chunk_size <= 32768:
        parser.error("invalid thread, shortlist or chunk size")
    if not np.isfinite(args.max_seconds) or args.max_seconds <= 0:
        parser.error("--max-seconds must be finite and positive")

    started = time.perf_counter()
    deadline = started + args.max_seconds
    torch.set_num_threads(args.threads)
    torch.set_num_interop_threads(1)
    starts = read_starts(args.starts)
    model = load_model("cnn", args.checkpoint)
    lib = library(args.library)
    written = 0
    args.out.parent.mkdir(parents=True, exist_ok=True)
    with args.out.open("x", encoding="utf-8") as stream:
        for offset in range(0, len(starts), args.chunk_size):
            if time.perf_counter() >= deadline:
                break
            chunk = starts[offset:offset + args.chunk_size]
            results = play_chunk(lib, model, chunk, args.shortlist, deadline)
            stream.writelines(json.dumps(row, ensure_ascii=False, separators=(",", ":")) + "\n" for row in results)
            stream.flush()
            written += len(results)
            print(json.dumps({"complete": written, "requested": len(starts),
                              "elapsed_seconds": round(time.perf_counter() - started, 3)}), flush=True)


if __name__ == "__main__":
    main()
