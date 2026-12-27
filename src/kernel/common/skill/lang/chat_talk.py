# chat_talk.py —— 边训练边看效果：CPU 上的语言对话器
#
# 分工：Python 管 BPE 编码/解码（tokenizers）与打包对齐，chat_cpu.exe 管那次昂贵的前向。
#
# 权重只要给 --state 一份就行，两种形态都认：
#   · 主件（带段 4 的 MCPK，森林 + 语言）—— 直接用；
#   · 训练产物（单段 .state，语言块在段 1）—— 段 1 里套着 16 字节 'WBK1' 子头，
#     这里把它剥掉、按"头 + 段 4"重写成一份临时主件，chat_cpu 才收。
#   以前这一步要人手截字节再跑 m12mk，段号、子头、CRC 任何一处对不上就是
#   "拒绝"，忘了就以为模型坏了。现在全在脚本里，错也只错一次、报得出原因。
#
# chat_cpu 的网络形状是编译期定死的，一只 exe 只认一种宽度。所以 --exe 不给时，
# 按文件名里的规模提示挑（build\ 与 dist\bin\ 下所有 chat_cpu*.exe 都会试），
# 试到哪只报"权重已载入"就用哪只；全都不认再报错，并列出试过哪些。
#
# 每轮开口前查一次主件的时间戳：变了就重载，载入约 0.1 秒，无感。
# CPU 推理不占 GPU，训练照跑。
#
# 路径默认件只由 --state 推出来（同目录、以及仓库 dist\corpus 下唯一的
# tokenizer.json / vocab.txt）；也可用参数或 AEVUM_CHAT_* 环境变量覆盖。

import os
import struct
import subprocess
import sys
import time
import zlib
from pathlib import Path

EXE = None
TOK = None
STATE = None
VOCAB = None
CTX = 64
MCPK_MAGIC = 0x4B50434D
BP_MAGIC6 = 0x42505253
WBK_MAGIC = 0x314B4257
SEG_LANG = 4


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
        seq = 0
        with open(vocab_path, "r", encoding="utf-8") as f:
            for line in f:
                line = line.rstrip("\n")
                if not line:
                    continue
                if "\t" in line:
                    # 常见形态：id<TAB>token
                    i, t = line.split("\t", 1)
                    tid = int(i)
                else:
                    # 只有 token 的形态：按行号当 id
                    tid, t = seq, line
                seq += 1
                self.id2b[tid] = bytes(t2b[c] for c in t if c in t2b)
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
    """认两种档：老主件 MCPK v5（32 字节头）、新标准层 BP_MAGIC6（8 字节头）。

    老：bytes@8、dim@12、steps@16、crc@20、sections@24。
    新：magic@0、step@4，之后直接是张量，没有段表。
    """
    try:
        st = path.stat()
        with open(path, "rb") as f:
            h = f.read(32)
        if len(h) < 8:
            return None
        magic = struct.unpack("<I", h[0:4])[0]
        if magic == BP_MAGIC6:
            return {
                "size": st.st_size,
                "mtime": st.st_mtime,
                "steps": struct.unpack("<I", h[4:8])[0],
                "dim": 0,
                "sections": 1,
                "kind": "std",
            }
        if magic != MCPK_MAGIC:
            return None
        if len(h) < 32 or st.st_size < 1_000_000:
            return None
        return {
            "size": st.st_size,
            "mtime": st.st_mtime,
            "steps": struct.unpack("<I", h[16:20])[0],
            "dim": struct.unpack("<I", h[12:16])[0],
            "sections": struct.unpack("<I", h[24:28])[0],
            "kind": "mcpk",
        }
    except OSError:
        return None


