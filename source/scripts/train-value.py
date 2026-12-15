"""Fit value models to native-game records with fixed opening-level holdouts."""

import argparse
import json
from pathlib import Path
from time import perf_counter

import numpy as np
import torch
from torch.nn import functional as F

from value_models import MODEL_KINDS, RECORD_DTYPE, export_onnx, input_tensors, load_model, model_for


class Records:
    def __init__(self, directory, holdout_groups):
        paths = sorted(directory.glob("*.bin"))
        if not paths:
            raise ValueError(f"No .bin data shards in {directory}")
        self.signature = []
        self.shards = []
        self.ends = []
        splits = {name: [] for name in ("train", "validation", "test")}
        offset = 0
        for path in paths:
            stat = path.stat()
            if not stat.st_size or stat.st_size % RECORD_DTYPE.itemsize:
                raise ValueError(f"Invalid record count in {path}")
            self.signature.append([path.name, stat.st_size, stat.st_mtime_ns])
            shard = np.memmap(path, mode="r", dtype=RECORD_DTYPE)
            self.shards.append(shard)
            for start in range(0, len(shard), 65536):
                chunk = shard[start:start + 65536]
                group = chunk["group"]
                if (np.any(chunk["label"] > 2) or np.any(chunk["steps_used"] > 2)
                        or np.any(chunk["passed"] > 1) or not np.isfinite(chunk["features"]).all()):
                    raise ValueError(f"Invalid WDL label, board context or feature in {path}")
                test = (group < holdout_groups) & (group % 10 < 2)
                validation = (group < holdout_groups) & (group % 10 >= 2) & (group % 10 < 4)
                for name, mask in (("train", ~(test | validation)), ("validation", validation), ("test", test)):
                    splits[name].append(np.flatnonzero(mask) + offset + start)
            offset += len(shard)
            self.ends.append(offset)
        self.indices = {name: np.concatenate(chunks) for name, chunks in splits.items()}
        self.counts = {name: len(indices) for name, indices in self.indices.items()}
        if not all(self.counts.values()):
            raise ValueError(f"Each split needs at least one record: {self.counts}")

    def take(self, indices):
        result = np.empty(len(indices), dtype=RECORD_DTYPE)
        shards = np.searchsorted(self.ends, indices, side="right")
        for shard_index in np.unique(shards):
            mask = shards == shard_index
            start = self.ends[shard_index - 1] if shard_index else 0
            result[mask] = self.shards[shard_index][indices[mask] - start]
        return result

    def batches(self, indices, size, kind):
        for start in range(0, len(indices), size):
            records = self.take(indices[start:start + size])
            planes, features = input_tensors(records, kind)
            yield planes, features, torch.from_numpy(records["label"].astype(np.int64))


def atomic_json(path, obj):
    temp = path.with_name(path.name + ".tmp")
    temp.write_text(json.dumps(obj, indent=2) + "\n", encoding="utf-8")
    temp.replace(path)


def atomic_checkpoint(path, checkpoint):
    temp = path.with_name(path.name + ".tmp")
    torch.save(checkpoint, temp)
    temp.replace(path)


def log(out, event):
    line = json.dumps(event)
    with (out / "progress.jsonl").open("a", encoding="utf-8") as stream:
        stream.write(line + "\n")
    print(line, flush=True)


@torch.inference_mode()
def evaluate(model, data, split, batch_size, kind):
    model.eval()
    loss = brier = point_brier = 0.0
    confusion = torch.zeros(9, dtype=torch.int64)
    count = data.counts[split]
    for planes, features, labels in data.batches(data.indices[split], batch_size, kind):
        logits = model(planes, features)
        loss += F.cross_entropy(logits, labels, reduction="sum").item()
        probability = torch.softmax(logits, dim=1)
        targets = F.one_hot(labels, 3)
        brier += ((probability - targets) ** 2).sum().item()
        score = probability[:, 2] + 0.5 * probability[:, 1]
        point_brier += ((score - 0.5 * labels) ** 2).sum().item()
        confusion += torch.bincount(3 * labels + logits.argmax(dim=1), minlength=9)
    confusion = confusion.reshape(3, 3)
    observed = confusion.sum(dim=1)
    recall = [val / n if n else None for val, n in zip(confusion.diag().tolist(), observed.tolist())]
    return {"samples": count, "log_loss": loss / count, "brier": brier / count,
            "point_brier": point_brier / count, "accuracy": confusion.trace().item() / count,
            "majority_accuracy": observed.max().item() / count,
            "labels_loss_draw_win": observed.tolist(), "recall_loss_draw_win": recall,
            "confusion": confusion.tolist()}


def train_epoch(model, optimizer, data, batch_size, kind, rng):
    model.train()
    loss_sum = 0.0
    order = rng.permutation(data.indices["train"])
    for planes, features, labels in data.batches(order, batch_size, kind):
        optimizer.zero_grad(set_to_none=True)
        loss = F.cross_entropy(model(planes, features), labels)
        loss.backward()
        optimizer.step()
        loss_sum += loss.detach().item() * len(labels)
    return loss_sum / len(order)


