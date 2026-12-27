"""验证标准主路径：transformers 加载 + 前向逐位比对。

用法：python verify_std.py <导出目录>
导出目录里需要有 model.safetensors、config.json、logits_c.bin（C 侧前向结果）。
logits_c.bin 由 <repo>/build/std_check.c 那一类小工具写出：固定上下文
ctx[i] = (i*37+11) % 50000、ctx[63] = 15496，取末位 50257 个 float。
"""
import os
import sys

os.environ["HF_HUB_OFFLINE"] = "1"
os.environ["TRANSFORMERS_OFFLINE"] = "1"

import numpy as np
import torch
from transformers import AutoConfig, AutoModelForCausalLM

D = sys.argv[1] if len(sys.argv) > 1 else os.path.join("build", "std_model")

ctx = [((i * 37 + 11) % 50000) for i in range(64)]
ctx[63] = 15496

cfg = AutoConfig.from_pretrained(D)
print("config:", cfg.model_type, "n_embd", cfg.n_embd, "n_layer", cfg.n_layer,
      "n_head", cfg.n_head, "n_positions", cfg.n_positions, "vocab", cfg.vocab_size)

model, info = AutoModelForCausalLM.from_pretrained(D, output_loading_info=True)
print("params:", f"{sum(p.numel() for p in model.parameters()):,}")
for k in ("missing_keys", "unexpected_keys", "mismatched_keys"):
    v = info.get(k)
    if v:
        print(f"{k}: {len(v)} -> {v[:4]}")

model.eval()
with torch.no_grad():
    out = model(torch.tensor([ctx])).logits[0, -1].float().numpy()

c = np.fromfile(os.path.join(D, "logits_c.bin"), dtype=np.float32)
print("shape  C", c.shape, " py", out.shape)
d = np.abs(out - c)
print(f"max|diff| {d.max():.3e}   mean {d.mean():.3e}")
print(f"corr {np.corrcoef(out, c)[0,1]:.8f}")
print("argmax  C", int(c.argmax()), " py", int(out.argmax()))
print("C[:5] ", np.round(c[:5], 5))
print("py[:5]", np.round(out[:5], 5))
