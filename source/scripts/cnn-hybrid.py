"""Compare the saved CNN policy and native hybrid search in paired games."""

import argparse
import ctypes
import json
from pathlib import Path
from time import perf_counter_ns

import numpy as np
import torch

from value_models import RECORD_DTYPE, input_tensors, load_model


BOARD_CELLS = 100
ACTION_LIMIT = 4 * BOARD_CELLS + 2
UINT32_MASK = 0xffffffff


def load_library(path):
    lib = ctypes.CDLL(str(path.resolve()))
    pointer, integer, unsigned = ctypes.c_void_p, ctypes.c_int, ctypes.c_uint
    bindings = {
        'create': ([pointer, pointer], pointer),
        'destroy': ([pointer], None),
        'turn': ([pointer], integer),
        'outcome': ([pointer], integer),
        'hybrid': ([pointer, unsigned, unsigned], integer),
        'prepare': ([pointer] * 5 + [integer], integer),
        'apply': ([pointer, integer], integer),
        'history': ([pointer, pointer, integer], integer),
    }
    for name, (args, result) in bindings.items():
        method = getattr(lib, f'duel_{name}')
        method.argtypes = args
        method.restype = result
    return lib


def read_starts(path):
    starts = []
    seen = set()
    for line in path.read_text(encoding='utf-8-sig').splitlines():
        if not line.strip():
            continue
        name, family, *numbers = line.split()
        turn, steps, passed, *board = map(int, numbers)
        if (name in seen or len(board) != BOARD_CELLS or any(not -2 <= mark <= 2 for mark in board)
                or turn not in (1, 2) or steps not in (0, 1, 2) or passed not in (0, 1) or steps and passed):
            raise ValueError(f'Invalid start {name}')
        seen.add(name)
        starts.append((name, family, np.array(board, dtype=np.int8), np.array([turn, steps, passed], dtype=np.uint8)))
    if not starts:
        raise ValueError('No starting positions')
    return starts


def mixed_seed(value):
    value = ((value ^ (value >> 16)) * 0x7feb352d) & UINT32_MASK
    value = ((value ^ (value >> 15)) * 0x846ca68b) & UINT32_MASK
    return value ^ (value >> 16)


def opening_seed(name, seed):
    value = 2166136261
    for byte in name.encode('utf-8'):
        value = ((value ^ byte) * 16777619) & UINT32_MASK
    return mixed_seed(value ^ seed)


def cnn_action(lib, state, model, buffers, shortlist):
    records, actions, signs, exact = buffers
    count = lib.duel_prepare(state, records.ctypes.data, actions.ctypes.data,
                             signs.ctypes.data, exact.ctypes.data, shortlist)
    if not 0 <= count <= shortlist:
        raise RuntimeError('Native CNN candidate selection failed')
    if not count:
        return

    values = exact[:count].copy()
    approximate = np.flatnonzero(np.isnan(values))
    if len(approximate):
        planes, features = input_tensors(records[approximate], 'cnn')
        probabilities = model(planes, features).softmax(dim=1)
        values[approximate] = signs[approximate] * (probabilities[:, 2] - probabilities[:, 0]).numpy()
    wins = np.flatnonzero(exact[:count] == 1.0)
    chosen = wins[0] if len(wins) else np.argmax(values)
    if not lib.duel_apply(state, int(actions[chosen])):
        raise RuntimeError('Native arena rejected the CNN action')


