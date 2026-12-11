# chat_talk.py —— 边训练边看效果：CPU 上的语言对话器
#
# 分工：Python 管 BPE 编码/解码（tokenizers），chat_cpu.exe 管那次昂贵的前向。
# 权重读 --state 给的那份主件 —— 训练每段把它原子替换一次（写 tmp 再同卷改名），
# 所以任何时候打开都是完整的一份，不存在半截。
# 每轮开口前查一次主件的时间戳：变了就重载，载入约 0.1 秒，无感。
# CPU 推理不占 GPU，训练照跑。
#
# 路径一律由参数或 AEVUM_CHAT_* 环境变量给出：主件、二进制、分词器、词表都在
# 被忽略目录里，换台机器就不存在，脚本不猜默认件，也不写死任何具体档名。

import os
import struct
import subprocess
import sys
import time
from pathlib import Path

EXE = None
TOK = None
STATE = None
VOCAB = None
CTX = 64
MCPK_MAGIC = 0x4B50434D


def _bytes_to_unicode():
    """GPT-2 的字节→可见字符表。ByteLevel 词表里的 Ġ、Ċ 就是它的产物。"""
    bs = (list(range(ord("!"), ord("~") + 1))
          + list(range(ord("¡"), ord("¬") + 1))
          + list(range(ord("®"), ord("ÿ") + 1)))
    cs = bs[:]
    n = 0
    for b in range(256):
        if b not in bs:
            bs.append(b)
            cs.append(256 + n)
            n += 1
    return {chr(c): b for b, c in zip(bs, cs)}


class Decoder:
    """按字节累积再解 UTF-8。

    不能一个 token 一个 token 地 decode：中文在 BPE 里常常被切成半个字，
    单独解就是一串 �。这里把字节攒着，只吐“已经完整”的那一段。
    """

    def __init__(self, vocab_path):
        t2b = _bytes_to_unicode()
        self.id2b = {}
        with open(vocab_path, "r", encoding="utf-8") as f:
            for line in f:
                i, t = line.rstrip("\n").split("\t", 1)
                self.id2b[int(i)] = bytes(t2b[c] for c in t if c in t2b)
        self.buf = b""

    def feed(self, tid):
        self.buf += self.id2b.get(tid, b"")
        best = 0
        for cut in range(len(self.buf), -1, -1):
            try:
                self.buf[:cut].decode("utf-8")
            except UnicodeDecodeError:
                continue
            best = cut
            break
        s = self.buf[:best].decode("utf-8") if best else ""
        self.buf = self.buf[best:]
        return s


def read_head(path):
    """MCPK v5 头 32 字节：bytes@8、dim@12、steps@16、crc@20。"""
    try:
        st = path.stat()
        with open(path, "rb") as f:
            h = f.read(32)
        if len(h) < 32:
            return None
        if struct.unpack("<I", h[0:4])[0] != MCPK_MAGIC:
            return None
        if st.st_size < 1_000_000:
            return None
        return {
            "size": st.st_size,
            "mtime": st.st_mtime,
            "steps": struct.unpack("<I", h[16:20])[0],
        }
    except OSError:
        return None


class Engine:
    """常驻的 chat_cpu 子进程；权重换代时整只换掉，旧版等新版起来再收。"""

    def __init__(self, exe, temp, topk):
        self.exe = exe
        self.temp_q = int(temp * 65536)
        self.topk = topk
        self.proc = None
        self.stamp = None

    def _spawn(self, path):
        p = subprocess.Popen(
            [str(self.exe), str(path), str(self.temp_q), str(self.topk)],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            text=True, encoding="utf-8", bufsize=1,
        )
        # 等它把权重读完、打出那句“权重已载入”，再开始收输入。
        for line in p.stderr:
            sys.stderr.write("  " + line)
            sys.stderr.flush()
            if "权重已载入" in line:
                return p
            if "拒绝" in line or "打不开" in line or "没有段" in line:
                p.wait()
                return None
        p.wait()
        return None

    def ensure(self):
        """主件变了就换新进程；换失败就继续用旧的那份。"""
        info = read_head(STATE)
        if not info:
            return self.proc is not None
        stamp = (info["mtime"], info["size"])
        if self.proc and stamp == self.stamp:
            return True

        p = self._spawn(STATE)
        if p is None:
            print("[权重] 主件打不开或载入被拒，沿用上一版", file=sys.stderr)
            return self.proc is not None
        if self.proc:
            try:
                self.proc.stdin.close()
                self.proc.terminate()
            except Exception:
                pass
        self.proc, self.stamp = p, stamp
        ts = time.strftime("%H:%M:%S", time.localtime(info["mtime"]))
        print(f"[权重] 主件 {ts} · {info['size'] / 1e6:.1f} MB · "
              f"第 {info['steps']:,} 步", file=sys.stderr)
        return True

    def forward(self, ids):
        ctx = list(ids)[-CTX:]
        ctx = [0] * (CTX - len(ctx)) + ctx
        self.proc.stdin.write(" ".join(map(str, ctx)) + "\n")
        self.proc.stdin.flush()
        return int(self.proc.stdout.readline())

    def close(self):
        if self.proc:
            try:
                self.proc.stdin.close()
                self.proc.terminate()
            except Exception:
                pass


