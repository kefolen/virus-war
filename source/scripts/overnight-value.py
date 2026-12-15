"""Run progressively larger CPU experiments, keeping a finished model at each stage."""

import argparse
import ctypes
import json
from datetime import datetime, timedelta
from pathlib import Path
import subprocess
import sys
import time


RECORD_BYTES = 198
SCRIPTS = Path(__file__).resolve().parent


class RunStopped(Exception):
    pass


def write_status(path, **values):
    temp = path.with_suffix('.tmp')
    temp.write_text(json.dumps(values, indent=2) + '\n', encoding='utf-8')
    temp.replace(path)


def do_work(command, deadline, stop_file):
    start = time.monotonic()
    if stop_file.exists() or datetime.now(deadline.tzinfo) >= deadline:
        raise RunStopped('stop requested or budget expired')
    with subprocess.Popen([str(item) for item in command]) as child:
        while True:
            try:
                code = child.wait(timeout=2)
                break
            except subprocess.TimeoutExpired:
                if stop_file.exists() or datetime.now(deadline.tzinfo) >= deadline:
                    child.terminate()
                    child.wait()
                    raise RunStopped('stop requested or budget expired')
    if code:
        raise subprocess.CalledProcessError(code, command)
    return time.monotonic() - start


def next_total(pairs, last_delta, data_seconds, fit_seconds, budget):
    proposed = pairs * (4 if pairs < 64_000 else 2)
    data_cost = data_seconds / last_delta
    fit_cost = fit_seconds / pairs
    # Generating a shard scales with new games; fitting uses the full dataset.
    feasible = int((budget * 0.8 + data_cost * pairs) / (data_cost + fit_cost))
    target = min(proposed, (feasible // 100) * 100)
    return target if target - pairs >= max(500, pairs // 8) else pairs


def run(args, until):
    out = args.out.resolve()
    data = out / 'data'
    models = out / 'models'
    status_path = out / 'status.json'
    stop_file = out / 'stop.request'
    data.mkdir(parents=True, exist_ok=True)
    if status_path.exists() or any(data.glob('*.bin')):
        raise ValueError('This directory already contains an experiment. Use a fresh --out directory.')

    started = datetime.now(until.tzinfo)
    reserve = min(35 * 60, max(90, 0.13 * (until - started).total_seconds()))
    fit_deadline = until - timedelta(seconds=reserve)
    manifest = dict(
        started=started.isoformat(), until=until.isoformat(), threads=args.threads,
        seed=args.seed, samples_per_game=args.samples, batch_size=args.batch_size,
        epochs_per_stage=args.epochs, final_reserve_seconds=reserve,
        generator=str(args.generator.resolve()), holdout_groups=1000,
    )
    write_status(out / 'config.json', **manifest)

    stage = 0
    pairs = 0
    target = 1000
    completed = 0
    records = 0
    training_done = False

    def status(phase, **extra):
        write_status(
            status_path, phase=phase, stage=stage, completed_stages=completed,
            pairs=pairs, games=2 * pairs, records=records, until=until.isoformat(),
            updated=datetime.now(until.tzinfo).isoformat(), **extra,
        )
        print(f'{datetime.now(until.tzinfo).isoformat(timespec="seconds")} {phase}: stage={stage} pairs={pairs}', flush=True)

    trainer = [sys.executable, '-u', SCRIPTS / 'train-value.py', '--data-dir', data,
               '--out', models, '--epochs', args.epochs, '--batch-size', args.batch_size,
               '--threads', args.threads, '--seed', args.seed]

    try:
        while target > pairs:
            stage += 1
            delta = target - pairs
            path = data / f'{stage:03d}.bin'
            partial = path.with_suffix('.partial')
            status('generating', target_pairs=target)
            try:
                data_seconds = do_work([
                    args.generator, '--pairs', delta, '--offset', pairs, '--seed', args.seed,
                    '--workers', args.threads, '--beam', min(9, args.beam + stage - 1),
                    '--samples', args.samples, '--output', partial,
                ], fit_deadline, stop_file)
            except RunStopped:
                if stop_file.exists():
                    raise
                break
            size = partial.stat().st_size
            if size == 0 or size % RECORD_BYTES:
                raise ValueError(f'Invalid training shard: {partial}')
            partial.replace(path)
            records += size // RECORD_BYTES
            pairs = target
            status('training')
            try:
                command = [*trainer, '--stage', stage]
                if completed:
                    command.append('--resume')
                fit_seconds = do_work(command, fit_deadline, stop_file)
            except RunStopped:
                if stop_file.exists():
                    raise
                break
            completed = stage
            status('stage_complete', data_seconds=data_seconds, fit_seconds=fit_seconds)
            remaining = (fit_deadline - datetime.now(until.tzinfo)).total_seconds()
            target = next_total(pairs, delta, data_seconds, fit_seconds, max(0, remaining))

        training_done = True
        if (models / 'cnn.pt').exists():
            status('heldout')
            do_work([*trainer, '--stage', stage, '--final-test'], until, stop_file)
            if args.match_library and args.match_library.is_file():
                status('playing_matches')
                do_work([
                    sys.executable, '-u', SCRIPTS / 'match-value.py', '--library', args.match_library,
                    '--checkpoints', models, '--out', out / 'matches.json', '--pairs', args.match_pairs,
                    '--threads', args.threads, '--seed', args.seed ^ 0x51FEED,
                ], until, stop_file)
        status('complete', cnn_saved=(models / 'cnn.pt').exists())
    except RunStopped as error:
        status('stopped', reason=str(error), cnn_saved=(models / 'cnn.pt').exists())
    except Exception as error:
        status('failed', reason=str(error), training_done=training_done)
        raise


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--generator', type=Path, required=True)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--until', required=True, help='ISO 8601 deadline with UTC offset')
    parser.add_argument('--threads', type=int, default=16)
    parser.add_argument('--seed', type=int, default=42)
    parser.add_argument('--samples', type=int, default=16)
    parser.add_argument('--beam', type=int, default=4)
    parser.add_argument('--epochs', type=int, default=3)
    parser.add_argument('--batch-size', type=int, default=1024)
    parser.add_argument('--match-library', type=Path)
    parser.add_argument('--match-pairs', type=int, default=64)
    args = parser.parse_args()
    until = datetime.fromisoformat(args.until)
    if until.tzinfo is None or until <= datetime.now(until.tzinfo):
        parser.error('--until must be a future deadline with a UTC offset')
    if not args.generator.is_file():
        parser.error('--generator must be a compiled training_data executable')
    if min(args.threads, args.samples, args.beam, args.epochs, args.batch_size, args.match_pairs) <= 0:
        parser.error('worker and experiment sizes must be positive')

    wake = None
    if sys.platform == 'win32':
        wake = ctypes.windll.kernel32.SetThreadExecutionState
        wake.argtypes = [ctypes.c_uint32]
        wake.restype = ctypes.c_uint32
        print('Windows idle sleep inhibition:', 'active' if wake(0x80000001) else 'unavailable', flush=True)
    try:
        run(args, until)
    finally:
        if wake:
            wake(0x80000000)


if __name__ == '__main__':
    main()
