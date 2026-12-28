"""把 u16 词元片按训练窗解码成文本行。

训练程序按 (off, n, ctx=64, stride) 取窗；teacher 需要文本，而语料只有 token id。
这里用 tokenizer.json 把第 k 个窗解成一行，输出 n 行：
    off + k*stride ... +ctx
每行对应训练里的第 k 个窗，teacher 产出的向量因此与窗一一对齐。

用法：
  python u16_to_text.py --tokenizer dist/corpus/bpe50257/tokenizer.json \
      --u16 dist/corpus/v50257/bpe_0000.u16 --out build/run/teacher/seg0000.txt \
      --off 1024 --count 25000 --ctx 64 --stride 64
"""

import argparse
import struct
import sys


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--tokenizer", required=True)
    ap.add_argument("--u16", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--off", type=int, default=0, help="词元偏移")
    ap.add_argument("--count", type=int, required=True, help="窗数")
    ap.add_argument("--ctx", type=int, default=64)
    ap.add_argument("--stride", type=int, default=64)
    a = ap.parse_args()

    from tokenizers import Tokenizer

    tok = Tokenizer.from_file(a.tokenizer)

    span = (a.count - 1) * a.stride + a.ctx if a.count > 0 else 0
    if span <= 0:
        open(a.out, "w", encoding="utf-8").close()
        print("wrote %s lines=0" % a.out)
        return 0

    with open(a.u16, "rb") as f:
        f.seek(a.off * 2)
        raw = f.read(span * 2)
    got = len(raw) // 2
    if got < span:
        sys.exit("u16 太短：需要 %d 词元，实际 %d（off=%d）" % (span, got, a.off))
    ids = list(struct.unpack("<%dH" % got, raw))

    with open(a.out, "w", encoding="utf-8", newline="\n") as o:
        for i in range(a.count):
            s = i * a.stride
            win = ids[s:s + a.ctx]
            try:
                txt = tok.decode(win)
            except Exception:
                txt = " ".join(str(t) for t in win)
            txt = txt.replace("\r", " ").replace("\n", " ").strip()
            o.write((txt if txt else " ") + "\n")

    print("wrote %s lines=%d ctx=%d stride=%d off=%d" % (a.out, a.count, a.ctx, a.stride, a.off))
    return 0


if __name__ == "__main__":
    sys.exit(main())
