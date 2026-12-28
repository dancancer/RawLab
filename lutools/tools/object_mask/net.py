"""官方 SAM 2.1 small，以及数值等价、但适合显卡运行库的改写。export.py 和 coreml.py 共用。

改写的原因：
1. ORT WebGPU 对 (0,2,3,1) 转置有专用着色器，在 Adreno 730 上对大张量结果错误。注意力全部在三维张量上算，
   窗口切分只用 (0,2,1,3)，池化不再转成通道在前。
2. 全局注意力的 4 头 4096x4096 矩阵在 32 位时是 256 MiB，超过手机单个缓冲区上限。查询分成 GLOBAL_PARTS 份算。
3. 解码器的转置卷积（核 2、步长 2）等于一次矩阵乘再重排，直接写成矩阵乘；LayerNorm2d 写成普通 LayerNorm。
4. 提示点固定 SLOTS 个位置，空位用注意力遮罩排除，结果与官方的不定长输入一致，运行库不必为每个点数重新编译。
"""
import argparse
import hashlib
import json
import math
import subprocess
import sys
from pathlib import Path

import numpy as np
import torch
import torch.nn.functional as F
from PIL import Image, ImageDraw
from torch import nn

REPOSITORY = "https://github.com/facebookresearch/sam2"
CODE_COMMIT = "2b90b9f5ceec907a1c18123530e92e794ad901a4"
WEIGHTS_URL = "https://dl.fbaipublicfiles.com/segment_anything_2/092824/sam2.1_hiera_small.pt"
WEIGHTS_SHA256 = "6d1aa6f30de5c92224f8172114de081d104bbd23dd9dc5c58996f0cad5dc4d38"
LICENSE_SHA256 = "c71d239df91726fc519c6eb72d318ec65820627232b2f796219e87dcf35d0ab4"
NOTICE = Path(__file__).with_name("SAM2-NOTICE.txt")
FEATURES = ["image_embed", "high_res_0", "high_res_1"]
PROMPTS = ["points", "labels", "mask", "has_mask"]
ANSWERS = ["masks", "quality", "presence"]
SIZE = 1024
SLOTS = 32
GLOBAL_PARTS = 4
BINDING = 128 << 20  # Vulkan 手机驱动常见的单个存储缓冲区上限，32 位计算时也不能超过
# Core ML 的显卡后端（macOS 27.0.1，M3 Max）对三维写法的“39 个查询 x 4096 个键”注意力结果错误，每次还不一样；
# 四维写法正确。所以 Core ML 用四维，WebGPU 用三维（见上面第 1 条）。
FOUR_D = False
NO_POINT = -1.0  # 空位的标签；0 减去点，1 增加点，2 和 3 是框的左上角、右下角


