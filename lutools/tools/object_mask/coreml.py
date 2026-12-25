#!/usr/bin/env python3
# /// script
# requires-python = "==3.12.*"
# dependencies = [
#   "coremltools==9.0", "hydra-core==1.3.2", "iopath==0.1.10", "numpy==1.26.4",
#   "pillow==11.3.0", "torch==2.6.0", "torchvision==0.21.0", "tqdm==4.67.1",
# ]
# ///
"""把 SAM 2.1 small 官方权重转换成 Mac 和 iPhone 的“选择物体”模型包 <output>/coreml。只能在装了 Xcode 的 Mac 上跑。

    uv run lutools/tools/object_mask/coreml.py --code sam2 --weights sam2.1_hiera_small.pt --output packages

Core ML 重新编译不会逐字节相同，所以登记的是上传的那一份，不要重编了再比较。
"""
import subprocess
import tempfile
from pathlib import Path

import coremltools as ct
import numpy as np
import torch

import net


def convert(network, inputs, outputs, package, work, name):
    traced = torch.jit.trace(network, tuple(torch.from_numpy(v) for v in inputs.values()), check_trace=False)
    model = ct.convert(
        traced, inputs=[ct.TensorType(name=k, shape=v.shape, dtype=np.float32) for k, v in inputs.items()],
        outputs=[ct.TensorType(name=k, dtype=np.float32) for k in outputs], minimum_deployment_target=ct.target.iOS17,
        compute_precision=ct.precision.FLOAT16, compute_units=ct.ComputeUnit.CPU_AND_GPU, skip_model_load=True)
    model.save(str(work / f"{name}.mlpackage"))
    subprocess.run(["xcrun", "coremlcompiler", "compile", str(work / f"{name}.mlpackage"), str(package)], check=True, stdout=subprocess.DEVNULL)
    return ct.models.CompiledMLModel(str(package / f"{name}.mlmodelc"), compute_units=ct.ComputeUnit.CPU_AND_GPU)


def main():
    args = net.arguments(__doc__)
    net.FOUR_D = True
    model = net.official(args.code, args.weights)
    encoder, decoder = net.Encoder(model).eval(), net.Decoder(model).eval()
    picture = net.sample_picture()
    image = net.network_input(picture)
    *_, points, labels = next(net.sample_prompts(picture.size))
    package = args.output / "coreml"
    package.mkdir(parents=True)
    with tempfile.TemporaryDirectory() as folder, torch.no_grad():
        features = [f.numpy() for f in encoder(torch.from_numpy(image))]
        prompt = [points, labels, np.zeros((1, 1, 256, 256), np.float32), np.zeros(1, np.float32)]
        see = convert(encoder, {"image": image}, net.FEATURES, package, Path(folder), "encoder")
        answer = convert(decoder, dict(zip(net.FEATURES + net.PROMPTS, features + prompt)), net.ANSWERS, package, Path(folder), "decoder")

    def run(network, names, values, outputs):
        result = network.predict(dict(zip(names, values)))
        return [np.asarray(result[name]) for name in outputs]

    net.check(model, lambda x: run(see, ["image"], [x], net.FEATURES), lambda *x: run(answer, net.FEATURES + net.PROMPTS, x, net.ANSWERS[:2]))
    net.write_package(package, "coreml", args.code)


if __name__ == "__main__":
    main()
