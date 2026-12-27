"""别人视角：只给一个目录，AutoTokenizer + AutoModelForCausalLM 能不能用。

用法：python verify_tok.py <导出目录> [源分词器目录]
"""
import sys
import torch
from transformers import AutoTokenizer, AutoModelForCausalLM

d = sys.argv[1] if len(sys.argv) > 1 else r"D:\Aevum\build\std_model"
src = sys.argv[2] if len(sys.argv) > 2 else r"D:\Aevum\dist\corpus\bpe50257"

tok = AutoTokenizer.from_pretrained(d)
print("tokenizer :", type(tok).__name__, "vocab", tok.vocab_size, "eos", tok.eos_token_id)

text = "Hello, world. 我是一只羊，正在学说话。"
ids = tok.encode(text)
print("encode    :", ids[:24], "len", len(ids))
print("decode    :", repr(tok.decode(ids)))
print("ids 与源一致:", AutoTokenizer.from_pretrained(src).encode(text) == ids)

m = AutoModelForCausalLM.from_pretrained(d, dtype=torch.float32)
n = sum(p.numel() for p in m.parameters())
print("params    :", f"{n:,}")

x = torch.tensor([ids[:16]])
with torch.no_grad():
    out = m.generate(x, max_new_tokens=16, do_sample=False,
                     pad_token_id=tok.eos_token_id)
print("generate  :", repr(tok.decode(out[0])))
print("OK")
