#!/usr/bin/env python3
# /// script
# requires-python = "==3.12.*"
# dependencies = [
#   "hydra-core==1.3.2", "iopath==0.1.10", "numpy==1.26.4", "onnx==1.17.0", "onnxruntime==1.27.0",
#   "pillow==11.3.0", "torch==2.6.0", "torchvision==0.21.0", "tqdm==4.67.1",
# ]
# ///
"""把 SAM 2.1 small 官方权重导出成安卓、Windows、Linux 的“选择物体”模型包 <output>/onnx-mixed。

    uv run lutools/tools/object_mask/export.py --code sam2 --weights sam2.1_hiera_small.pt --output packages

重新导出逐字节相同。Mac 和 iPhone 的包见 coreml.py；打包和登记见 scripts/assets/package_object_models.py。
"""
import tempfile
from pathlib import Path

import numpy as np
import onnx
import onnxruntime as ort
import torch
from onnx import TensorProto, helper, numpy_helper

import net


def cubic_matrix(n, size):
    """双三次放大（与 PyTorch 相同，a=-0.75）写成 size x n 的矩阵。"""
    m, a = np.zeros((size, n)), -0.75
    for i in range(size):
        x = (i + 0.5) * n / size - 0.5
        base = int(np.floor(x))
        for j in range(base - 1, base + 3):
            d = abs(x - j)
            m[i, min(max(j, 0), n - 1)] += (a + 2) * d**3 - (a + 3) * d**2 + 1 if d <= 1 else a * d**3 - 5 * a * d**2 + 8 * a * d - 4 * a
    return m.astype(np.float32)


def small_position(graph, model):
    """位置编码展开后有 25 MB，只存两个小表，加载时算出来。"""
    old = next(i for i in graph.initializer if list(i.dims) == [1, 96, 65536])
    trunk, up = model.image_encoder.trunk, cubic_matrix(7, 256)
    window = trunk.pos_embed_window.detach().numpy()[0]  # 96,8,8
    coarse = trunk.pos_embed.detach().numpy()[0]  # 96,7,7
    full = up @ coarse @ up.T + np.tile(window, (1, 32, 32))
    assert np.abs(full.reshape(1, 96, 65536) - numpy_helper.to_array(old)).max() < 1e-5
    table = {"pos_coarse": coarse, "pos_up": up, "pos_upt": up.T, "pos_window": window.reshape(96, 1, 8, 1, 8)}
    shapes = {"pos_s1": [96, 32, 8, 32, 8], "pos_s2": [1, 96, 65536]}
    nodes = [
        helper.make_node("MatMul", ["pos_up", "pos_coarse"], ["pos_1"]), helper.make_node("MatMul", ["pos_1", "pos_upt"], ["pos_2"]),
        helper.make_node("Reshape", ["pos_2", "pos_s1"], ["pos_3"]), helper.make_node("Add", ["pos_3", "pos_window"], ["pos_4"]),
        helper.make_node("Reshape", ["pos_4", "pos_s2"], [old.name]),
    ]
    graph.initializer.remove(old)
    graph.initializer.extend([numpy_helper.from_array(v, k) for k, v in table.items()])
    graph.initializer.extend([numpy_helper.from_array(np.array(v, np.int64), k) for k, v in shapes.items()])
    for i, node in enumerate(nodes):
        node.name = f"/position/{node.op_type}_{i}"
        graph.node.insert(i, node)


def clean_graph(raw, basic):
    options = ort.SessionOptions()
    options.graph_optimization_level = ort.GraphOptimizationLevel.ORT_ENABLE_BASIC
    options.optimized_model_filepath = str(basic)
    options.log_severity_level = 3
    ort.InferenceSession(str(raw), options, providers=["CPUExecutionProvider"])
    model = onnx.load(basic)
    graph = model.graph
    initializers = {i.name: i for i in graph.initializer}
    for node in graph.node:
        if node.op_type == "Split" and len(node.input) > 1:  # 等分时不写长度，DirectML 对长度列表有限制
            assert len(set(numpy_helper.to_array(initializers[node.input[1]]).tolist())) == 1
            del node.input[1]
    used = {name for node in graph.node for name in node.input}
    kept = [i for i in graph.initializer if i.name in used]
    del graph.initializer[:]
    graph.initializer.extend(kept)
    opset = [o for o in model.opset_import if o.domain == ""]
    del model.opset_import[:]
    model.opset_import.extend(opset)
    return model


def mixed_precision(model):
    """权重存成 16 位，用到时转成 32 位再算：16 位计算在 Adreno 730 和 Tesla T10 上有 0.2%–0.4% 的像素翻转。"""
    graph, halves = model.graph, set()
    for initializer in graph.initializer:
        if initializer.data_type != TensorProto.FLOAT or np.prod(initializer.dims) <= 4096:
            continue  # 小表留 32 位，几乎不占地方
        value = numpy_helper.to_array(initializer)
        assert np.abs(value).max() < 65504
        initializer.CopyFrom(numpy_helper.from_array(value.astype(np.float16), initializer.name))
        halves.add(initializer.name)
    nodes, done = [], set()
    for node in graph.node:
        for index, name in enumerate(node.input):
            if name not in halves:
                continue
            exact = f"{name}__32"
            if exact not in done:
                done.add(exact)
                nodes.append(helper.make_node("Cast", [name], [exact], name=exact, to=TensorProto.FLOAT))
            node.input[index] = exact
        nodes.append(node)
    del graph.node[:]
    graph.node.extend(nodes)
    del graph.value_info[:]
    onnx.checker.check_model(model)
    return model


def main():
    args = net.arguments(__doc__)
    model = net.official(args.code, args.weights)
    encoder, decoder = net.Encoder(model).eval(), net.Decoder(model).eval()
    picture = net.sample_picture()
    image = torch.from_numpy(net.network_input(picture))
    *_, points, labels = next(net.sample_prompts(picture.size))
    package = args.output / "onnx-mixed"
    package.mkdir(parents=True)
    with tempfile.TemporaryDirectory() as folder, torch.no_grad():
        work = Path(folder)
        inputs = (*encoder(image), torch.from_numpy(points), torch.from_numpy(labels), torch.zeros(1, 1, 256, 256), torch.zeros(1))
        common = {"opset_version": 17, "do_constant_folding": True, "dynamo": False}
        torch.onnx.export(encoder, image, str(work / "encoder-raw.onnx"), input_names=["image"], output_names=net.FEATURES, **common)
        torch.onnx.export(decoder, inputs, str(work / "decoder-raw.onnx"), input_names=net.FEATURES + net.PROMPTS, output_names=net.ANSWERS, **common)
        sessions = {}
        for name in ("encoder", "decoder"):
            graph = clean_graph(work / f"{name}-raw.onnx", work / f"{name}-basic.onnx")
            if name == "encoder":
                small_position(graph.graph, model)
            onnx.save(mixed_precision(graph), package / f"{name}.onnx")
            sessions[name] = ort.InferenceSession(str(package / f"{name}.onnx"), providers=["CPUExecutionProvider"])
    net.check(model, lambda x: sessions["encoder"].run(None, {"image": x}),
              lambda *x: sessions["decoder"].run(net.ANSWERS[:2], dict(zip(net.FEATURES + net.PROMPTS, x))))
    net.write_package(package, "onnx-mixed", args.code)


if __name__ == "__main__":
    main()