def take_lang(path):
    """从任意一份 .state 里取出纯语言块。

    段表是内联的：32 字节头之后，反复 (id, len, payload)。
    返回 (语言块字节, 头里的步数, 说明)。段 4 优先；只有段 1 时剥 'WBK1' 子头。
    """
    with open(path, "rb") as f:
        h = f.read(32)
        if len(h) < 32 or struct.unpack("<I", h[0:4])[0] != MCPK_MAGIC:
            raise SystemExit(f"不是 MCPK：{path}")
        steps = struct.unpack("<I", h[16:20])[0]
        secs = struct.unpack("<I", h[24:28])[0]
        off = 32
        seg4 = None
        seg1 = None
        for _ in range(secs):
            f.seek(off)
            e = f.read(8)
            if len(e) < 8:
                break
            sid, ln = struct.unpack("<II", e)
            if sid == SEG_LANG:
                f.seek(off + 8)
                seg4 = (f.read(ln), ln)
            elif sid == 1 and seg1 is None:
                f.seek(off + 8)
                seg1 = (f.read(ln), ln)
            off += 8 + ln

    if seg4 is not None:
        blob, ln = seg4
        if struct.unpack("<I", blob[0:4])[0] == WBK_MAGIC:
            # 段 4 里还套着行为网子头（老件才会这样）：剥掉，语言块按声明长度走。
            declared = struct.unpack("<I", blob[12:16])[0]
            blob = blob[16:16 + declared]
            return blob, steps, f"段4 剥 WBK1 子头（→{len(blob)} B）"
        return blob, steps, f"段4 直接用（{ln} B，主件）"

    if seg1 is None:
        raise SystemExit(f"这份文件既没有段 4 也没有段 1：{path}")

    blob, ln = seg1
    if struct.unpack("<I", blob[0:4])[0] == WBK_MAGIC:
        declared = struct.unpack("<I", blob[12:16])[0]
        blob = blob[16:16 + declared]
        return blob, steps, f"段1 剥 WBK1 子头（{ln}→{len(blob)} B，训练产物）"
    return blob, steps, f"段1 整块当语言块（{ln} B）"


def make_main(lang, steps, out_path):
    """把一段语言块写成 chat_cpu 认的临时主件：头 + 一个内联段 4。"""
    total = 32 + 8 + len(lang)
    buf = bytearray(total)
    struct.pack_into("<II", buf, 32, SEG_LANG, len(lang))
    buf[40:] = lang
    struct.pack_into("<IIIIIIII", buf, 0,
                     MCPK_MAGIC, 5, total - 32, 128, steps,
                     zlib.crc32(bytes(buf[32:])), 1, 0)
    tmp = out_path.with_suffix(out_path.suffix + ".tmp")
    with open(tmp, "wb") as f:
        f.write(buf)
    os.replace(tmp, out_path)
    return out_path


def cached_main(path):
    """训练产物 → 临时主件（放在权重同目录的 .chat_cache 下，同一份只写一次）。"""
    lang, steps, why = take_lang(path)
    cache = path.parent / ".chat_cache"
    cache.mkdir(exist_ok=True)
    out = cache / f"{path.name}.seg4.state"
    if out.exists() and out.stat().st_size == 40 + len(lang):
        try:
            old, _s, _w = take_lang(out)
            if old == lang:
                return out, why
        except SystemExit:
            pass
    return make_main(lang, steps, out), why


def _repo_root():
    return Path(__file__).resolve().parents[5]


def _guess_exe(kind):
    """按档挑后端：新档要 std_chat，老档要 chat_cpu；新的排前面。"""
    root = _repo_root()
    pre = "std_chat" if kind == "std" else "chat_cpu"
    names = []
    for d in (root / "build", root / "dist" / "bin"):
        if d.is_dir():
            names += [p for p in d.glob(pre + "*.exe") if p.is_file()]
    names.sort(key=lambda p: p.stat().st_mtime, reverse=True)
    return names


def resolve_main(state, kind):
    """新档原样交给 std_chat；老档才需要剥段重写成临时主件。"""
    if kind == "std":
        return state, "标准层 BP_MAGIC6（原样交给 std_chat）"
    return cached_main(state)


