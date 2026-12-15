"""Build a searchable opening book from an exact graph and arena playouts."""

import argparse
from collections import Counter, defaultdict
from pathlib import Path
import json


LAYERS = ('one-turn.jsonl', 'two-turn.jsonl', 'three-turn.jsonl')
PASS = [-1]
FAST_REGIMEN = 'beam-2-mobility-tempo'


def load_json(path):
    return json.loads(path.read_text(encoding='utf-8-sig'))


def read_jsonl(path):
    with path.open(encoding='utf-8-sig') as stream:
        for line in stream:
            if line.strip():
                yield json.loads(line)


def position_key(node):
    board = ''.join(str(cell + 2) for cell in node['board'])
    return f"{board}/{node['turn']}/{node['steps']}/{int(node['passed'])}/{node['outcome']}"


def coordinate(cell):
    if cell == -1:
        return 'пас'
    return f"{'ABCDEFGHIJ'[cell % 10]}{cell // 10 + 1}"


def move_text(actions):
    return '–'.join(map(coordinate, actions))


def outcome_code(value):
    return 3 if value == 'draw' else value


def graph(directory):
    root = load_json(directory / 'root.json')
    counts = load_json(directory / 'counts.json')
    by_id = {root['id']: root}
    children = defaultdict(list)
    for layer in counts['layers']:
        ply = layer['ply']
        rows = list(read_jsonl(directory / LAYERS[ply - 1]))
        if len(rows) != layer['canonical']:
            raise ValueError(f'Unexpected count in opening layer {ply}')
        for node in rows:
            if node['id'] in by_id or node['ply'] != ply:
                raise ValueError(f"Duplicate node or invalid ply {node['id']}")
            if not node['parents']:
                raise ValueError(f"Opening node has no parent {node['id']}")
            by_id[node['id']] = node
            for edge in node['parents']:
                parent = by_id.get(edge['id'])
                if parent is None or parent['ply'] != ply - 1 or parent['outcome']:
                    raise ValueError(f"Invalid parent {edge['id']} for {node['id']}")
                children[edge['id']].append({
                    'position': node['id'], 'actions': edge['actions'], 'transpose': edge['transpose'],
                })
    return root['id'], counts, by_id, children


def verify_start_ids(path, nodes):
    ids = set()
    for line in path.read_text(encoding='utf-8-sig').splitlines():
        if not line.strip():
            continue
        identity, _, turn, steps, passed, *board = line.split()
        if identity in ids or identity not in nodes or nodes[identity]['outcome']:
            raise ValueError(f'Invalid start {identity} in {path}')
        node = nodes[identity]
        fields = [node['turn'], node['steps'], int(node['passed']), *node['board']]
        if [int(turn), int(steps), int(passed), *map(int, board)] != fields:
            raise ValueError(f'Position mismatch for {identity} in {path}')
        ids.add(identity)
    return ids


def playouts(manifests, nodes):
    regimens = {}
    batches = []
    evidence = defaultdict(lambda: defaultdict(Counter))
    seen = set()
    for path in manifests:
        manifest = load_json(path)
        for job in manifest['jobs']:
            budget = job.get('budget_ms', manifest.get('budget_ms', 500))
            budget_b = job.get('budget_b_ms', budget)
            policies = job['a'], job['b']
            key = policies, budget, budget_b, manifest['arena']
            regimen = regimens.setdefault(key, {
                'id': f'r{len(regimens) + 1}', 'a': policies[0], 'b': policies[1],
                'budgetMsA': budget, 'budgetMsB': budget_b, 'arena': manifest['arena'],
            })
            result_path = path.parent / job['out']
            seed = job.get('seed', manifest.get('seed', 42))
            batch = {
                'regimen': regimen['id'], 'seed': seed, 'workers': job.get('workers', manifest.get('workers', 8)),
                'manifest': path.name, 'starts': job['starts'], 'results': job['out'],
                'status': 'pending', 'positions': 0, 'games': 0,
            }
            batches.append(batch)
            if not result_path.exists():
                continue
            expected = verify_start_ids(path.parent / job['starts'], nodes)
            actual = set()
            counters = Counter()
            standard = Counter()
            with_pass = Counter()
            for row in read_jsonl(result_path):
                identity = row['id']
                if identity in actual or identity not in expected:
                    raise ValueError(f'Invalid result {identity} in {result_path}')
                actual.add(identity)
                pair = row['winner_b_x'], row['winner_b_o']
                if any(winner not in (1, 2, 3) for winner in pair):
                    raise ValueError(f'Invalid outcome in {result_path} for {identity}')
                if policies[0] == policies[1] and budget == budget_b and row.get('same_path') is True:
                    if pair[0] != pair[1]:
                        raise ValueError(f'Identical replay paths with different winners for {identity}')
                    pair = pair[:1]
                sample = key, identity, seed
                if sample in seen:
                    continue
                seen.add(sample)
                evidence[identity][regimen['id']].update(pair)
                counters.update(pair)
                (standard if nodes[identity]['standard'] else with_pass).update(pair)
            if actual != expected:
                raise ValueError(f'Incomplete recorded results in {result_path}')
            batch.update(status='complete', positions=len(actual), games=counters.total(), summary=score(counters),
                         byPrefix={'standard': score(standard), 'withPass': score(with_pass)})
    return list(regimens.values()), batches, evidence