def play_game(lib, model, start, hybrid_side, args, buffers, timings):
    name, _, board, context = start
    state = lib.duel_create(board.ctypes.data, context.ctypes.data)
    if not state:
        raise RuntimeError(f'Native arena rejected {name}')
    salt = (0x38ef49eb, 0x94d049bb)[hybrid_side - 1]
    player_seed = mixed_seed(opening_seed(name, args.seed) ^ salt)
    try:
        for _ in range(ACTION_LIMIT + 1):
            winner = lib.duel_outcome(state)
            if winner:
                history = np.empty(ACTION_LIMIT, dtype=np.int16)
                count = lib.duel_history(state, history.ctypes.data, ACTION_LIMIT)
                if not 1 <= count <= ACTION_LIMIT or winner not in (1, 2, 3):
                    raise RuntimeError(f'Incomplete replay for {name}')
                return winner, history[:count].tolist()

            actor = lib.duel_turn(state)
            is_hybrid = actor == hybrid_side
            if is_hybrid:
                player_seed = (player_seed + 0x9e3779b9) & UINT32_MASK
                turn_seed = mixed_seed(player_seed)
            started = perf_counter_ns()
            if is_hybrid:
                if not lib.duel_hybrid(state, args.budget_ms, turn_seed):
                    raise RuntimeError(f'Native hybrid turn failed on {name}')
            else:
                for _ in range(3):
                    cnn_action(lib, state, model, buffers, args.shortlist)
                    if lib.duel_outcome(state) or lib.duel_turn(state) != actor:
                        break
            if not lib.duel_outcome(state) and lib.duel_turn(state) == actor:
                raise RuntimeError(f'Incomplete turn on {name}')
            timings['b' if is_hybrid else 'a'].append((perf_counter_ns() - started) // 1000)
        raise RuntimeError(f'Game on {name} exceeded the action bound')
    finally:
        lib.duel_destroy(state)


@torch.inference_mode()
def run(args):
    torch.set_num_threads(args.threads)
    torch.set_num_interop_threads(1)
    model = load_model('cnn', args.checkpoint)
    lib = load_library(args.library)
    starts = read_starts(args.starts)
    records = np.zeros(args.shortlist, dtype=RECORD_DTYPE)
    buffers = (records, np.empty(args.shortlist, np.int32), np.empty(args.shortlist, np.float32),
               np.empty(args.shortlist, np.float32))
    for size in range(1, args.shortlist + 1):
        model(*input_tensors(records[:size], 'cnn')).softmax(dim=1)

    args.out.parent.mkdir(parents=True, exist_ok=True)
    with args.out.open('x', encoding='utf-8') as output:
        for index, start in enumerate(starts):
            timings = {'a': [], 'b': []}
            # Reverse execution order on alternating pairs to balance warm caches.
            colors = (1, 2) if index % 2 == 0 else (2, 1)
            games = {side: play_game(lib, model, start, side, args, buffers, timings) for side in colors}
            row = {'id': start[0], 'family': start[1], 'winner_b_x': games[1][0], 'winner_b_o': games[2][0],
                   'moves_b_x': games[1][1], 'moves_b_o': games[2][1]}
            for bot, durations in timings.items():
                row[bot] = {'durations_us': durations, 'turns': len(durations)}
            output.write(json.dumps(row, separators=(',', ':')) + '\n')
            if (index + 1) % 8 == 0 or index + 1 == len(starts):
                output.flush()
                print(f'{index + 1}/{len(starts)} pairs, CNN top-{args.shortlist}, hybrid {args.budget_ms} ms', flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--library', required=True, type=Path)
    parser.add_argument('--checkpoint', required=True, type=Path)
    parser.add_argument('--starts', required=True, type=Path)
    parser.add_argument('--out', required=True, type=Path)
    parser.add_argument('--budget-ms', type=int, default=25)
    parser.add_argument('--shortlist', type=int, default=8)
    parser.add_argument('--threads', type=int, default=1)
    parser.add_argument('--seed', type=int, default=42)
    args = parser.parse_args()
    if not (1 <= args.budget_ms <= 1000 and 1 <= args.shortlist <= 16 and args.threads > 0
            and 0 <= args.seed <= UINT32_MASK):
        parser.error('Invalid budget, shortlist size, thread count or seed')
    run(args)


if __name__ == '__main__':
    main()
