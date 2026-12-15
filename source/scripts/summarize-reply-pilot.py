"""Summarize paired full-turn matches and the independent shortlist audit."""

from collections import Counter, defaultdict
import json
from pathlib import Path
from random import Random
from statistics import mean
import sys


def rows(path):
    with path.open(encoding='utf-8-sig') as source:
        return [json.loads(line) for line in source if line.strip()]


def percentile(sorted_values, p):
    if not sorted_values:
        return None
    index = (len(sorted_values) - 1) * p
    left = int(index)
    return sorted_values[left] + (index - left) * (sorted_values[min(left + 1, len(sorted_values) - 1)] - sorted_values[left])


def point(winner, side):
    if winner not in (1, 2, 3):
        raise ValueError(f'Invalid winner {winner}')
    return 0.5 if winner == 3 else float(winner == side)


def scores(match):
    pairs = [(point(row['winner_b_x'], 1), point(row['winner_b_o'], 2)) for row in match]
    results = Counter(value for pair in pairs for value in pair)
    paired = [mean(pair) for pair in pairs]
    rng = Random(6219023)
    resampled = sorted(mean(rng.choices(paired, k=len(paired))) for _ in range(8000))
    return dict(pairs=len(pairs), games=2 * len(pairs), wins=results[1], draws=results[0.5],
                losses=results[0], score=mean(paired), ci95=[percentile(resampled,p) for p in (.025,.975)],
                points_b_x=mean(pair[0] for pair in pairs), points_b_o=mean(pair[1] for pair in pairs))


def timing(match, variant):
    each = [row[variant] for row in match]
    durations = sorted(x / 1000 for s in each for x in s['durations_us'])
    n = len(durations)
    result = dict(turns=n, mean_ms=mean(durations), p50_ms=percentile(durations,.5),
                  p95_ms=percentile(durations,.95), max_ms=durations[-1])
    if all('nodes' in stat for stat in each):
        result['nodes_per_turn'] = sum(stat['nodes'] for stat in each) / n
    count_fields = (
        'cutoffs', 'overruns', 'overruns_1ms', 'tactical_replies', 'diverse_replies',
        'turns_with_tactical_replies', 'turns_with_diverse_replies',
    )
    for field in count_fields:
        if all(field in stat for stat in each):
            result[field] = sum(stat[field] for stat in each)
    if any('depth_counts' in s for s in each):
        depth_counts = Counter()
        for stat in each:
            counts = stat.get('depth_counts', [])
            if sum(counts) != stat['turns']:
                raise ValueError(f'Missing completed-depth telemetry for {variant}')
            for depth, count in enumerate(counts):
                depth_counts[depth] += count
        result['depth_counts'] = [depth_counts[depth] for depth in range(max(depth_counts) + 1)]
    if any('changed_after_reply' in s for s in each):
        total_changes = 0
        for stat in each:
            changes = stat.get('changed_after_reply')
            if type(changes) is not int or not 0 <= changes <= stat['turns']:
                raise ValueError(f'Invalid post-reply change count for {variant}')
            total_changes += changes
        result['changed_after_reply'] = total_changes
    return result


def match_summary(match):
    by_family = defaultdict(list)
    for row in match:
        by_family[row['family']].append(row)
    return {**scores(match), 'by_family': {key:scores(group) for key,group in sorted(by_family.items())},
            'timing': {variant:timing(match,variant) for variant in ('a','b')}}


def audit_slice(data):
    decisions = [x for x in data if x['bypass'] is None]
    winning = [x for x in decisions if x['exact_win_count']]
    defensible = [x for x in decisions if x['exact_safe_count']]
    result = dict(positions=len(data), evaluated=len(decisions),
                  forced=len(data) - len(decisions),
                  with_best_ref_win=sum(x['best_ref'] == 1e9 for x in decisions),
                  exact_win_positions=len(winning), exact_safe_positions=len(defensible),
                  exact_win_all=sum(bool(x['exact_win_count']) for x in data))
    for key in ('top4','top8'):
        regret = sorted(x[key]['regret'] for x in decisions if x[key]['regret'] is not None)
        near = sum(x[key]['within_one'] for x in decisions)
        result[key] = dict(near=near, recall=near/len(decisions) if decisions else None,
                           missed_exact_wins=sum(not x[key]['has_exact_win'] for x in winning),
                           missed_exact_safety=sum(not x[key]['has_exact_safe'] for x in defensible),
                           regret_median=percentile(regret,.5), regret_p90=percentile(regret,.9),
                           finite_regrets=len(regret))
    return result


def audit_summary(data):
    natural = {'early','contact','late'}
    by_family = defaultdict(list)
    for row in data:
        by_family[row['family']].append(row)
    return dict(natural=audit_slice([x for x in data if x['family'] in natural]),
                curated=audit_slice([x for x in data if x['family'] not in natural]),
                by_family={key:audit_slice(group) for key,group in sorted(by_family.items())})


def checked_rows(path, starts):
    data = rows(path)
    expected = [line.split()[0] for line in starts.read_text(encoding='utf-8-sig').splitlines() if line.strip()]
    if sorted(row['id'] for row in data) != sorted(expected):
        raise ValueError(f'Incomplete or inconsistent results: {path}')
    return data


def main():
    root = Path(sys.argv[1])
    result = {'matches': {}, 'audits': {}}
    for path in sorted(root.glob('match-*ms.jsonl')):
        result['matches'][path.stem] = match_summary(checked_rows(path, root/'match-starts.tsv'))
    for name in ('audit','audit-wide'):
        path = root/f'{name}.jsonl'
        if path.is_file():
            result['audits'][name] = audit_summary(checked_rows(path, root/'audit-starts.tsv'))
    report = json.dumps(result, indent=2) + '\n'
    (root/'summary.json').write_text(report, encoding='utf-8')
    print(report, end='')


if __name__ == '__main__':
    main()