def add_fast_rollouts(path, seed, evidence, nodes):
    ids = set()
    tallies = Counter()
    standard = Counter()
    with_pass = Counter()
    games_per_position = set()
    for row in read_jsonl(path):
        identity = row['id']
        node = nodes.get(identity)
        if identity in ids or node is None or node['ply'] != 3 or node['outcome']:
            raise ValueError(f'Invalid fast rollout position {identity} in {path}')
        ids.add(identity)
        counts = [row[key] for key in ('rollout_x', 'rollout_o', 'rollout_draw')]
        if any(type(count) is not int or count < 0 for count in counts) or not sum(counts):
            raise ValueError(f'Invalid fast rollout outcome counts for {identity}')
        counter = Counter(dict(enumerate(counts, start=1)))
        evidence[identity][FAST_REGIMEN].update(counter)
        tallies.update(counter)
        (standard if node['standard'] else with_pass).update(counter)
        games_per_position.add(counter.total())
    return {'regimen': FAST_REGIMEN, 'seed': seed, 'source': path.name, 'positions': len(ids),
            'nonterminalThirdPlyPositions': sum(node['ply'] == 3 and not node['outcome'] for node in nodes.values()),
            'gamesPerPosition': sorted(games_per_position), 'summary': score(tallies),
            'byPrefix': {'standard': score(standard), 'withPass': score(with_pass)}}


def score(tally):
    sample_size = tally.total()
    return {'xWins': tally[1], 'draws': tally[3], 'oWins': tally[2], 'games': sample_size,
            'scoreX': (tally[1] + tally[3] / 2) / sample_size if sample_size else None}


def estimates(evidence, nodes):
    result = {}
    for identity, node in nodes.items():
        if node['outcome']:
            outcome = outcome_code(node['outcome'])
            result[identity] = {'exact': {'winner': outcome, 'scoreX': {1: 1.0, 2: 0.0, 3: 0.5}[outcome]}}
        elif identity in evidence:
            result[identity] = {'empirical': {r: score(tally) for r, tally in evidence[identity].items()}}
    return result


def estimate_for(values, position, regimen):
    value = values.get(position, {})
    return value.get('exact') or value.get('empirical', {}).get(regimen)


def rank_first_moves(root, children, values, regimen):
    ranking = []
    for first in children[root]:
        if first['actions'] == PASS or first['transpose']:
            continue
        # Keep both raw replies when they map to the same canonical state.
        replies = [dict(edge, estimate=estimate_for(values, edge['position'], regimen))
                   for edge in children[first['position']] if edge['actions'] != PASS]
        observed = [reply for reply in replies if reply['estimate'] is not None]
        observed.sort(key=lambda reply: (reply['estimate']['scoreX'], reply['actions']))
        coverage = len(observed) == len(replies) and bool(replies)
        scores = [reply['estimate']['scoreX'] for reply in observed]
        best_o = observed[0] if observed else None
        ranking.append({
            **first, 'nonPassReplies': len(replies), 'ratedReplies': len(observed), 'worstScoreX': min(scores) if coverage else None,
            'meanScoreX': sum(scores) / len(scores) if coverage else None,
            'minimumGamesPerReply': min((reply['estimate'].get('games', 0) for reply in observed), default=0),
            'bestReplyO': best_o, 'replies': replies,
        })
    return sorted(ranking, key=lambda r: (
        -(r['worstScoreX'] if r['worstScoreX'] is not None else -1),
        -(r['meanScoreX'] if r['meanScoreX'] is not None else -1), -r['ratedReplies'], r['actions'],
    ))


