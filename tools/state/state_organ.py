"""BPRT 容器的器官级散件：主件 + 外放器官，双向且逐件校验。

    python tools/state/state_organ.py check    <state>
    python tools/state/state_organ.py split    <state> <dir>
    python tools/state/state_organ.py assemble <dir> <out.state>

器官是"能力"的落盘单位，比容器内部段粗一层：一份主件就是一份权重，词表
这类能力外放成 <主件>.vocab，名字由 base_family.h 的 mem_vocab() 派生。
段级拆分（state_parts.py）是维护手段，不是落盘形态，两者不要混用。

split 复制主件与派生到的全部旁注，写 organ.json 记字节数与 sha256；
assemble 先按 organ.json 逐件复核哈希，任何一件不符就整体中止、不落半个
字节。要防的错是"名字对了内容错了"——那种错不会让 bp_set 拒绝，只会让
词表条数与头里 vocab 对不上，训到最后才发现。

check 只读不写，把主件头、crc、以及词表器官的条数/merges/首尾 id 一并
打出来，条数与头不一致直接判失败。
"""
import hashlib
import json
import os
import struct
import sys
import zlib

MAGIC7, MAGIC6, CVER = 0x42505254, 0x42505253, 1
CHEAD = 96

# 家族旁注后缀，与 base_family.h 的 MEM_SIDE_* 一一对应。
SUFFIXES = ("act", "rig", "v", "w", "exps", "vocab")

# 头里 20 个 u32 的字段名，按偏移排列。
FIELDS = ("magic", "ver", "bytes", "crc", "step", "flags", "vocab", "emb",
          "hid", "layer", "head", "ctx", "ff", "tail", "ch", "wbytes",
          "spk", "lrbase", "matbytes", "segn")


def layer_floats(D, FF):
    return 4 * D * D + 2 * D * FF + 9 * D + FF


def read_head(path):
    with open(path, "rb") as fp:
        b = fp.read(CHEAD)
    if len(b) != CHEAD:
        raise SystemExit("%s 头不足 96 字节" % path)
    vals = struct.unpack("<20I", b[:80])
    head = dict(zip(FIELDS, vals))
    head["tag"] = b[80:96].split(b"\0")[0].decode("ascii", "replace")
    return head


def sha256_of(path):
    h = hashlib.sha256()
    with open(path, "rb") as fp:
        while True:
            chunk = fp.read(1 << 22)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def crc_of(path, wbytes, matbytes):
    """与 lang.c 的 bp_crc32 同口径：覆盖 96 起的负载，不含末尾 4 字节自身。"""
    c = 0
    with open(path, "rb") as fp:
        fp.seek(CHEAD)
        left = wbytes + matbytes
        while left > 0:
            chunk = fp.read(min(1 << 22, left))
            if not chunk:
                raise SystemExit("crc 读不到足量负载，文件被截断")
            c = zlib.crc32(chunk, c)
            left -= len(chunk)
    return c & 0xFFFFFFFF


def wsize_of(head):
    """权重段字节数，与 lang.c 的 bp_wsize() 同口径。

    层内那十二段已经含 ln1/ln2，层外的 lnfw/lnfb 是另外两个 1×D 向量，
    少算它就差 8·D 个字节——gpt2 档正好差 6144，一眼能看出来。
    """
    D, FF, CTX = head["emb"], head["ff"], head["ctx"]
    return 8 + 4 * (head["vocab"] * D) + 4 * head["layer"] * layer_floats(D, FF) \
        + 4 * 2 * D + 4 * (CTX * D)


def siblings(main):
    """主件同目录下、按家族后缀派生的旁注。只认六种后缀，别的不碰。"""
    d = os.path.dirname(os.path.abspath(main))
    base = os.path.basename(main)
    found = {}
    for s in SUFFIXES:
        p = os.path.join(d, "%s.%s" % (base, s))
        if os.path.isfile(p):
            found[s] = p
    return found


