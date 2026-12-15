"""Serve full turns from the native search bots and saved CNN over JSON lines."""

import argparse
import json
from pathlib import Path
from runpy import run_path
import sys
import traceback

import numpy as np
import torch


SHORTLIST = 8
SEARCH_PROFILES = {
    'hybrid': (25, 250, 'duel_hybrid'),
    'alpha-beta': (1000, 1000, 'duel_alpha_beta'),
    'opening-wide-combined': (2500, 2500, 'duel_opening_wide_combined_adaptive'),
    'opening-exact-captures': (10000, 10000, 'duel_opening_exact_captures'),
}


def choose_actions(request, lib, model, buffers, cnn_action):
    bot = request.get('bot')
    board = request.get('board')
    turn, steps, passed = (request.get(field) for field in ('turn', 'steps', 'passed'))
    profile = SEARCH_PROFILES.get(bot) if isinstance(bot, str) else None
    if bot != 'cnn' and profile is None:
        raise ValueError('Unknown bot')
    if (not isinstance(board, list) or len(board) != 100 or
            any(type(cell) is not int or not -2 <= cell <= 2 for cell in board)):
        raise ValueError('Invalid board')
    if (type(turn) is not int or turn not in (1, 2) or type(steps) is not int or not 0 <= steps <= 2
            or type(passed) is not bool or steps and passed):
        raise ValueError('Invalid turn context')
    if profile is not None:
        default, limit, symbol = profile
        budget = request.get('budgetMs', default)
        if type(budget) is not int or not 1 <= budget <= limit:
            raise ValueError(f'Invalid {bot} budget')
        search = getattr(lib, symbol, None)
        if search is None and bot == 'opening-wide-combined' and budget <= 1000:
            search = getattr(lib, 'duel_opening_wide_combined', None)
        if search is None:
            raise ValueError(f'Native library does not support {bot}')

    cells = np.array(board, dtype=np.int8)
    context = np.array([turn, steps, passed], dtype=np.uint8)
    state = lib.duel_create(cells.ctypes.data, context.ctypes.data)
    if not state:
        raise ValueError('Native engine rejected the position')
    try:
        if profile is not None:
            if not search(state, budget, 42):
                raise RuntimeError(f'Native {bot} turn failed')
        else:
            for _ in range(3 - steps):
                cnn_action(lib, state, model, buffers, SHORTLIST)
                if lib.duel_outcome(state) or lib.duel_turn(state) != turn:
                    break
        if not lib.duel_outcome(state) and lib.duel_turn(state) == turn:
            raise RuntimeError('Bot did not finish its turn')
        actions = np.empty(3, dtype=np.int16)
        count = lib.duel_history(state, actions.ctypes.data, len(actions))
        if not 1 <= count <= 3 - steps:
            raise RuntimeError('Invalid native turn history')
        return actions[:count].tolist()
    finally:
        lib.duel_destroy(state)


def reply(message):
    print(json.dumps(message, separators=(',', ':')), flush=True)


@torch.inference_mode()
def serve(args):
    torch.set_num_threads(1)
    torch.set_num_interop_threads(1)
    policy = run_path(str(Path(__file__).with_name('cnn-hybrid.py')))
    lib = policy['load_library'](args.library)
    search_symbols = [symbol for _, _, symbol in SEARCH_PROFILES.values()]
    search_symbols.append('duel_opening_wide_combined')
    for symbol in search_symbols:
        search = getattr(lib, symbol, None)
        if search is not None:
            search.argtypes = lib.duel_hybrid.argtypes
            search.restype = lib.duel_hybrid.restype
    model = policy['load_model']('cnn', args.checkpoint)
    records = np.zeros(SHORTLIST, dtype=policy['RECORD_DTYPE'])
    buffers = (records, np.empty(SHORTLIST, np.int32), np.empty(SHORTLIST, np.float32),
               np.empty(SHORTLIST, np.float32))
    for size in range(1, SHORTLIST + 1):
        model(*policy['input_tensors'](records[:size], 'cnn')).softmax(dim=1)

    profiles = [bot for bot, (_, _, symbol) in SEARCH_PROFILES.items() if getattr(lib, symbol, None) is not None]
    reply({'ready': True, 'profiles': [*profiles, 'cnn']})
    for line in sys.stdin:
        request_id = None
        try:
            request = json.loads(line)
            if not isinstance(request, dict):
                raise ValueError('Expected a JSON object')
            request_id = request.get('id')
            actions = choose_actions(request, lib, model, buffers, policy['cnn_action'])
            result = {'id': request_id, 'actions': actions}
        except ValueError as error:
            result = {'id': request_id, 'error': str(error)}
        except Exception:
            traceback.print_exc()
            result = {'id': request_id, 'error': 'Bot could not complete the turn'}
        reply(result)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--library', required=True, type=Path)
    parser.add_argument('--checkpoint', required=True, type=Path)
    serve(parser.parse_args())


if __name__ == '__main__':
    main()