def _parse_args():
    """四个路径都要显式给：参数优先，其次是 AEVUM_CHAT_* 环境变量。"""
    import argparse

    ap = argparse.ArgumentParser(
        description="CPU 语言对话器：读 --state 给的主件，训练同时在线看效果。")
    ap.add_argument("--state", default=os.environ.get("AEVUM_CHAT_STATE"),
                    help="模型主件（MCPK v5 的 .state）")
    ap.add_argument("--exe", default=os.environ.get("AEVUM_CHAT_EXE"),
                    help="chat_cpu 可执行文件")
    ap.add_argument("--tok", default=os.environ.get("AEVUM_CHAT_TOK"),
                    help="tokenizer.json")
    ap.add_argument("--vocab", default=os.environ.get("AEVUM_CHAT_VOCAB"),
                    help="词表，逐行 id<TAB>token")
    ap.add_argument("--ctx", type=int,
                    default=int(os.environ.get("AEVUM_CHAT_CTX") or 64),
                    help="窗口长度，默认 64")
    ap.add_argument("--temp", type=float, default=0.8)
    ap.add_argument("--topk", type=int, default=40)
    ap.add_argument("--nnew", type=int, default=16,
                    help="每轮续写多少个 token")
    a = ap.parse_args()
    missing = [n for n in ("state", "exe", "tok", "vocab") if not getattr(a, n)]
    if missing:
        ap.error("缺少 " + " / ".join("--" + m for m in missing)
                 + "：这些文件都在被忽略目录里，脚本不猜默认件")
    return a


def main():
    global EXE, TOK, STATE, VOCAB, CTX
    a = _parse_args()
    STATE = Path(a.state)
    EXE = Path(a.exe)
    TOK = Path(a.tok)
    VOCAB = Path(a.vocab)
    CTX = a.ctx
    temp = a.temp
    topk = a.topk
    nnew = a.nnew

    from tokenizers import Tokenizer

    # 控制台按 UTF-8 走，不然中文输入会变成一串问号。
    for stream in (sys.stdin, sys.stdout, sys.stderr):
        try:
            stream.reconfigure(encoding="utf-8", errors="replace")
        except Exception:
            pass

    tok = Tokenizer.from_file(str(TOK))
    eng = Engine(EXE, temp, topk)
    if not eng.ensure():
        print(f"权重读不进来：{STATE}", file=sys.stderr)
        return 1

    print(f"温度 {temp} / top-k {topk} / 每次续写 {nnew} 个 token。"
          f"空行退出。", file=sys.stderr)
    print(f"权重在线：{STATE}（每轮自动跟最新）", file=sys.stderr)
    try:
        while True:
            try:
                text = input("\n你> ").strip()
            except (EOFError, KeyboardInterrupt):
                break
            if not text:
                break
            eng.ensure()
            ids = tok.encode(text).ids
            print("它> ", end="", flush=True)
            dec = Decoder(str(VOCAB))
            for _ in range(nnew):
                t = eng.forward(ids)
                if t == 0:          # <|endoftext|>
                    break
                ids.append(t)
                print(dec.feed(t), end="", flush=True)
            print()
    finally:
        eng.close()


if __name__ == "__main__":
    main()
