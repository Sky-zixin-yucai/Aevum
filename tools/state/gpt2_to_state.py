"""把 HuggingFace 的 safetensors 落成 Aevum 容器（BPRT）。

用法（在仓库根跑）：

    python tools/state/gpt2_to_state.py                  # 默认架构 gpt2，默认路径
    python tools/state/gpt2_to_state.py gpt2 <srcdir> <out.state>

容器布局（BP_CHEAD=96：20 个 u32 加 16 字节谱系名）：

    0..96      头
    96..104    BP_MAGIC6(4) + step(u32, 4)      <- 步数是 u32，不是 u64
    104..      权重段  pre | layer x L | post
    末尾 4     crc32，覆盖从偏移 96 起的 wsize 字节

拼装逻辑与架构无关，架构知识全在 SPEC 里：形状、键名前缀、以及
pre/layer/post 三段各自的 (键名后缀, 是否截断到 ctx, 是否转置)。
换模型只加一张表，不动下面的代码。

转置这一项必须按架构判：gpt2 用 Conv1D，权重是 [in, out]，与容器的
[kw, ow] 行主序一致，所以 False；PyTorch nn.Linear 存 [out, in]，要 True。
写错不会报错，只会得到一份"形状对、数值错"的表。
"""
import os
import struct
import sys
import zlib

from safetensors import safe_open

MAGIC7, MAGIC6, CVER = 0x42505254, 0x42505253, 1

SPEC = {
    "gpt2": {
        "shape": {"V": 50257, "D": 768, "H": 12, "L": 12, "FF": 3072,
                  "CTX": 64, "HID": 1024},
        "tag": "aevum-gpt2",
        "src": "models/gpt2/model.safetensors",
        "dst": "models/gpt2/aevum-gpt2.state",
        "layer_fmt": "h.%d.",
        # 顺序必须与 lang.c 的 bp_get 一致：pre -> layer x L -> post
        # 每项：(键名后缀, 截断到 CTX 行, 转置)
        "pre": [
            ("wte.weight", False, False),
        ],
        "layer": [
            ("ln_1.weight", False, False),
            ("ln_1.bias", False, False),
            ("attn.c_attn.weight", False, False),
            ("attn.c_attn.bias", False, False),
            ("attn.c_proj.bias", False, False),     # bo 在 wo 之前
            ("attn.c_proj.weight", False, False),
            ("ln_2.weight", False, False),
            ("ln_2.bias", False, False),
            ("mlp.c_fc.weight", False, False),
            ("mlp.c_fc.bias", False, False),
            ("mlp.c_proj.weight", False, False),
            ("mlp.c_proj.bias", False, False),
        ],
        "post": [
            ("ln_f.weight", False, False),
            ("ln_f.bias", False, False),
            ("wpe.weight", True, False),           # 只取前 CTX 行
        ],
    },
}


def layer_floats(D, FF):
    """单层 float 数，与 lang_dev.h 的 lflt 同一条式子。"""
    return 4 * D * D + 2 * D * FF + 9 * D + FF


def main(argv):
    name = argv[1] if len(argv) > 1 else "gpt2"
    if name not in SPEC:
        print("不认识的架构 %s，现有表：%s" % (name, ", ".join(SPEC)))
        return 1

    spec = SPEC[name]
    s = spec["shape"]
    V, D, H, L, FF, CTX, HID = (s["V"], s["D"], s["H"], s["L"], s["FF"],
                                s["CTX"], s["HID"])

    src = argv[2] if len(argv) > 2 else spec["src"]
    dst = argv[3] if len(argv) > 3 else spec["dst"]

    if not os.path.exists(src):
        print("找不到 %s（相对仓库根，或用第 2 个参数指定）" % src)
        return 1

    lflt = layer_floats(D, FF)
    wbytes = 8 + 4 * (V * D + L * lflt + D * 2 + CTX * D)

    f = safe_open(src, framework="numpy")
    keys = set(f.keys())
    missing = []

    crc = 0
    n = 0

    out = open(dst, "wb")
    out.write(b"\0" * 96)

    head2 = struct.pack("<II", MAGIC6, 0)
    out.write(head2)
    crc = zlib.crc32(head2, crc)
    n += len(head2)

    def put(key, trunc, transpose):
        nonlocal crc, n
        if key not in keys:
            missing.append(key)
            return
        a = f.get_tensor(key)
        if transpose:
            a = a.T
        if trunc:
            a = a[:CTX]
        b = a.astype("<f4").tobytes()
        out.write(b)
        crc = zlib.crc32(b, crc)
        n += len(b)

    for key, trunc, transpose in spec["pre"]:
        put(key, trunc, transpose)
    for i in range(L):
        p = spec["layer_fmt"] % i
        for suf, trunc, transpose in spec["layer"]:
            put(p + suf, trunc, transpose)
    for key, trunc, transpose in spec["post"]:
        put(key, trunc, transpose)

    out.close()

    if missing:
        print("缺 %d 个张量，先补表或核对 srcdir：%s" % (len(missing), missing[:6]))
        os.remove(dst)
        return 1

    if n != wbytes:
        print("权重段 %d B，形状表要求 %d B —— 表与形状不一致" % (n, wbytes))
        os.remove(dst)
        return 1

    c = crc & 0xFFFFFFFF
    total = 96 + n + 4

    h = [0] * 20
    h[0] = MAGIC7
    h[1] = CVER
    h[2] = total
    h[3] = c
    h[6] = V
    h[7] = D
    h[8] = HID
    h[9] = L
    h[10] = H
    h[11] = CTX
    h[12] = FF
    h[15] = n
    h[19] = 1

    with open(dst, "r+b") as fp:
        fp.seek(0)
        fp.write(struct.pack("<20I", *h))
        fp.write(spec["tag"].encode("ascii")[:16].ljust(16, b"\0"))
        fp.seek(96 + n)
        fp.write(struct.pack("<I", c))

    print("arch   %s" % name)
    print("weights %d B (expect %d)" % (n, wbytes))
    print("file    %d B" % total)
    print("crc     0x%08X" % c)
    print("tag     %s" % spec["tag"])
    return 0


sys.exit(main(sys.argv))
