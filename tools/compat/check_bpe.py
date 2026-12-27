"""C 分词器与 HF tokenizer 的 id 对拍。

流程：造样本 -> HF 出期望 id -> 写文本行 -> 调 bpe_test 出 C id -> 逐行比。

用法：python tools/compat/check_bpe.py <tokenizer.json> <bpe_test.exe> [样本数]
需要 bpe_test 支持第 3 个参数 "ids"（输出纯 id 行）。
"""
import os
import random
import subprocess
import sys
import tempfile

from transformers import AutoTokenizer

TOK = sys.argv[1] if len(sys.argv) > 1 else "dist/corpus/bpe50257/tokenizer.json"
EXE = sys.argv[2] if len(sys.argv) > 2 else "build/bpe_test.exe"
N = int(sys.argv[3]) if len(sys.argv) > 3 else 200

tok = AutoTokenizer.from_pretrained(os.path.dirname(TOK), trust_remote_code=False)

FIXED = [
    "Hello, world.",
    "Hello, world. 我是一只羊，正在学说话。",
    "I don't know. I'll be there. We're done, you've won.",
    "123 456 7890 3.14159 1/2",
    "  leading space",
    "trailing spaces   ",
    "中文标点：，。！？；：“”‘’（）【】",
    "mixed 中文 and English 123",
    "def f(x):\n    return x + 1",  # 含换行，单独用 --raw 处理
    "日本語のテスト、カタカナ、ひらがな",
    "한국어 테스트",
    "Ελληνικά Русский العربية עברית",
    "emoji 😀👍🏽🌍 and symbols ©®™",
    "tab\there",
    "a  b   c    d",
    "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA",
    "--------------------------------------------------",
    "的价格和后世埃及干饭回家啊额积极",
    " 多空格  与  标点 混排 ，。 ",
    "1+1=2; 3*4=12; x=>y",
]

WORDS = ("the quick brown fox jumps over lazy dog hello world 我 们 是 谁 test "
         "ABC 123 ,. !? 的中文 分词 计 算 机").split()


def rand_text(rng):
    n = rng.randint(1, 24)
    out = []
    for _ in range(n):
        k = rng.random()
        if k < 0.55:
            out.append(rng.choice(WORDS))
        elif k < 0.7:
            out.append(str(rng.randint(0, 99999)))
        elif k < 0.85:
            out.append(rng.choice(list(",.;:!?'\"()[]{}")))
        else:
            out.append(chr(rng.randint(0x4E00, 0x4E80)))
    sep = rng.choice([" ", "", "  "])
    return sep.join(out)


rng = random.Random(20261227)
cases = [s for s in FIXED if "\n" not in s]
cases += [rand_text(rng) for _ in range(N)]

# 文本行（不含换行）
texts = []
expected = []
for s in cases:
    if not s:
        continue
    texts.append(s)
    expected.append(tok.encode(s))

tmp = tempfile.mkdtemp(prefix="bpechk")
txt_path = os.path.join(tmp, "lines.txt")
with open(txt_path, "w", encoding="utf-8", newline="\n") as f:
    for s in texts:
        f.write(s + "\n")

r = subprocess.run([EXE, TOK, txt_path, "ids"], capture_output=True)
out = r.stdout.decode("utf-8", "replace").splitlines()

# 第一行是统计
if out and out[0].startswith("vocab"):
    print(out[0])
    out = out[1:]

bad = 0
for i, exp in enumerate(expected):
    if i >= len(out):
        print(f"[{i}] 缺输出")
        bad += 1
        continue
    got = [int(x) for x in out[i].split()] if out[i].strip() else []
    if got != exp:
        bad += 1
        if bad <= 6:
            print(f"[{i}] DIFF  {texts[i]!r}")
            print(f"     HF {exp[:16]}")
            print(f"     C  {got[:16]}")
print(f"对拍 {len(expected)} 条，不一致 {bad} 条")
print("PASS" if bad == 0 else "FAIL")
sys.exit(0 if bad == 0 else 1)
