"""Tune the Virus War evaluation weights with paired matches in the native arena."""

import argparse
import contextlib
import datetime as dt
import hashlib
import json
import os
import random
import subprocess
import time
from pathlib import Path


BASELINE = (1.2, 0.0, 0.0)
LIMITS = (10.0, 8.0, 4.0)
SCALES = (1.4, 1.1, 0.35)
NAMES = ("capture", "material", "space")
STOP_FILENAME = "stop.request"


class DeadlineReached(Exception):
    pass


def utc_now():
    return dt.datetime.now(dt.timezone.utc)


def write_json(path, data):
    temporary = path.with_suffix(".tmp")
    with temporary.open("w", encoding="utf-8") as output:
        json.dump(data, output, indent=2)
        output.write("\n")
        output.flush()
        os.fsync(output.fileno())
    temporary.replace(path)


@contextlib.contextmanager
def lock_run(path):
    with path.open("a+b") as handle:
        if os.name == "nt":
            import msvcrt

            handle.seek(0)
            lock = lambda: msvcrt.locking(handle.fileno(), msvcrt.LK_NBLCK, 1)
        else:
            import fcntl

            lock = lambda: fcntl.flock(handle, fcntl.LOCK_EX | fcntl.LOCK_NB)
        try:
            lock()
        except OSError as error:
            raise RuntimeError(f"The run directory is already in use: {path.parent}") from error
        yield


def match_seed(seed, tag, heldout=False):
    digest = hashlib.blake2s(f"{seed}/{tag}".encode(), digest_size=4).digest()
    value = int.from_bytes(digest, "little") & 0x7fff_ffff
    return value | 0x8000_0000 if heldout else value


def policy_argument(bot):
    if isinstance(bot, str):
        return bot
    return ",".join(format(weight, ".5g") for weight in bot)


