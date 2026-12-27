"""
拿真 gpt2 权重做一次对拍：本地 transformers 前向 vs C 侧 bps_forward。

    python tools/compat/check_gpt2.py <dir> [model_id]

<dir> 是放 model.safetensors / logits_c.bin 的目录；model_id 默认 gpt2。
固定窗口与 C 侧一致：ctx[i] = (i*37+11) % 50000，ctx[63] = 15496。
"""
import os
import sys

import numpy as np
import torch
from transformers import GPT2LMHeadModel

os.environ.setdefault("HF_ENDPOINT", "https://hf-mirror.com")

CTX_LEN = 64
VOCAB = 50257


def main():
    d = sys.argv[1] if len(sys.argv) > 1 else "build/gpt2_src"
    mid = sys.argv[2] if len(sys.argv) > 2 else "gpt2"
    ctx = [(i * 37 + 11) % 50000 for i in range(CTX_LEN)]
    ctx[-1] = 15496

    m = GPT2LMHeadModel.from_pretrained(mid)
    m.eval()
    with torch.no_grad():
        out = m(torch.tensor([ctx])).logits[0, -1].numpy().astype(np.float64)

    path = os.path.join(d, "logits_c.bin")
    if not os.path.exists(path):
        print("缺 logits_c.bin：先跑 load_check")
        return 1
    got = np.fromfile(path, dtype=np.float32).astype(np.float64)
    if got.size != VOCAB:
        print(f"logits_c.bin 长度不对：{got.size} != {VOCAB}")
        return 1

    dmax = float(np.max(np.abs(got - out)))
    dmean = float(np.mean(np.abs(got - out)))
    corr = float(np.corrcoef(got, out)[0, 1])
    am_ok = int((got.argmax() == out.argmax()))
    same_top5 = len(set(np.argsort(got)[-5:]) & set(np.argsort(out)[-5:]))

    print(f"max|diff| {dmax:.6e}  mean {dmean:.6e}  corr {corr:.10f}")
    print(f"argmax c={int(got.argmax())} hf={int(out.argmax())}  top5 重合 {same_top5}/5")
    ok = dmax < 2e-3 and corr > 0.99999 and am_ok
    print("PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