def third_turn_choices(nodes, children, values, regimen):
    output = {}
    for identity, node in nodes.items():
        if node['ply'] != 2 or node['outcome']:
            continue
        choices = [dict(edge, estimate=estimate_for(values, edge['position'], regimen))
                   for edge in children[identity] if edge['actions'] != PASS]
        observed = [choice for choice in choices if choice['estimate'] is not None]
        if observed:
            observed.sort(key=lambda s: (-s['estimate']['scoreX'], s['actions']))
            output[identity] = {'nonPassTurns': len(choices), 'ratedTurns': len(observed),
                                'ratedPositions': len({choice['position'] for choice in observed}), 'rated': observed}
    return output


def build(directory, manifests, fast_path=None, fast_seed=4201):
    root, counts, nodes, children = graph(directory)
    regimens, batches, evidence = playouts(manifests, nodes)
    fast = add_fast_rollouts(fast_path, fast_seed, evidence, nodes) if fast_path else None
    values = estimates(evidence, nodes)
    rankings = {r['id']: rank_first_moves(root, children, values, r['id']) for r in regimens}
    preferred = max(regimens, key=lambda r: (
        sum(item['worstScoreX'] is not None for item in rankings[r['id']]),
        sum(item['ratedReplies'] for item in rankings[r['id']]), min(r['budgetMsA'], r['budgetMsB']),
        sum(batch['games'] for batch in batches if batch['regimen'] == r['id']),
    ), default=None)
    index = {}
    positions = {}
    for identity, node in nodes.items():
        key = position_key(node)
        index.setdefault(key, []).append(identity)
        positions[identity] = {
            'positionKey': key, 'ply': node['ply'], 'toMove': node['turn'], 'standard': node['standard'],
            'history': node['history'], 'moves': children[identity], **values.get(identity, {}),
        }
    return {
        'schemaVersion': 1, 'root': root, 'coverage': counts, 'regimens': regimens, 'batches': batches,
        'positions': positions, 'positionIndex': index, 'firstMovesByRegimen': rankings,
        'preferredRanking': preferred['id'] if preferred else None,
        'thirdMovesByRegimen': {r['id']: third_turn_choices(nodes, children, values, r['id']) for r in regimens},
        'fastRollouts': fast,
        'scoreConvention': 'X win = 1, draw = 0.5, O win = 0. Empirical scores come from the indicated continuation regimen.',
        'lookup': 'Encode signed cells plus 2, followed by turn/steps/passed/outcome. Pick the lexicographically smaller of '
                  'the board and its diagonal transpose. positionIndex lists each matching ply. A move uses canonical '
                  'parent coordinates. A true transpose flag on the edge reflects the result to canonical child coordinates.',
    }


def percent(value):
    return '—' if value is None else f'{100 * value:.1f}%'.replace('.', ',')


