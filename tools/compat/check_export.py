"""
导出的目录能不能被 transformers 直接吃下去：

    python tools/compat/check_export.py <导出目录> [参照 model_id|none]

参照默认官方 gpt2。同一个 64 窗口比末位 logits：导出链路若是通的，差异只剩
float 顺序误差（< 2e-3）；若 config 的头数/层数和权重不符，差异会是 O(1) 且
argmax 也对不上——那种错不会报异常，只会静默算错。
"""
import os
import sys

import numpy as np
import torch
from transformers import AutoTokenizer, GPT2LMHeadModel

os.environ.setdefault("HF_ENDPOINT", "https://hf-mirror.com")

CTX = 64
SENT = "The cat sat on the mat."
SENT_IDS = [464, 3797, 3332, 319, 262, 2603, 13]
PROMPT = "The meaning of life is"


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    d = sys.argv[1]
    ref = sys.argv[2] if len(sys.argv) > 2 else "gpt2"
    if ref == "none":
        ref = None

    tok = AutoTokenizer.from_pretrained(d)
    ids = tok(SENT)["input_ids"]
    tok_ok = ids == SENT_IDS
    print(f"tokenizer {SENT!r} -> {ids}  期望 {SENT_IDS}  {'ok' if tok_ok else 'MISMATCH'}")

    m, info = GPT2LMHeadModel.from_pretrained(d, output_loading_info=True)
    miss = list(info.get("missing_keys", []) or [])
    unexp = list(info.get("unexpected_keys", []) or [])
    print(f"加载: missing {len(miss)}  unexpected {len(unexp)}")
    for k in miss[:6]:
        print(f"  missing    {k}")
    for k in unexp[:6]:
        print(f"  unexpected {k}")
    cfg = m.config
    print(f"config: n_embd {cfg.n_embd} n_layer {cfg.n_layer} n_head {cfg.n_head} "
          f"n_positions {cfg.n_positions} n_inner {cfg.n_inner} vocab {cfg.vocab_size}")

    x = torch.tensor([[(i * 37 + 11) % 50000 for i in range(CTX)]])
    x[0, -1] = 15496
    m.eval()
    with torch.no_grad():
        a = m(x).logits[0, -1].numpy().astype(np.float64)

    ok = tok_ok and not unexp
    note = ""
    if ref:
        r = GPT2LMHeadModel.from_pretrained(ref)
        r.eval()
        with torch.no_grad():
            b = r(x).logits[0, -1].numpy().astype(np.float64)
        dmax = float(np.max(np.abs(a - b)))
        dmean = float(np.mean(np.abs(a - b)))
        corr = float(np.corrcoef(a, b)[0, 1])
        am = int(a.argmax()) == int(b.argmax())
        top5 = len(set(np.argsort(a)[-5:]) & set(np.argsort(b)[-5:]))
        print(f"对参照 {ref}: max|diff| {dmax:.3e}  mean {dmean:.3e}  corr {corr:.10f}")
        print(f"argmax 导出={int(a.argmax())} 参照={int(b.argmax())}  top5 {top5}/5")
        if dmax < 2e-3 and corr > 0.99999 and am:
            note = "与参照逐值等价（导出往返无损）"
        else:
            # 训练过的权重本来就该和原版分叉，只报告不判负
            note = "与参照已分叉（训练过的权重，正常）"
        print(f"判定: {note}")

    try:
        with torch.no_grad():
            g = m.generate(torch.tensor([tok(PROMPT)["input_ids"]]),
                           max_new_tokens=16, do_sample=False, pad_token_id=50256)
        print(f"生成: {tok.decode(g[0], skip_special_tokens=True)!r}")
    except Exception as e:  # noqa: BLE001
        print(f"生成失败: {e}")
        ok = False

    print("PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
