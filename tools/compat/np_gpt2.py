"""
独立裁判：不依赖 transformers，用 numpy 手写 gpt2 前向，验证一份 safetensors
到底有没有预测能力。

    python tools/compat/np_gpt2.py <dir> ["句子"]

判据：在 "The cat sat on the mat." 上，每个位置的 -logp 应落在 0.5~6 之间；
若普遍 >8（比均匀分布 log(50257)=10.8 还差），这份权重就是坏的，或者键名对不上。
"""
import sys

import numpy as np
from safetensors import safe_open

np.seterr(all="ignore")

D, H, L, V = 768, 12, 12, 50257


def ln(x, g, b, eps=1e-5):
    mu = x.mean(-1, keepdims=True)
    var = x.var(-1, keepdims=True)
    return (x - mu) / np.sqrt(var + eps) * g + b


def gelu(x):
    return 0.5 * x * (1.0 + np.tanh(np.sqrt(2.0 / np.pi) * (x + 0.044715 * x ** 3)))


def attn(x, w, b, n):
    qkv = x @ w + b
    q, k, v = np.split(qkv, 3, axis=-1)
    hd = D // H
    q = q.reshape(n, H, hd).transpose(1, 0, 2)
    k = k.reshape(n, H, hd).transpose(1, 0, 2)
    v = v.reshape(n, H, hd).transpose(1, 0, 2)
    s = q @ k.transpose(0, 2, 1) / np.sqrt(hd)
    mask = np.triu(np.ones((n, n), dtype=bool), 1)
    s = np.where(mask, -1e10, s)
    w_ = np.exp(s - s.max(-1, keepdims=True))
    w_ /= w_.sum(-1, keepdims=True)
    o = w_ @ v
    return o.transpose(1, 0, 2).reshape(n, D)


def main():
    d = sys.argv[1] if len(sys.argv) > 1 else "build/gpt2_src"
    text = sys.argv[2] if len(sys.argv) > 2 else "The cat sat on the mat."
    from transformers import GPT2Tokenizer
    t = GPT2Tokenizer.from_pretrained("dist/corpus/bpe50257")
    ids = t(text)["input_ids"]
    n = len(ids)

    f = safe_open(f"{d}/model.safetensors", "np")
    g = lambda k: f.get_tensor(k)
    pre = "transformer." if "transformer.wte.weight" in f.keys() else ""
    X = g(pre + "wte.weight")[ids] + g(pre + "wpe.weight")[:n]

    for l in range(L):
        p = f"{pre}h.{l}."
        a = ln(X, g(p + "ln_1.weight"), g(p + "ln_1.bias"))
        X = X + attn(a, g(p + "attn.c_attn.weight"), g(p + "attn.c_attn.bias"), n) @ g(p + "attn.c_proj.weight") + g(p + "attn.c_proj.bias")
        m = ln(X, g(p + "ln_2.weight"), g(p + "ln_2.bias"))
        m = gelu(m @ g(p + "mlp.c_fc.weight") + g(p + "mlp.c_fc.bias"))
        X = X + m @ g(p + "mlp.c_proj.weight") + g(p + "mlp.c_proj.bias")

    X = ln(X, g(pre + "ln_f.weight"), g(pre + "ln_f.bias"))
    logits = X @ g(pre + "wte.weight").T

    print("ids", ids)
    bad = 0
    for k in range(1, n):
        row = logits[k - 1]
        lp = row[ids[k]] - row.max() - np.log(np.exp(row - row.max()).sum())
        bad += lp < -8
        print(f"  pos {k:2d} tok {ids[k]:6d}  -logp {-lp:7.3f}")
    print(f"共 {n-1} 个位置，差于随机的 {bad} 个")
    print("权重像是坏的" if bad > (n - 1) // 2 else "权重能预测，正常")
    return 0


if __name__ == "__main__":
    sys.exit(main())