def markdown(book):
    lines = ['# Дебютная книга «Войны вирусов»', '',
             'Очки считаются с точки зрения крестиков. Победа даёт 1, ничья даёт ½. '
             'Оценки основаны на доигрывании указанными ботами и зависят от выборки.',
             '', '| Полных ходов | Различных позиций | С учётом отражения | Без пасов |',
             '|---:|---:|---:|---:|']
    for layer in book['coverage']['layers']:
        lines.append(f"| {layer['ply']} | {layer['distinct']} | {layer['canonical']} | {layer['standardDistinct']} |")
    fast = book['fastRollouts']
    if fast:
        total = fast['summary']
        ordinary = fast['byPrefix']['standard']
        lines.extend(['', '## Быстрое доигрывание третьего хода', '',
                      f"`{fast['regimen']}`, seed {fast['seed']}. Проверено {fast['positions']} из "
                      f"{fast['nonterminalThirdPlyPositions']} нетерминальных позиций, всего {total['games']} партий. "
                      f"В {ordinary['games']} партиях с дебютом без пасов X набрал {percent(ordinary['scoreX'])} очков. "
                      'Оценка каждой позиции хранится отдельно от матча поисковых ботов.'])
    preferred = book['preferredRanking']
    if preferred:
        regimen = next(r for r in book['regimens'] if r['id'] == preferred)
        lines.extend(['', '## Первый ход крестиков', '',
                      f"Доигрывали `{regimen['a']}` и `{regimen['b']}` с лимитами {regimen['budgetMsA']} и "
                      f"{regimen['budgetMsB']} мс. Худший и средний результат учитывают все разные ответы без паса "
                      'при полном покрытии. Среднее даёт каждому ответу один голос, а зеркальные позиции делят результат доигрывания. '
                      'Ходы показаны в координатах '
                      'канонической позиции. Столбец «Партии» относится к указанному ответу.', '',
                      '| Ход X | Ответов с оценкой / всего | Худшее для X | Среднее для X | Ответ O с наименьшим счётом X | Партии |',
                      '|---|---:|---:|---:|---|---:|'])
        for row in book['firstMovesByRegimen'][preferred]:
            reply = row['bestReplyO']
            lines.append(f"| {move_text(row['actions'])} | {row['ratedReplies']}/{row['nonPassReplies']} | "
                         f"{percent(row['worstScoreX'])} | {percent(row['meanScoreX'])} | "
                         f"{move_text(reply['actions']) if reply else '—'} | {reply['estimate'].get('games', '—') if reply else '—'} |")
    for regimen_id, parents in book['thirdMovesByRegimen'].items():
        if not parents:
            continue
        regimen = next(r for r in book['regimens'] if r['id'] == regimen_id)
        lines.extend(['', '## Проверенные продолжения третьим ходом', '',
                      f"Доигрывание по режиму `{regimen['a']}` / `{regimen['b']}` "
                      f"({regimen['budgetMsA']} / {regimen['budgetMsB']} мс). "
                      'Сравнение относится к сыгранным продолжениям. Покрытие включает зеркальные варианты. '
                      'Первые двенадцать начальных позиций по покрытию приведены здесь, в JSON доступны остальные.', '',
                      '| X и O сыграли | Покрыто ходов / всего | Позиций доиграно | Лучший проверенный ход X | В–Н–П для X | Очки X |',
                      '|---|---:|---:|---|---:|---:|'])
        standard = [(parent, candidates) for parent, candidates in parents.items() if book['positions'][parent]['standard']]
        for parent, candidates in sorted(standard, key=lambda pair: (-pair[1]['ratedTurns'], pair[0]))[:12]:
            best = candidates['rated'][0]
            history = ' / '.join(map(move_text, book['positions'][parent]['history']))
            estimate = best['estimate']
            wdl = '–'.join(str(estimate[k]) for k in ('xWins', 'draws', 'oWins')) if 'games' in estimate else '—'
            lines.append(f"| {history} | {candidates['ratedTurns']}/{candidates['nonPassTurns']} | "
                         f"{candidates['ratedPositions']} | {move_text(best['actions'])} | {wdl} | {percent(estimate['scoreX'])} |")
    lines.extend(['', '## Доигрывания', '', 'В этой таблице учтены и старты с ранним пасом.', '',
                  '| Запись | Seed | Статус | Позиций | Партий | В–Н–П для X |',
                  '|---|---:|---|---:|---:|---:|'])
    for batch in book['batches']:
        summary = batch.get('summary', {})
        wdl = '–'.join(str(summary[k]) for k in ('xWins', 'draws', 'oWins')) if summary else '—'
        status = 'завершено' if batch['status'] == 'complete' else 'ожидается'
        lines.append(f"| `{batch['results']}` | {batch['seed']} | {status} | {batch['positions']} | {batch['games']} | {wdl} |")
    return '\n'.join(lines) + '\n'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--enum', type=Path, required=True, dest='enumeration')
    parser.add_argument('--manifest', type=Path, action='append', default=[])
    parser.add_argument('--fast-rollouts', type=Path)
    parser.add_argument('--fast-seed', type=int, default=4201)
    parser.add_argument('--out-dir', type=Path, required=True)
    args = parser.parse_args()
    book = build(args.enumeration, args.manifest, args.fast_rollouts, args.fast_seed)
    args.out_dir.mkdir(parents=True, exist_ok=True)
    (args.out_dir / 'opening-book.json').write_text(json.dumps(book, separators=(',', ':')) + '\n', encoding='utf-8')
    (args.out_dir / 'rankings.md').write_text(markdown(book), encoding='utf-8')
    completed = sum(batch['status'] == 'complete' for batch in book['batches'])
    print(f"{len(book['positions'])} positions, {completed} completed batches, {sum(batch['games'] for batch in book['batches'])} playouts")


if __name__ == '__main__':
    main()
