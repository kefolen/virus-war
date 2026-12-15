"""CPU value models and collation for the native self-play record format."""

import numpy as np
import torch
from torch import nn


RECORD_DTYPE = np.dtype([
    ("group", "<u4"), ("label", "u1"), ("steps_used", "u1"),
    ("passed", "u1"), ("reserved", "u1"), ("board", "i1", (100,)),
    ("own_targets", "u1", (13,)), ("enemy_targets", "u1", (13,)),
    ("features", "<f4", (16,)),
])
MODEL_KINDS = ("cnn", "mlp", "linear")


class BoardValue(nn.Module):
    def __init__(self):
        super().__init__()
        self.conv = nn.Sequential(
            nn.Conv2d(6, 16, 3, padding=1), nn.ReLU(),
            nn.Conv2d(16, 16, 3, padding=1), nn.ReLU(),
            nn.Conv2d(16, 16, 3, padding=1), nn.ReLU(),
        )
        self.head = nn.Sequential(nn.Linear(34, 32), nn.ReLU(), nn.Linear(32, 3))

    def forward(self, planes, features):
        grid = self.conv(planes)
        return self.head(torch.cat((grid.mean((2, 3)), grid.amax((2, 3)), features[:, -2:]), dim=1))


class FeatureValue(nn.Module):
    def __init__(self, hidden):
        super().__init__()
        self.head = (
            nn.Sequential(nn.Linear(16, 32), nn.ReLU(), nn.Linear(32, 16), nn.ReLU(), nn.Linear(16, 3))
            if hidden else nn.Linear(16, 3)
        )

    def forward(self, planes, features):
        return self.head(features)


def model_for(kind):
    if kind == "cnn":
        return BoardValue().to(memory_format=torch.channels_last)
    if kind in ("mlp", "linear"):
        return FeatureValue(kind == "mlp")
    raise ValueError(f"Unknown value model {kind!r}")


def input_tensors(records, kind):
    features = torch.from_numpy(np.array(records["features"], dtype=np.float32, order="C", copy=True))
    if kind != "cnn":
        return None, features
    board = records["board"]
    own_targets = np.unpackbits(records["own_targets"], axis=1, count=100, bitorder="little")
    enemy_targets = np.unpackbits(records["enemy_targets"], axis=1, count=100, bitorder="little")
    channels = np.stack((board == 1, board == 2, board == -1, board == -2, own_targets, enemy_targets), axis=-1)
    images = torch.from_numpy(channels.astype(np.float32, copy=False).reshape(-1, 10, 10, 6))
    return images.permute(0, 3, 1, 2), features


def load_model(kind, path):
    checkpoint = torch.load(path, map_location="cpu", weights_only=True)
    if checkpoint["kind"] != kind:
        raise ValueError(f"Expected {kind} weights, got {checkpoint['kind']!r}")
    model = model_for(kind)
    model.load_state_dict(checkpoint["model"])
    return model.eval()


def export_onnx(kind, checkpoint, output):
    model = load_model(kind, checkpoint)
    features = torch.zeros(1, 16)
    if kind == "cnn":
        names = ["planes", "features"]
        inputs = (torch.zeros(1, 6, 10, 10).to(memory_format=torch.channels_last), features)
    else:
        names = ["features"]
        inputs = (None, features)
    temporary = output.with_name(output.name + ".tmp")
    torch.onnx.export(
        model, inputs, temporary, input_names=names, output_names=["logits"],
        dynamic_axes={name: {0: "batch"} for name in (*names, "logits")}, opset_version=17, dynamo=False,
    )
    temporary.replace(output)