def match(args, a, b, pairs, seed, limit):
    remaining = limit - time.monotonic()
    if remaining <= 0:
        raise DeadlineReached
    command = [str(args.arena), "--pairs", str(pairs), "--seed", str(seed),
               "--workers", str(args.workers), "--beam", str(args.beam),
               "--a", policy_argument(a), "--b", policy_argument(b)]
    started = time.monotonic()
    try:
        result = subprocess.run(command, capture_output=True, text=True, encoding="utf-8",
                                errors="replace", timeout=min(args.arena_timeout, remaining),
                                creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
    except subprocess.TimeoutExpired as error:
        if remaining <= args.arena_timeout:
            raise DeadlineReached from error
        raise RuntimeError(f"Arena exceeded {args.arena_timeout:g} seconds for {pairs} pairs") from error
    if result.returncode:
        raise RuntimeError(f"Arena exited with code {result.returncode}: {result.stderr.strip()}")
    data = json.loads(result.stdout)
    counts = [data[key] for key in ("wins", "draws", "losses")]
    if not all(type(value) is int and value >= 0 for value in counts) or sum(counts) != 2 * pairs:
        raise RuntimeError(f"Invalid arena counts for {pairs} pairs: {data}")
    if data["games"] != 2 * pairs:
        raise RuntimeError(f"Invalid arena game total: {data}")
    return {**data, "seed": seed, "score": (counts[0] + 0.5 * counts[1]) / sum(counts),
            "wall_seconds": time.monotonic() - started}


def population(size, champion, parents, seed, generation):
    rng = random.Random(match_seed(seed, f"evolution/{generation}"))
    candidates = list(dict.fromkeys((champion, BASELINE, *parents)))[:size]
    if generation == 0:
        for weights in ((2.0, 0.6, 0.0), (1.2, 0.0, 0.35), (2.0, 1.0, 0.3)):
            if len(candidates) < size and weights not in candidates:
                candidates.append(weights)
    parent_pool = (champion, *parents)
    breadth = max(0.25, 1 / (1 + 0.08 * generation) ** 0.5)
    while len(candidates) < size:
        if rng.random() < 0.2:
            raw = [bound * rng.random() ** 2 for bound in LIMITS]
        else:
            first, second = rng.choices(parent_pool, k=2)
            fraction = rng.random()
            raw = [fraction * x + (1 - fraction) * y + rng.gauss(0, breadth * scale)
                   for x, y, scale in zip(first, second, SCALES)]
        child = tuple(round(min(bound, max(0.0, weight)), 4) for weight, bound in zip(raw, LIMITS))
        if child not in candidates:
            candidates.append(child)
    return candidates


def generation_result(args, generation, champion, parents, limit):
    opponents = [("mobility", BASELINE), ("capture", "capture")]
    if champion != BASELINE:
        opponents.append(("incumbent", champion))
    rows = []
    for weights in population(args.population, champion, parents, args.seed, generation):
        matches = {}
        for name, opponent in opponents:
            if (args.out / STOP_FILENAME).exists():
                raise DeadlineReached
            matches[name] = match(args, weights, opponent, args.pairs,
                                  match_seed(args.seed, f"train/{generation}/{name}"), limit)
        points = sum(2 * row["wins"] + row["draws"] for row in matches.values())
        rows.append({"weights": weights, "points_x2": points, "matches": matches})
    rows.sort(key=lambda row: row["points_x2"], reverse=True)
    return rows


def run(args, deadline):
    manifest_path = args.out / "manifest.json"
    checkpoint_path = args.out / "checkpoint.json"
    config = {key: getattr(args, key) for key in ("seed", "population", "pairs", "beam")}
    config.update(version=1, features=NAMES, baseline=BASELINE,
                  arena_sha256=hashlib.sha256(args.arena.read_bytes()).hexdigest())
    config = json.loads(json.dumps(config))
    if manifest_path.exists():
        if not args.resume:
            raise RuntimeError("Run already exists. Use --resume or a fresh --out directory.")
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        if manifest["config"] != config:
            raise RuntimeError("Arena binary or search configuration differs from the manifest")
    else:
        write_json(manifest_path, {"started_at": utc_now().isoformat(), "config": config})

    if checkpoint_path.exists():
        state = json.loads(checkpoint_path.read_text(encoding="utf-8"))
    else:
        state = {"next_generation": 0, "champion": BASELINE, "parents": [], "training_games": 0,
                 "slowest_batch_seconds": 0.0}
        write_json(checkpoint_path, state)
    print(json.dumps({"event": "started", "until": args.until.isoformat(), "workers": args.workers,
                      "next_generation": state["next_generation"], "out": str(args.out)}), flush=True)

    while args.generations is None or state["next_generation"] < args.generations:
        remaining = deadline - time.monotonic()
        reserve = max(5, 6 * state["slowest_batch_seconds"] * args.final_pairs / args.pairs)
        limit = deadline - min(reserve, (deadline - args.started) / 3)
        if remaining <= 0 or time.monotonic() >= limit or (args.out / STOP_FILENAME).exists():
            break
        generation = state["next_generation"]
        champion = tuple(state["champion"])
        parents = [tuple(row) for row in state["parents"]]
        try:
            rows = generation_result(args, generation, champion, parents, limit)
        except DeadlineReached:
            break
        batches = [result for row in rows for result in row["matches"].values()]
        winner = rows[0]
        summary = {"event": "generation", "generation": generation, "champion": winner["weights"],
                   "matches": winner["matches"], "evaluated": len(rows), "at": utc_now().isoformat()}
        state = {"next_generation": generation + 1, "champion": winner["weights"],
                 "parents": [row["weights"] for row in rows[:3]],
                 "training_games": state["training_games"] + sum(row["games"] for row in batches),
                 "slowest_batch_seconds": max(state["slowest_batch_seconds"],
                                              max(row["wall_seconds"] for row in batches)),
                 "last_generation": summary}
        write_json(checkpoint_path, state)
        with (args.out / "progress.jsonl").open("a", encoding="utf-8") as progress:
            progress.write(json.dumps({**summary, "candidates": rows}) + "\n")
        print(json.dumps({**summary, "training_games": state["training_games"]}), flush=True)

    if (args.out / STOP_FILENAME).exists():
        reason = "stop_requested"
    elif args.generations is not None and state["next_generation"] >= args.generations:
        reason = "generation_limit"
    else:
        reason = "deadline"
    final = {"status": "running", "reason": reason, "champion": dict(zip(NAMES, state["champion"])),
             "completed_generations": state["next_generation"], "training_games": state["training_games"],
             "pairs_per_matchup": args.final_pairs, "heldout": {}}
    final_path = args.out / "final.json"
    write_json(final_path, final)
    for label, a, b, seed_tag in (
        ("champion_vs_mobility", state["champion"], BASELINE, "vs-mobility"),
        ("champion_vs_capture", state["champion"], "capture", "vs-capture"),
        ("baseline_vs_capture", BASELINE, "capture", "vs-capture"),
    ):
        try:
            final["heldout"][label] = match(args, a, b, args.final_pairs,
                                            match_seed(args.seed, seed_tag, heldout=True), deadline)
        except DeadlineReached:
            break
        write_json(final_path, final)
    final.update(status="complete" if len(final["heldout"]) == 3 else "deadline",
                 finished_at=utc_now().isoformat())
    write_json(final_path, final)
    print(json.dumps({"event": "finished", **final}), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--arena", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--until", required=True, type=dt.datetime.fromisoformat,
                        help="timezone-aware ISO 8601 deadline")
    parser.add_argument("--workers", type=int, default=8)
    parser.add_argument("--seed", type=int, default=42)
    parser.add_argument("--population", type=int, default=12)
    parser.add_argument("--pairs", type=int, default=32)
    parser.add_argument("--beam", type=int, default=3)
    parser.add_argument("--generations", type=int)
    parser.add_argument("--final-pairs", type=int, default=128)
    parser.add_argument("--arena-timeout", type=float, default=180)
    parser.add_argument("--resume", action="store_true")
    args = parser.parse_args()
    args.arena = args.arena.resolve(strict=True)
    args.out = args.out.resolve()
    if args.until.utcoffset() is None or args.until <= utc_now():
        parser.error("--until must be a future datetime with an explicit timezone")
    if min(args.workers, args.pairs, args.beam, args.final_pairs) < 1 or args.population < 2:
        parser.error("worker, beam and pair counts must be positive and population at least two")
    if args.arena_timeout <= 0 or (args.generations is not None and args.generations < 1):
        parser.error("timeout and generation limit must be positive")
    args.started = time.monotonic()
    deadline = args.started + (args.until - utc_now()).total_seconds()
    args.out.mkdir(parents=True, exist_ok=True)
    with lock_run(args.out / "run.lock"):
        run(args, deadline)


if __name__ == "__main__":
    main()
