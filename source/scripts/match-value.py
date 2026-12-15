"""Evaluate short neural reranking matches against the same manual candidates."""

import argparse
import ctypes
import json
import time
from pathlib import Path

import numpy as np
import torch

from value_models import RECORD_DTYPE, input_tensors, load_model


def library(path):
    lib = ctypes.CDLL(str(path.resolve()))
    address = ctypes.c_void_p
    integer = ctypes.c_int
    lib.value_match_create.argtypes = [integer, ctypes.c_uint, integer]
    lib.value_match_create.restype = address
    lib.value_match_destroy.argtypes = [address]
    lib.value_match_destroy.restype = None
    lib.value_match_prepare.argtypes = [address] * 6 + [integer]
    lib.value_match_prepare.restype = integer
    lib.value_match_apply.argtypes = [address] * 2
    lib.value_match_apply.restype = integer
    lib.value_match_result.argtypes = [address] * 2
    lib.value_match_result.restype = None
    return lib


@torch.inference_mode()
def run(lib, kind, model, pairs, seed, shortlist, batch_size):
    session = lib.value_match_create(pairs, seed, shortlist)
    if not session:
        raise RuntimeError("Could not initialize match session")

    capacity = 2 * pairs * shortlist
    records = np.empty(capacity, dtype=RECORD_DTYPE)
    games = np.empty(capacity, dtype=np.int32)
    actions = np.empty(capacity, dtype=np.int32)
    signs = np.empty(capacity, dtype=np.float32)
    exact = np.empty(capacity, dtype=np.float32)
    choices = np.empty(2 * pairs, dtype=np.int32)
    result = np.empty(3, dtype=np.int32)
    samples = decisions = 0
    inference_seconds = 0.0
    started = time.perf_counter()

    try:
        while True:
            rows = lib.value_match_prepare(session, records.ctypes.data, games.ctypes.data,
                                           actions.ctypes.data, signs.ctypes.data, exact.ctypes.data, capacity)
            if rows < 0:
                raise RuntimeError("Native arena could not prepare candidates")
            if not rows:
                break

            starts = np.r_[0, np.flatnonzero(games[1:rows] != games[:rows - 1]) + 1]
            ends = np.r_[starts[1:], rows]
            selected = starts
            if model is not None:
                values = exact[:rows].copy()
                approximate = np.flatnonzero(np.isnan(values))
                infer_started = time.perf_counter()
                for offset in range(0, len(approximate), batch_size):
                    batch = approximate[offset:offset + batch_size]
                    boards, features = input_tensors(records[batch], kind)
                    probs = model(boards, features).softmax(dim=1)
                    values[batch] = signs[batch] * (probs[:, 2] - probs[:, 0]).numpy()
                inference_seconds += time.perf_counter() - infer_started
                samples += len(approximate)
                selected = [first + np.argmax(values[first:last]) for first, last in zip(starts, ends)]

            decisions += len(starts)
            choices.fill(-2)
            choices[games[starts]] = actions[selected]
            if not lib.value_match_apply(session, choices.ctypes.data):
                raise RuntimeError("Native arena rejected selected action")

        lib.value_match_result(session, result.ctypes.data)
        losses, draws, wins = map(int, result)
        if wins + draws + losses != pairs * 2:
            raise RuntimeError("Native arena returned an incomplete result")
    finally:
        lib.value_match_destroy(session)

    return {
        "kind": kind, "games": pairs * 2, "wins": wins, "draws": draws, "losses": losses,
        "score": (wins + draws / 2) / (pairs * 2), "decisions": decisions,
        "network_samples": samples, "inference_seconds": inference_seconds,
        "wall_seconds": time.perf_counter() - started,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--library", required=True, type=Path)
    parser.add_argument("--checkpoints", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--pairs", type=int, default=24)
    parser.add_argument("--threads", type=int, default=16)
    parser.add_argument("--seed", type=int, default=398704267)
    parser.add_argument("--shortlist", type=int, default=4)
    parser.add_argument("--batch-size", type=int, default=256)
    parser.add_argument("--models", nargs="+", choices=("cnn", "mlp", "linear", "manual"),
                        default=("cnn", "mlp", "linear", "manual"))
    args = parser.parse_args()
    if (not 1 <= args.pairs <= 4096 or not 1 <= args.shortlist <= 16 or args.threads < 1 or args.batch_size < 1
            or not 0 <= args.seed < 2 ** 32):
        parser.error("Invalid match or resource parameters")

    torch.set_num_threads(args.threads)
    torch.set_num_interop_threads(1)
    lib = library(args.library)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    tmp = args.out.with_suffix(args.out.suffix + ".partial")
    report = {
        "protocol": "paired openings, neural value reranks manual one-action shortlist",
        "seed": args.seed, "pairs": args.pairs, "shortlist": args.shortlist, "results": [],
    }
    for kind in args.models:
        model = None if kind == "manual" else load_model(kind, args.checkpoints / (kind + ".pt"))
        if model is not None:
            model.eval()
        metrics = run(lib, kind, model, args.pairs, args.seed, args.shortlist, args.batch_size)
        report["results"].append(metrics)
        tmp.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        tmp.replace(args.out)
        print(json.dumps(metrics), flush=True)


if __name__ == "__main__":
    main()