def check_vocab(path, head):
    """词表器官与主件的一致性。返回 (ok, lines)。"""
    out = []
    ok = True
    with open(path, "rb") as fp:
        raw = fp.read()
    out.append("词表器官 %s  %d B" % (os.path.basename(path), len(raw)))
    try:
        j = json.loads(raw.decode("utf-8"))
    except Exception as e:
        return False, out + ["  解析失败：%s" % e]

    model = j.get("model") or {}
    voc = model.get("vocab")
    merges = model.get("merges")
    if isinstance(voc, list):
        n = len(voc)
        ids = set(range(n))
    elif isinstance(voc, dict):
        n = len(voc)
        ids = set(voc.values())
    else:
        return False, out + ["  没有 model.vocab，不是 BPE 词表"]

    out.append("  model.type %s  条数 %d  merges %d"
               % (model.get("type", "?"), n, len(merges or [])))
    if n != head["vocab"]:
        ok = False
        out.append("  条数 %d != 头里 vocab %d   ← 这是会训到最后才发现的错"
                   % (n, head["vocab"]))
    else:
        out.append("  条数 %d == 头里 vocab %d" % (n, head["vocab"]))

    missing = set(range(head["vocab"])) - ids
    if missing:
        ok = False
        out.append("  id 不连续，缺 %d 个（前几个 %s）"
                   % (len(missing), sorted(missing)[:5]))

    inv = {v: k for k, v in (voc.items() if isinstance(voc, dict)
                             else enumerate(voc))}
    out.append("  id 0 = %r" % inv.get(0))
    out.append("  id %d = %r" % (head["vocab"] - 1, inv.get(head["vocab"] - 1)))
    return ok, out


def cmd_check(state):
    head = read_head(state)
    ok = True
    print("主件 %s  %d B" % (os.path.basename(state), os.path.getsize(state)))
    if head["magic"] != MAGIC7:
        print("  magic 0x%08X 不是 BPRT" % head["magic"])
        return 1
    print("  magic BPRT  ver %d  tag [%s]  step %d"
          % (head["ver"], head["tag"], head["step"]))
    print("  形状 vocab %d emb %d layer %d head %d ctx %d ff %d"
          % (head["vocab"], head["emb"], head["layer"], head["head"],
             head["ctx"], head["ff"]))
    w = wsize_of(head)
    print("  wbytes %d（按形状算 %d）  matbytes %d"
          % (head["wbytes"], w, head["matbytes"]))
    if w != head["wbytes"]:
        ok = False
        print("  权重段长度与形状不一致")
    if head["bytes"] != os.path.getsize(state):
        ok = False
        print("  头里 bytes %d != 实际 %d" % (head["bytes"],
                                            os.path.getsize(state)))
    c = crc_of(state, head["wbytes"], head["matbytes"])
    if c != head["crc"]:
        ok = False
        print("  crc 重算 0x%08X != 头里 0x%08X" % (c, head["crc"]))
    else:
        print("  crc 0x%08X 重算一致" % c)

    sib = siblings(state)
    if not sib:
        print("器官 无（这个主件不带任何外放能力）")
    for s, p in sorted(sib.items()):
        if s == "vocab":
            vok, lines = check_vocab(p, head)
            ok = ok and vok
            for ln in lines:
                print(ln)
        else:
            print("器官 %s  %d B（数值旁注，宽度由加载端算，这里只报体积）"
                  % (os.path.basename(p), os.path.getsize(p)))

    print("结论 " + ("全部一致" if ok else "有不一致，别拿去训"))
    return 0 if ok else 1


