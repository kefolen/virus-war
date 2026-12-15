"""Select diverse third-turn positions for slower, paired opening matches."""

import argparse
from collections import defaultdict
import json
from pathlib import Path


def rows(path):
    with path.open(encoding='utf-8-sig') as source:
        return [json.loads(line) for line in source if line.strip()]


def transpose(board):
    return tuple(board[(index % 10) * 10 + index // 10] for index in range(100))


def after_placements(board, actions):
    # X has only placements at the third turn of every non-pass opening.
    if len(actions) != 3 or len(set(actions)) != 3 or any(not 0 <= cell < 100 or board[cell] for cell in actions):
        return None
    after = list(board)
    for cell in actions:
        after[cell] = 1
    return tuple(after)


def shortlist(parents, children, scores, played):
    by_parent = defaultdict(dict)
    by_board = {}
    for child in children.values():
        board = child['board']
        by_board[tuple(board)] = child['id']
        by_board[transpose(board)] = child['id']
        for edge in child['parents']:
            if edge['id'] in parents:
                by_parent[edge['id']].setdefault(child['id'], set(edge['actions']))

    decisions = {}
    for pid, parent in parents.items():
        choices = by_parent[pid]
        ranked = sorted(choices, key=lambda cid: (-scores[cid]['score_x'], cid))
        pool = ranked[:32]
        selected = {}

        def add(cid, reason):
            if cid in choices:
                selected.setdefault(cid, []).append(reason)

        def add_actions(actions, reason):
            after = after_placements(parent['board'], actions)
            if after is not None:
                add(by_board.get(after), reason)

        add(ranked[0], 'best-after-one-reply')
        best_rollout = max(pool, key=lambda cid: (2 * scores[cid]['rollout_x'] + scores[cid]['rollout_draw'],
                                                 scores[cid]['score_x']))
        add(best_rollout, 'best-fast-playout-within-top-32')
        game = played.get(pid, {}).get('game_b_x', {})
        add_actions(game.get('actions', [])[:3], 'current-bot-played-it')

        # Keep a different board footprint from the currently selected moves.
        for _ in range(4 - len(selected)):
            distinct = max((cid for cid in pool if cid not in selected),
                           key=lambda cid: (min(len(choices[cid] ^ choices[other]) for other in selected),
                                            scores[cid]['score_x']))
            add(distinct, 'different-placement-pattern-within-top-32')

        if ({i for i, mark in enumerate(parent['board']) if mark == 1} == {0, 11, 22} and
                {i for i, mark in enumerate(parent['board']) if mark == 2} == {77, 88, 99}):
            add_actions([33, 44, 45], 'recorded-exposed-opening')
            add_actions([33, 24, 42], 'recorded-safer-opening')
            add_actions([33, 42, 51], 'safe-flank-alternative')

        decisions[pid] = {'legal_positions': len(ranked), 'selected': selected}
    return decisions


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('run', type=Path)
    parser.add_argument('--played', type=Path, required=True)
    args = parser.parse_args()
    run = args.run
    parents = {p['id']: p for p in rows(run / 'enum/two-turn.jsonl') if p['standard'] and not p['outcome']}
    children = {p['id']: p for p in rows(run / 'enum/three-turn.jsonl') if p['standard'] and not p['outcome']}
    scores = {p['id']: p for p in rows(run / 'playouts/three-all-fast.jsonl')}
    played = {p['id']: p for p in rows(args.played)}
    choices = shortlist(parents, children, scores, played)
    ids = sorted({cid for choice in choices.values() for cid in choice['selected']})
    with (run / 'three-shortlist.tsv').open('w', encoding='utf-8', newline='\n') as target:
        for cid in ids:
            p = children[cid]
            row = [cid, 'third-shortlist', p['turn'], p['steps'], int(p['passed']), *p['board']]
            target.write('\t'.join(map(str, row)) + '\n')
    (run / 'three-shortlist.json').write_text(json.dumps(choices, indent=2) + '\n', encoding='utf-8')
    print(f'{len(ids)} distinct positions selected across {len(parents)} standard first-two-turn openings.')


if __name__ == '__main__':
    main()
