#!/usr/bin/env python3
"""Converts Depth Anything V2 (metric, indoor, small) to the ncnn files the app uses.

    pip install torch==2.8.0 torchvision==0.23.0 transformers pnnx ncnn
    python tools/export_depth_model.py OUTPUT_DIRECTORY

The network is Apache-2.0 licensed:
https://huggingface.co/depth-anything/Depth-Anything-V2-Metric-Indoor-Small-hf
"""
import argparse
import os
import shutil
import tempfile

import numpy as np
import torch
from transformers import AutoModelForDepthEstimation, DepthAnythingConfig, DepthAnythingForDepthEstimation

SOURCE = "depth-anything/Depth-Anything-V2-Metric-Indoor-Small-hf"
NAME = "depth-anything-v2-metric-indoor-small"
# Multiples of 14 with the 4:3 shape of the Tello's video. distance_analyzer.cpp
# has the same numbers.
WIDTH, HEIGHT = 392, 294


class Metres(torch.nn.Module):
    def __init__(self, model):
        super().__init__()
        self.model = model

    def forward(self, pixels):
        return self.model(pixel_values=pixels).predicted_depth


def untrained_model():
    """The same network with random weights, to test speed and conversion offline."""
    config = DepthAnythingConfig(
        backbone_config=dict(
            model_type="dinov2", hidden_size=384, num_attention_heads=6, num_hidden_layers=12,
            image_size=518, patch_size=14, out_indices=[3, 6, 9, 12], apply_layernorm=True,
            reshape_hidden_states=False),
        reassemble_hidden_size=384, neck_hidden_sizes=[48, 96, 192, 384], fusion_hidden_size=64,
        depth_estimation_type="metric", max_depth=20)
    return DepthAnythingForDepthEstimation(config)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("output")
    parser.add_argument("--untrained", action="store_true", help="random weights, for tests only")
    arguments = parser.parse_args()
    output = os.path.abspath(arguments.output)
    os.makedirs(output, exist_ok=True)

    torch.manual_seed(0)
    model = untrained_model() if arguments.untrained else AutoModelForDepthEstimation.from_pretrained(SOURCE)
    model = Metres(model).eval()
    pixels = torch.randn(1, 3, HEIGHT, WIDTH)
    with torch.no_grad():
        expected = model(pixels).numpy().squeeze()
    assert expected.shape == (HEIGHT, WIDTH), expected.shape

    import pnnx
    with tempfile.TemporaryDirectory() as directory:
        pnnx.export(model, os.path.join(directory, "model.pt"), (pixels,), fp16=True)
        for part in ("param", "bin"):
            shutil.copy(os.path.join(directory, f"model.ncnn.{part}"),
                        os.path.join(output, f"{NAME}.ncnn.{part}"))

    # The converted network must agree with the original.
    import ncnn
    net = ncnn.Net()
    net.load_param(os.path.join(output, f"{NAME}.ncnn.param"))
    net.load_model(os.path.join(output, f"{NAME}.ncnn.bin"))
    extractor = net.create_extractor()
    extractor.input("in0", ncnn.Mat(pixels[0].numpy()))
    status, result = extractor.extract("out0")
    assert status == 0, "the converted network does not run"
    difference = np.abs(np.array(result).squeeze() - expected) / expected
    print(f"Largest difference from the original: {difference.max():.2%}")
    assert difference.max() < 0.05
    print("Saved to", output)


if __name__ == "__main__":
    main()