def cmd_split(state, outdir):
    head = read_head(state)
    if head["magic"] != MAGIC7:
        raise SystemExit("不是容器（magic 0x%08X）" % head["magic"])
    sib = siblings(state)
    os.makedirs(outdir, exist_ok=True)

    copies = [(os.path.basename(state), state)]
    organs = {}
    for s, p in sorted(sib.items()):
        name = os.path.basename(p)
        copies.append((name, p))
        organs[s] = name

    files = {}
    for name, src in copies:
        dst = os.path.join(outdir, name)
        with open(src, "rb") as fi, open(dst, "wb") as fo:
            while True:
                chunk = fi.read(1 << 22)
                if not chunk:
                    break
                fo.write(chunk)
        files[name] = {"bytes": os.path.getsize(dst), "sha256": sha256_of(dst)}

    man = {
        "main": os.path.basename(state),
        "organs": organs,
        "files": files,
        "head": {k: head[k] for k in ("ver", "vocab", "emb", "layer", "head",
                                     "ctx", "ff", "wbytes", "crc", "tag",
                                     "step")},
    }
    with open(os.path.join(outdir, "organ.json"), "w", encoding="utf-8") as fp:
        json.dump(man, fp, ensure_ascii=False, indent=2)
        fp.write("\n")

    print("散件 %d 件 -> %s" % (len(files), outdir))
    for name, v in files.items():
        print("  %-24s %12d B  %s" % (name, v["bytes"], v["sha256"][:16]))
    print("  器官 %s" % (organs or "无"))


def cmd_assemble(indir, out):
    man_path = os.path.join(indir, "organ.json")
    if not os.path.isfile(man_path):
        raise SystemExit("%s 里没有 organ.json" % indir)
    with open(man_path, encoding="utf-8") as fp:
        man = json.load(fp)

    # 先全量复核，再动输出：任何一件不符就中止，不留半份。
    for name, v in man["files"].items():
        p = os.path.join(indir, name)
        if not os.path.isfile(p):
            raise SystemExit("缺件 %s" % name)
        n = os.path.getsize(p)
        if n != v["bytes"]:
            raise SystemExit("%s 字节 %d != 记录 %d" % (name, n, v["bytes"]))
        s = sha256_of(p)
        if s != v["sha256"]:
            raise SystemExit("%s 哈希不符\n  实测 %s\n  记录 %s"
                             % (name, s, v["sha256"]))
    print("复核 %d 件全部一致" % len(man["files"]))

    main = os.path.dirname(os.path.abspath(out))
    # 主件名是记录里的权威名：旁注是按 <主件>.act 这样派生的，主件一改名，
    # 旁注立刻对不上号。所以输出名跟主件名不一致时按主件名落盘，而不是照
    # 调用者给的 out 写出去、再回头检查一个不存在的路径。
    main_name = next((n for n in man["files"] if n.endswith(".state")), None)
    if main_name is None:
        raise SystemExit("organ.json 里没有主件（*.state 结尾的那一件）")
    if os.path.basename(out) != main_name:
        print("输出名 %s 与主件名 %s 不同：按主件名写，旁注才与主件同名"
              % (os.path.basename(out), main_name))
        out = os.path.join(main, main_name)
    os.makedirs(main, exist_ok=True)
    for name in man["files"]:
        src = os.path.join(indir, name)
        if os.path.basename(out) == name:
            dst = out
        else:
            dst = os.path.join(main, name)
        with open(src, "rb") as fi, open(dst, "wb") as fo:
            while True:
                chunk = fi.read(1 << 22)
                if not chunk:
                    break
                fo.write(chunk)
        print("  装 %s" % dst)

    # 装完再按主件重新查一遍，确认词表还在、条数还对。
    return cmd_check(out)


def main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 2
    cmd = argv[1]
    if cmd == "check":
        return cmd_check(argv[2])
    if cmd == "split":
        if len(argv) < 4:
            raise SystemExit("split 要两个参数：<state> <dir>")
        cmd_split(argv[2], argv[3])
        return 0
    if cmd == "assemble":
        if len(argv) < 4:
            raise SystemExit("assemble 要两个参数：<dir> <out.state>")
        return cmd_assemble(argv[2], argv[3])
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