def train_model(args, data, kind):
    start = perf_counter()
    kind_index = MODEL_KINDS.index(kind)
    torch.manual_seed(args.seed + kind_index)
    model = model_for(kind)
    optimizer = torch.optim.AdamW(model.parameters(), lr=1e-3, weight_decay=1e-4)
    best_path = args.out / f"{kind}.pt"
    latest_path = args.out / f"{kind}.state.pt"
    stage_best_path = args.out / f"stage-{args.stage}-{kind}.pt"
    settings = {"seed": args.seed, "batch_size": args.batch_size, "holdout_groups": args.holdout_groups}
    first_epoch = 1
    latest = torch.load(latest_path, weights_only=True, map_location="cpu") if latest_path.exists() else None
    if latest is not None and latest["stage"] >= args.stage:
        if not args.resume or latest["stage"] != args.stage:
            raise ValueError(f"{kind} already has a checkpoint for stage {latest['stage']}; use --resume for that stage")
        if latest["shards"] != data.signature or latest["settings"] != settings:
            raise ValueError(f"Data shards or training settings changed during stage {args.stage} of {kind}")
        model.load_state_dict(latest["model"])
        optimizer.load_state_dict(latest["optimizer"])
        best = latest["best"]
        first_epoch = latest["epoch"] + 1
        # Reconcile the public checkpoint if the previous process stopped during export.
        atomic_checkpoint(stage_best_path, best)
        atomic_checkpoint(best_path, best)
    else:
        trained = False
        if best_path.exists():
            previous = torch.load(best_path, weights_only=True, map_location="cpu")
            model.load_state_dict(previous["model"])
            trained = previous.get("trained", previous["epoch"] > 0)
        best = {"kind": kind, "stage": args.stage, "epoch": 0,
                "trained": trained,
                "validation": evaluate(model, data, "validation", args.batch_size, kind),
                "model": {key: tensor.detach().clone() for key, tensor in model.state_dict().items()}}
        atomic_checkpoint(stage_best_path, best)
        atomic_checkpoint(best_path, best)
        log(args.out, {"event": "initial_validation", "stage": args.stage, "kind": kind,
                       "epoch": 0, "validation": best["validation"]})

    for epoch in range(first_epoch, args.epochs + 1):
        epoch_start = perf_counter()
        rng = np.random.default_rng(np.random.SeedSequence([args.seed, args.stage, kind_index, epoch]))
        loss = train_epoch(model, optimizer, data, args.batch_size, kind, rng)
        validation = evaluate(model, data, "validation", args.batch_size, kind)
        if not np.isfinite(loss) or not np.isfinite(validation["log_loss"]):
            raise ValueError(f"Nonfinite loss in {kind} at epoch {epoch}")
        improved = not best.get("trained", best["epoch"] > 0) or validation["log_loss"] < best["validation"]["log_loss"]
        if improved:
            best = {"kind": kind, "stage": args.stage, "epoch": epoch, "trained": True, "validation": validation,
                    "model": {key: tensor.detach().clone() for key, tensor in model.state_dict().items()}}
        latest = {"kind": kind, "stage": args.stage, "epoch": epoch, "model": model.state_dict(),
                  "optimizer": optimizer.state_dict(), "best": best, "shards": data.signature, "settings": settings}
        atomic_checkpoint(latest_path, latest)
        if improved:
            atomic_checkpoint(stage_best_path, best)
            atomic_checkpoint(best_path, best)
        log(args.out, {"event": "epoch", "stage": args.stage, "kind": kind, "epoch": epoch,
                       "train_log_loss": loss, "validation": validation, "best_epoch": best["epoch"],
                       "seconds": perf_counter() - epoch_start})

    return {"best_epoch": best["epoch"], "validation": best["validation"], "seconds": perf_counter() - start}


def parse_args():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data-dir", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--stage", type=int, required=True)
    parser.add_argument("--epochs", type=int, default=4)
    parser.add_argument("--batch-size", type=int, default=512)
    parser.add_argument("--threads", type=int, default=16)
    parser.add_argument("--seed", type=int, default=42)
    parser.add_argument("--holdout-groups", type=int, default=1000)
    parser.add_argument("--resume", action="store_true", help="Continue an incomplete stage from the last epoch")
    parser.add_argument("--final-test", action="store_true", help="Evaluate saved best models on untouched test openings")
    parser.add_argument("--onnx", action="store_true", help="Export the saved best weights as ONNX after the run")
    args = parser.parse_args()
    if min(args.stage, args.epochs, args.batch_size, args.threads, args.holdout_groups) < 1 or not 0 <= args.seed < 2**32:
        parser.error("Stage, epochs, batch size, threads and holdout groups must be positive; seed must fit uint32")
    return args


def main():
    args = parse_args()
    start = perf_counter()
    torch.set_num_threads(args.threads)
    torch.set_num_interop_threads(1)
    args.out.mkdir(parents=True, exist_ok=True)
    data = Records(args.data_dir, args.holdout_groups)
    if args.final_test:
        metrics = {}
        for kind in MODEL_KINDS:
            path = args.out / f"{kind}.pt"
            if path.is_file():
                start_model = perf_counter()
                metrics[kind] = evaluate(load_model(kind, path), data, "test", args.batch_size, kind)
                metrics[kind]["seconds"] = perf_counter() - start_model
        if not metrics:
            raise ValueError(f"No trained value models in {args.out}")
        report = {"event": "heldout", "stage": args.stage, "samples": data.counts,
                  "models": metrics, "seconds": perf_counter() - start}
        atomic_json(args.out / "heldout.json", report)
    else:
        report = {"event": "stage", "stage": args.stage, "samples": data.counts, "models": {}}
        log(args.out, {"event": "stage_start", "stage": args.stage, "samples": data.counts,
                       "threads": args.threads, "shards": data.signature})
        for kind in MODEL_KINDS:
            report["models"][kind] = train_model(args, data, kind)
            report["seconds"] = perf_counter() - start
            atomic_json(args.out / f"stage-{args.stage}.json", report)
    log(args.out, report)
    if args.onnx:
        for kind in report["models"]:
            export_onnx(kind, args.out / f"{kind}.pt", args.out / f"{kind}.onnx")


if __name__ == "__main__":
    main()
