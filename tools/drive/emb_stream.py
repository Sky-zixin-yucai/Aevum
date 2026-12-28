"""常驻 GPU 向量流：边读语料边产向量，训练侧边读边学。

与 emb_local.py 的区别：那个是"先产完整个文件再训"，这个是"产到哪算哪"。
输出 TAEC 文件按总组数预分配，另配一个 .idx 记录"已完整写出的组数"，
训练侧只认 .idx 里的数，因此永远读不到半行。idx 用临时文件 + 原子替换更新。

一组 = win_per_vec 个训练窗（默认 8 窗 = 512 token，正好 MiniLM 上限），
第 k 组覆盖词元 [k*512, k*512+512)，与训练里第 8k..8k+7 个窗严格对齐。

用法：
  python emb_stream.py --tokenizer dist/corpus/bpe50257/tokenizer.json \
      --u16 dist/corpus/v50257/bpe_0000.u16 \
      --out models/logs/vec_probe/stream0.f32 \
      --model <snapshots/master> [--limit 424000] [--batch 48]
"""

import argparse
import os
import struct
import sys
import time

import numpy as np
import torch
from sentence_transformers import SentenceTransformer
from tokenizers import Tokenizer


def set_idx(path, n):
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="ascii") as g:
        g.write(str(n))
    os.replace(tmp, path)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--tokenizer", required=True)
    ap.add_argument("--u16", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--idx", default="")
    ap.add_argument("--model", required=True)
    ap.add_argument("--max-seq", type=int, default=512)
    ap.add_argument("--ctx", type=int, default=64)
    ap.add_argument("--win-per-vec", type=int, default=8)
    ap.add_argument("--batch", type=int, default=48)
    ap.add_argument("--off", type=int, default=0)
    ap.add_argument("--limit", type=int, default=0, help="组数上限，0 = 整片")
    ap.add_argument("--device", default="cuda")
    a = ap.parse_args()

    if not a.idx:
        a.idx = a.out + ".idx"

    span = a.win_per_vec * a.ctx
    total_tokens = os.path.getsize(a.u16) // 2
    if total_tokens <= a.off:
        sys.exit("语料比 off 还短")
    total = (total_tokens - a.off) // span
    if a.limit > 0:
        total = min(total, a.limit)

    tok = Tokenizer.from_file(a.tokenizer)
    t0 = time.time()
    model = SentenceTransformer(a.model, device=a.device)
    model.max_seq_length = a.max_seq
    dim = model.get_sentence_embedding_dimension()
    print("模型就绪 %.1fs  dim=%d  device=%s" % (time.time() - t0, dim, a.device), flush=True)
    print("语料 %d 词元 → %d 组（每组 %d 窗 / %d 词元）" % (total_tokens, total, a.win_per_vec, span), flush=True)

    # 预分配：header + total*dim*4，训练侧 mmap 直读
    with open(a.out, "wb") as f:
        f.write(b"TEAC")
        f.write(struct.pack("<IIII", 1, total, dim, 0))   # count 先写满额，有效数以 .idx 为准
        f.truncate(20 + total * dim * 4)
    set_idx(a.idx, 0)

    f = open(a.out, "r+b")
    f.seek(20)
    done = 0
    t1 = time.time()
    last = time.time()

    with open(a.u16, "rb") as src:
        src.seek(a.off * 2)
        while done < total:
            n = min(a.batch, total - done)
            raw = src.read(span * 2 * n)
            got = len(raw) // 2
            if got < span * n:
                n = got // span
                if n <= 0:
                    break
            ids = struct.unpack("<%dH" % (n * span), raw[: n * span * 2])
            texts = []
            for i in range(n):
                seg = ids[i * span:(i + 1) * span]
                try:
                    t = tok.decode(seg)
                except Exception:
                    t = " ".join(str(x) for x in seg)
                t = t.replace("\r", " ").replace("\n", " ").strip()
                texts.append(t if t else " ")
            vecs = model.encode(texts, batch_size=len(texts), normalize_embeddings=True,
                                show_progress_bar=False)
            f.write(np.asarray(vecs, dtype="<f4").tobytes())
            f.flush()
            os.fsync(f.fileno()) if False else None   # 只靠 flush，不 fsync，避免拖慢
            done += n
            set_idx(a.idx, done)
            if time.time() - last > 2.0:
                el = time.time() - t1
                print("已产 %d/%d 组  %.1f 组/秒  显存 %.0f MB"
                      % (done, total, done / el if el > 0 else 0,
                         torch.cuda.memory_allocated() / 2**20), flush=True)
                last = time.time()

    f.close()
    el = time.time() - t1
    print("完成 %d 组  用时 %.1fs  %.1f 组/秒  %s" % (done, el, done / el if el else 0, a.out), flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