def arguments(description):
    parser = argparse.ArgumentParser(description=description, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--code", type=Path, required=True, help=f"checkout of {REPOSITORY} at {CODE_COMMIT}")
    parser.add_argument("--weights", type=Path, required=True, help=f"downloaded from {WEIGHTS_URL}")
    parser.add_argument("--output", type=Path, required=True)
    return parser.parse_args()


def sha256(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def official(code, weights):
    commit = subprocess.run(["git", "-C", str(code), "rev-parse", "HEAD"], check=True, capture_output=True, text=True).stdout.strip()
    if commit != CODE_COMMIT or sha256(code / "LICENSE") != LICENSE_SHA256:
        raise ValueError(f"{code} is not {REPOSITORY} at {CODE_COMMIT}")
    if sha256(weights) != WEIGHTS_SHA256:
        raise ValueError("unexpected SAM 2.1 weights")
    sys.path.insert(0, str(code))
    from sam2.build_sam import build_sam2
    model = build_sam2("configs/sam2.1/sam2.1_hiera_s.yaml", None, device="cpu")
    model.load_state_dict(torch.load(weights, map_location="cpu", weights_only=True)["model"], strict=True)
    return model.eval().float()


# ---- 核对：一张画出来的图，框、点、带上次结果三种提示，与官方代码的结果比 ----

def sample_picture():
    picture = Image.new("RGB", (1500, 1000), (70, 110, 90))
    draw = ImageDraw.Draw(picture)
    draw.rectangle((0, 640, 1500, 1000), fill=(150, 130, 100))
    draw.ellipse((420, 220, 980, 820), fill=(210, 60, 50))
    draw.polygon([(960, 480), (1240, 300), (1200, 560)], fill=(210, 60, 50))
    draw.rectangle((100, 420, 300, 900), fill=(40, 60, 170))
    return picture


def network_input(picture):
    """缩到正方形、不保持比例，与 lutools 的 fillNetworkInput 一致。"""
    x = np.asarray(picture.resize((SIZE, SIZE), Image.BILINEAR), np.float32) / 255
    return ((x - [0.485, 0.456, 0.406]) / [0.229, 0.224, 0.225]).astype(np.float32).transpose(2, 0, 1)[None]


def sample_prompts(size):
    """名字、框、点、标签，以及要不要带上第一个提示的结果。坐标是图上的像素。"""
    box, scale = (420, 220, 1240, 820), np.array([SIZE / size[0], SIZE / size[1]])
    cases = [("box", box, [], False), ("click", None, [(700, 520, 1)], False), ("box+points", box, [(1180, 430, 1), (200, 700, 0)], True)]
    for name, corners, points, again in cases:
        xy, labels = np.zeros((1, SLOTS, 2), np.float32), np.full((1, SLOTS), NO_POINT, np.float32)
        places = ([(*corners[:2], 2), (*corners[2:], 3)] if corners else []) + points
        for i, (x, y, label) in enumerate(places):
            xy[0, i], labels[0, i] = np.array([x, y]) * scale, label
        yield name, corners, points, again, xy, labels


def check(model, encode, decode):
    """encode(图) 给三张特征，decode(特征..., 四个提示) 给候选和自评。选中与否翻转的比例不能超过 0.1%。"""
    from sam2.sam2_image_predictor import SAM2ImagePredictor
    picture, reference, before = sample_picture(), SAM2ImagePredictor(model), None
    reference.set_image(picture)
    features = encode(network_input(picture))
    for name, box, points, again, xy, labels in sample_prompts(picture.size):
        single = box is None
        previous = before if again else None
        _, _, expected = reference.predict(np.array([p[:2] for p in points]) if points else None, np.array([p[2] for p in points]) if points else None,
                                           np.array(box) if box else None, previous, multimask_output=single, return_logits=True)
        mask = np.zeros((1, 1, 256, 256), np.float32) if previous is None else previous[None].astype(np.float32)
        masks, quality = decode(*features, xy, labels, mask, np.array([0.0 if previous is None else 1.0], np.float32))
        masks = masks.reshape(4, 256, 256)
        inside, around = (masks[0] > 0.05).sum(), (masks[0] > -0.05).sum()
        steady = around == 0 or inside / around >= 0.98  # 官方的取舍：0 号不稳定时换成 1..3 号里自评最高的
        mine = masks[1:] if single else masks[0 if steady else 1 + int(np.argmax(quality.reshape(4)[1:]))][None]
        flipped = float(((mine > 0) != (expected > 0)).mean())
        print(f"  {name}: {flipped:.4%} flipped", flush=True)
        if flipped > 0.001 or not (expected > 0).any():
            raise ValueError("The exported model does not match the official network")
        before = expected if name == "box" else before


def write_package(package, form, code):
    """package 里已经有 encoder.* 和 decoder.*（一个文件，或编译好的 Core ML 文件夹）。"""
    def record(path, key, name):
        return {key: name, "bytes": path.stat().st_size, "sha256": sha256(path)}

    def part(path):
        if path.is_file():
            return record(path, "file", path.name)
        files = sorted(p for p in path.rglob("*") if p.is_file())
        return {"directory": path.name, "files": [record(p, "path", p.relative_to(path).as_posix()) for p in files]}

    (package / "SAM2-LICENSE.txt").write_bytes((code / "LICENSE").read_bytes())
    (package / "SAM2-NOTICE.txt").write_bytes(NOTICE.read_bytes())
    manifest = {
        "schema_version": 1,
        "protocol": "rawlab-object-mask-v1",
        "form": form,
        "input_size": SIZE,
        **{name: part(next(package.glob(f"{name}.*"))) for name in ("encoder", "decoder")},
        "source": {"name": "SAM 2.1 Hiera small", "repository": REPOSITORY, "revision": CODE_COMMIT,
                   "weights_sha256": WEIGHTS_SHA256, "license": "Apache-2.0"},
    }
    (package / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")


# ---- 改写后的网络 ----

def attend(q, k, v, heads, bias=None, parts=1):
    """q、k、v 是 (窗口, 序列, 通道)。"""
    if FOUR_D:
        n, c = int(q.shape[0]), int(q.shape[2]) // heads
        q, k, v = (t.reshape(n, int(t.shape[1]), heads, c).transpose(1, 2) for t in (q, k, v))
        step = int(q.shape[2]) // parts
        mask = None if bias is None else bias.unsqueeze(1)
        out = [F.scaled_dot_product_attention(q[:, :, i * step:(i + 1) * step] if parts > 1 else q, k, v, mask) for i in range(parts)]
        out = out[0] if parts == 1 else torch.cat(out, 2)
        return out.transpose(1, 2).reshape(n, step * parts, heads * c)
    q, k, v = (split_heads(t, heads) for t in (q, k, v))  # (窗口*头, 序列, 每头通道)
    k, scale = k.transpose(1, 2), q.shape[-1] ** -0.5
    out, step = [], q.shape[1] // parts
    for i in range(parts):
        score = (q[:, i * step:(i + 1) * step] if parts > 1 else q) * scale @ k
        out.append((score if bias is None else score + bias).softmax(-1) @ v)
    return join_heads(out[0] if parts == 1 else torch.cat(out, 1), heads)


def split_heads(x, heads):
    n, length, c = (int(v) for v in x.shape)
    return x if heads == 1 else x.reshape(n, length, heads, c // heads).transpose(1, 2).reshape(n * heads, length, c // heads)


def join_heads(x, heads):
    m, length, c = (int(v) for v in x.shape)
    return x if heads == 1 else x.reshape(m // heads, heads, length, c).transpose(1, 2).reshape(m // heads, length, heads * c)


def pool(x, h, w):
    """(n, h*w, c) 上 2x2 取最大值。"""
    n, c = int(x.shape[0]), int(x.shape[2])
    x = x.reshape(n * h * (w // 2), 2, c).amax(1).reshape(n * (h // 2), 2, (w // 2) * c).amax(1)
    return x.reshape(n, (h // 2) * (w // 2), c)


def windows(x, h, w, size):
    """(1, h*w, c) -> (窗口数, size*size, c)，不足处补零。"""
    c = int(x.shape[2])
    ph, pw = -h % size, -w % size
    x = x.reshape(1, h, w, c)
    if ph or pw:
        x = F.pad(x, (0, 0, 0, pw, 0, ph))
    nh, nw = (h + ph) // size, (w + pw) // size
    return x.reshape(nh, size, nw, size * c).transpose(1, 2).reshape(nh * nw, size * size, c), nh, nw


def unwindow(x, nh, nw, size, h, w):
    c = int(x.shape[2])
    x = x.reshape(nh, nw, size, size * c).transpose(1, 2).reshape(1, nh * size, nw * size, c)
    if nh * size != h or nw * size != w:
        x = x[:, :h, :w]
    return x.reshape(1, h * w, c)


def block(m, x, h, w):
    a, heads, size, stride = m.attn, m.attn.num_heads, m.window_size, m.q_stride
    y = m.norm1(x)
    if m.dim != m.dim_out:
        x = m.proj(y)
        x = pool(x, h, w) if stride else x
    if size:
        y, nh, nw = windows(y, h, w, size)
    if h * w * 3 * m.dim_out * 4 > BINDING:  # 三份连在一起超过手机单个缓冲区的上限，就分开乘
        q, k, v = (F.linear(y, a.qkv.weight[i * m.dim_out:(i + 1) * m.dim_out], a.qkv.bias[i * m.dim_out:(i + 1) * m.dim_out]) for i in range(3))
    else:
        q, k, v = a.qkv(y).split(m.dim_out, -1)
    if stride:
        q = pool(q, size, size) if size else pool(q, h, w)
        h, w, size = h // 2, w // 2, size // 2
    y = a.proj(attend(q, k, v, heads, parts=1 if size else GLOBAL_PARTS))
    if size:
        y = unwindow(y, nh, nw, size, h, w)
    x = x + y
    return x + m.mlp(m.norm2(x)), h, w


class Encoder(nn.Module):
    """照片 -> 三层特征，每张照片只跑一次。"""
    def __init__(self, model):
        super().__init__()
        trunk, self.neck = model.image_encoder.trunk, model.image_encoder.neck
        self.patch, self.blocks, self.ends = trunk.patch_embed.proj, trunk.blocks, trunk.stage_ends
        self.s0, self.s1 = model.sam_mask_decoder.conv_s0, model.sam_mask_decoder.conv_s1
        side = SIZE // 4
        with torch.no_grad():
            self.register_buffer("position", trunk._get_pos_embed((side, side)).reshape(1, side * side, -1).transpose(1, 2).contiguous())
            self.register_buffer("no_memory", model.no_mem_embed.reshape(1, -1, 1, 1).clone())

    def forward(self, image):
        x = self.patch(image)
        c, h, w = (int(v) for v in x.shape[1:])
        x = (x.reshape(1, c, h * w) + self.position).transpose(1, 2)
        levels = []
        for i, m in enumerate(self.blocks):
            x, h, w = block(m, x, h, w)
            if i in self.ends:
                levels.append(x.transpose(1, 2).reshape(1, int(x.shape[2]), h, w))
        lateral = [conv(x) for conv, x in zip(self.neck.convs, levels[::-1])]  # 从最小的一层开始
        top = lateral[1] + F.interpolate(lateral[0], scale_factor=2.0, mode="nearest")
        return top + self.no_memory, self.s0(lateral[3]), self.s1(lateral[2])


class Attention(nn.Module):
    def __init__(self, official):
        super().__init__()
        self.q, self.k, self.v, self.out, self.heads = official.q_proj, official.k_proj, official.v_proj, official.out_proj, official.num_heads

    def forward(self, q, k, v, bias=None):
        return self.out(attend(self.q(q), self.k(k), self.v(v), self.heads, bias))


class UpLinear(nn.Module):
    """核 2 步长 2 的转置卷积，写成矩阵乘。输入 (1, h*w, c)，输出 (1, 2h*2w, c2)。"""
    def __init__(self, conv):
        super().__init__()
        c, self.out = conv.weight.shape[:2]
        self.weight = nn.Parameter(conv.weight.permute(0, 2, 3, 1).reshape(c, 4 * self.out).clone())
        self.bias = nn.Parameter(conv.bias.clone())

    def forward(self, x, h, w):
        x = (x @ self.weight).reshape(h, w, 2, 2 * self.out).transpose(1, 2)
        return x.reshape(1, 4 * h * w, self.out) + self.bias


def channel_norm(official):
    norm = nn.LayerNorm(official.weight.shape[0], eps=official.eps)
    norm.weight, norm.bias = nn.Parameter(official.weight.clone()), nn.Parameter(official.bias.clone())
    return norm


class Decoder(nn.Module):
    """特征 + 框、点、上一次的蒙版 -> 4 张候选（0 号给明确的提示，1..3 号给只有一个点的情况）。"""
    def __init__(self, model):
        super().__init__()
        prompt, head = model.sam_prompt_encoder, model.sam_mask_decoder
        self.gaussian = nn.Parameter(prompt.pe_layer.positional_encoding_gaussian_matrix.clone())
        kinds = [prompt.not_a_point_embed.weight] + [e.weight for e in prompt.point_embeddings]
        self.kinds = nn.Parameter(torch.cat(kinds).clone())  # 按标签 -1,0,1,2,3 排列
        down = prompt.mask_downscaling
        self.down0, self.down1, self.down2 = down[0], down[3], down[6]
        self.norm0, self.norm1, self.act = channel_norm(down[1]), channel_norm(down[4]), nn.GELU()
        self.no_mask = nn.Parameter(prompt.no_mask_embed.weight.reshape(1, 1, -1).clone())
        with torch.no_grad():
            self.register_buffer("grid", prompt.get_dense_pe().flatten(2).transpose(1, 2).clone())
        self.start = nn.Parameter(torch.cat((head.obj_score_token.weight, head.iou_token.weight, head.mask_tokens.weight)).unsqueeze(0).clone())
        self.layers, self.final_norm = head.transformer.layers, head.transformer.norm_final_attn
        self.attention = nn.ModuleList(nn.ModuleList((Attention(l.self_attn), Attention(l.cross_attn_token_to_image), Attention(l.cross_attn_image_to_token))) for l in self.layers)
        self.final = Attention(head.transformer.final_attn_token_to_image)
        up = head.output_upscaling
        self.up0, self.up_norm, self.up1 = UpLinear(up[0]), channel_norm(up[1]), UpLinear(up[3])
        self.hyper, self.quality, self.presence = head.output_hypernetworks_mlps, head.iou_prediction_head, head.pred_obj_score_head

    def prompts(self, points, labels):
        """points 是 1024 坐标系里的 (x, y)。返回提示向量和每个位置能不能被看见。"""
        angle = (((points + 0.5) / SIZE * 2 - 1) @ self.gaussian) * (2 * math.pi)
        used = (labels > NO_POINT + 0.5).to(points.dtype)
        kind = self.kinds[(labels + 1).to(torch.int32).reshape(-1)].reshape(1, SLOTS, -1)
        place = torch.cat((angle.sin(), angle.cos()), -1) * used.unsqueeze(-1)
        return place + kind, used

    def previous(self, mask, has_mask):
        x = self.down0(mask).reshape(1, 4, -1).transpose(1, 2)
        x = self.act(self.norm0(x)).transpose(1, 2).reshape(1, 4, SIZE // 8, SIZE // 8)
        x = self.down1(x).reshape(1, 16, -1).transpose(1, 2)
        x = self.act(self.norm1(x)).transpose(1, 2).reshape(1, 16, SIZE // 16, SIZE // 16)
        x = self.down2(x).reshape(1, 256, -1).transpose(1, 2)
        return x * has_mask + self.no_mask * (1 - has_mask)

    def forward(self, image_embed, high_res_0, high_res_1, points, labels, mask, has_mask):
        prompt, used = self.prompts(points, labels)
        # 官方在提示后面总是补一个“不是点”的位置，这里也留着。
        tokens = torch.cat((self.start, self.kinds[:1].unsqueeze(0), prompt), 1)
        fixed = int(self.start.shape[1]) + 1
        bias = torch.cat((torch.zeros(1, fixed), (used - 1) * 1e4), 1).reshape(1, 1, fixed + SLOTS)
        side, grid = SIZE // 16, self.grid
        image = image_embed.reshape(1, 256, side * side).transpose(1, 2) + self.previous(mask, has_mask)
        query = tokens
        for i, (layer, (own, look, back)) in enumerate(zip(self.layers, self.attention)):
            q = query if i == 0 else query + tokens
            own_out = own(q, q, query, bias)
            query = layer.norm1(own_out if i == 0 else query + own_out)  # 官方第一层没有残差
            query = layer.norm2(query + look(query + tokens, image + grid, image))
            query = layer.norm3(query + layer.mlp(query))
            image = layer.norm4(image + back(image + grid, query + tokens, query, bias))
        query = self.final_norm(query + self.final(query + tokens, image + grid, image))
        channel_last = lambda t: t.reshape(1, int(t.shape[1]), -1).transpose(1, 2)
        x = self.act(self.up_norm(self.up0(image, side, side) + channel_last(high_res_1)))
        x = self.act(self.up1(x, 2 * side, 2 * side) + channel_last(high_res_0))
        weight = torch.cat([self.hyper[i](query[:, 2 + i:3 + i]) for i in range(4)], 1)
        masks = (weight @ x.transpose(1, 2)).reshape(1, 4, 4 * side, 4 * side)
        return masks, self.quality(query[:, 1]), self.presence(query[:, 0])