class Engine:
    """常驻的 chat_cpu 子进程；权重换代时整只换掉，旧版等新版起来再收。"""

    def __init__(self, exes, temp, topk, kind):
        self.exes = list(exes)
        self.exe = None
        self.kind = kind
        self.temp_q = int(temp * 65536)
        self.topk = topk
        self.proc = None
        self.stamp = None

    def _spawn(self, exe, path):
        try:
            p = subprocess.Popen(
                [str(exe), str(path), str(self.temp_q), str(self.topk)],
                stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                text=True, encoding="utf-8", bufsize=1,
            )
        except OSError as e:
            return None, f"{exe.name}: 起不来 {e}"
        # 等它把权重读完、打出那句“权重已载入”，再开始收输入。
        for line in p.stderr:
            sys.stderr.write("  " + line)
            sys.stderr.flush()
            if "权重已载入" in line:
                return p, None
            if "拒绝" in line or "打不开" in line or "没有段" in line or "不是 MCPK" in line:
                p.wait()
                return None, f"{exe.name}: {line.strip()}"
        p.wait()
        return None, f"{exe.name}: 没有载入就退出了"

    def ensure(self, path):
        """主件变了就换新进程；换失败就继续用旧的那份。"""
        info = read_head(path)
        if not info:
            return self.proc is not None
        stamp = (info["mtime"], info["size"])
        if self.proc and stamp == self.stamp:
            return True

        reasons = []
        order = ([self.exe] if self.exe else []) + [e for e in self.exes if e != self.exe]
        for exe in order:
            p, why = self._spawn(exe, path)
            if p is not None:
                if self.proc:
                    try:
                        self.proc.stdin.close()
                        self.proc.terminate()
                    except Exception:
                        pass
                self.proc, self.stamp, self.exe = p, stamp, exe
                ts = time.strftime("%H:%M:%S", time.localtime(info["mtime"]))
                print(f"[权重] 主件 {ts} · {info['size'] / 1e6:.1f} MB · "
                      f"第 {info['steps']:,} 步 · {exe.name}", file=sys.stderr)
                return True
            reasons.append(why)
        print("[权重] 没有一只 exe 认这份权重：", file=sys.stderr)
        for r in reasons:
            print("  " + r, file=sys.stderr)
        print("[权重] 沿用上一版", file=sys.stderr)
        return self.proc is not None

    def forward(self, ids):
        ctx = list(ids)[-CTX:]
        if self.kind == "std":
            # 新档：把有效长度一起发过去，窗口从位置 0 开始贴。
            self.proc.stdin.write(str(len(ctx)) + " " + " ".join(map(str, ctx)) + "\n")
        else:
            # 老档：chat_cpu 固定按第 CTX-1 位出结果，只能前面补 eos 顶上。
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


def _find_corpus_file(name):
    r"""仓库 dist\corpus 下按文件名找唯一一份：找不到或有多种就报清楚。"""
    hits = sorted(_repo_root().glob(f"dist/corpus/**/{name}"))
    if len(hits) == 1:
        return hits[0]
    if not hits:
        return None
    raise SystemExit(f"{name} 有多份，" + " / ".join(str(h) for h in hits)
                     + "：请用参数指定")


def _parse_args():
    """--state 必给；其余能推就推，推不出来才要求显式给。"""
    import argparse

    ap = argparse.ArgumentParser(
        description="CPU 语言对话器：读 --state 给的权重（主件或训练产物都行），"
                    "训练同时在线看效果。")
    ap.add_argument("--state", default=os.environ.get("AEVUM_CHAT_STATE"),
                    help="权重：主件 .state 或训练产物的单段 .state")
    ap.add_argument("--exe", default=os.environ.get("AEVUM_CHAT_EXE"),
                    help="chat_cpu 可执行文件；不给就按规模自动挑")
    ap.add_argument("--tok", default=os.environ.get("AEVUM_CHAT_TOK"),
                    help="tokenizer.json；不给就在 state 同目录 / dist\\corpus 下找")
    ap.add_argument("--vocab", default=os.environ.get("AEVUM_CHAT_VOCAB"),
                    help="词表，逐行 id<TAB>token；同上")
    ap.add_argument("--ctx", type=int,
                    default=int(os.environ.get("AEVUM_CHAT_CTX") or 64),
                    help="窗口长度，默认 64")
    ap.add_argument("--temp", type=float, default=0.8)
    ap.add_argument("--topk", type=int, default=40)
    ap.add_argument("--nnew", type=int, default=16,
                    help="每轮续写多少个 token")
    ap.add_argument("--prompt", action="append", default=[],
                    help="非交互模式下要喂的句子，可以给多次")
    ap.add_argument("--prompts", default=None,
                    help="非交互模式：从文件读，一行一句")
    a = ap.parse_args()
    if not a.state:
        ap.error("缺少 --state：权重路径必给")
    return a


def main():
    global EXE, TOK, STATE, VOCAB, CTX
    a = _parse_args()
    STATE = Path(a.state)
    if not STATE.is_file():
        raise SystemExit(f"权重不存在：{STATE}")
    TOK = Path(a.tok) if a.tok else None
    VOCAB = Path(a.vocab) if a.vocab else None
    if not TOK:
        TOK = STATE.with_name("tokenizer.json")
        if not TOK.is_file():
            TOK = _find_corpus_file("tokenizer.json")
    if not VOCAB:
        VOCAB = STATE.with_name("vocab.txt")
        if not VOCAB.is_file():
            VOCAB = _find_corpus_file("vocab.txt")
    if not TOK or not VOCAB:
        raise SystemExit("找不到 tokenizer.json / vocab.txt，请用 --tok/--vocab 指定")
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
    head = read_head(STATE)
    kind = head["kind"] if head else "mcpk"
    main_file, why = resolve_main(STATE, kind)
    print(f"[权重] {STATE} → {why}", file=sys.stderr)

    exes = [Path(a.exe)] if a.exe else _guess_exe(kind)
    if not exes:
        raise SystemExit("找不到后端 exe（新档要 std_chat*.exe，老档要 chat_cpu*.exe），"
                         "请用 --exe 指定")
    if a.exe:
        exes = [Path(a.exe)]

    eng = Engine(exes, temp, topk, kind)
    eng.ensure(main_file)
    if not eng.proc:
        print(f"权重读不进来：{main_file}", file=sys.stderr)
        return 1

    print(f"温度 {temp} / top-k {topk} / 每次续写 {nnew} 个 token。", file=sys.stderr)
    print(f"权重在线：{STATE}（每轮自动跟最新）", file=sys.stderr)
    print(f"分词：{TOK}；词表：{VOCAB}", file=sys.stderr)

    prompts = list(a.prompt)
    if a.prompts:
        with open(a.prompts, "r", encoding="utf-8") as f:
            prompts += [ln.strip() for ln in f if ln.strip()]

    def one_round(text):
        f2, _why = resolve_main(STATE, kind)
        eng.ensure(f2)
        if not eng.proc:
            return
        ids = tok.encode(text).ids
        print(f"你> {text}")
        print("它> ", end="", flush=True)
        dec = Decoder(str(VOCAB))
        for _ in range(nnew):
            t = eng.forward(ids)
            if t == 0:          # <|endoftext|>
                break
            ids.append(t)
            print(dec.feed(t), end="", flush=True)
        tail = dec.buf.decode("utf-8", errors="replace") if dec.buf else ""
        print(tail + "\n")

    try:
        if prompts:
            for text in prompts:
                one_round(text)
        else:
            while True:
                try:
                    text = input("\n你> ").strip()
                except (EOFError, KeyboardInterrupt):
                    break
                if not text:
                    break
                one_round(text)
    finally:
        eng.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
