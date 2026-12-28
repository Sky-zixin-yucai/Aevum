"""BPRT 容器与散件之间的双向转换。

    python tools/state/state_parts.py split <state> <dir>
    python tools/state/state_parts.py merge <dir> <out.state>

散件粒度按容器段：wte / layerNN / lnfw / lnfb / wpe，共 layer + 4 个文件，
外加 manifest.json 记形状、段序、各段字节数与来源。

层内不再拆。十二段拼起来才是"一层"，单独拿出一个 wqkv 没有可读的意义，
真要改某一层就整层替换。

为什么要有这条路：一步拼出来的容器是黑盒，wte 后 50000 行如果语义不对，
没法单独拿出来重做，只能整份重导。拆开之后每一段都是可直接替换的文件，
替换完 merge 回去，头、crc 由这里重算。
"""
import json
import os
import struct
import sys
import zlib

MAGIC7, MAGIC6, CVER = 0x42505254, 0x42505253, 1
CHEAD = 96


def layer_floats(D, FF):
    return 4 * D * D + 2 * D * FF + 9 * D + FF


def read_head(fp):
    fp.seek(0)
    b = fp.read(CHEAD)
    if len(b) != CHEAD:
        raise SystemExit("头不足 96 字节")
    h = list(struct.unpack("<20I", b[:80]))
    tag = b[80:96].split(b"\0")[0].decode("ascii", "replace")
    return h, tag


def plan(h):
    """按头里的形状排出段表：[('wte', bytes), ('l00', bytes), ...]"""
    ver, total, crc, step, flags, V, D, HID, L, H, CTX, FF = h[1], h[2], h[3], h[4], h[5], h[6], h[7], h[8], h[9], h[10], h[11], h[12]
    wbytes = h[15]
    lflt = layer_floats(D, FF)
    parts = [("wte", 4 * V * D)]
    for i in range(L):
        parts.append(("l%02d" % i, 4 * lflt))
    parts += [("lnfw", 4 * D), ("lnfb", 4 * D), ("wpe", 4 * CTX * D)]
    return dict(ver=ver, total=total, crc=crc, step=step, flags=flags, V=V, D=D,
                HID=HID, L=L, H=H, CTX=CTX, FF=FF, wbytes=wbytes, tag=None,
                parts=parts)


def cmd_split(state, outdir):
    fp = open(state, "rb")
    h, tag = read_head(fp)
    if h[0] != MAGIC7:
        raise SystemExit("不是容器（magic 0x%08X）" % h[0])
    p = plan(h)
    p["tag"] = tag

    body = sum(n for _, n in p["parts"])
    if body != p["wbytes"] - 8:
        raise SystemExit("段表合计 %d B，头里 wbytes-8 = %d B" % (body, p["wbytes"] - 8))

    os.makedirs(outdir, exist_ok=True)
    fp.seek(CHEAD)
    m6, step = struct.unpack("<II", fp.read(8))
    if m6 != MAGIC6:
        raise SystemExit("权重段魔数不对")
    p["step"] = step

    for name, nb in p["parts"]:
        b = fp.read(nb)
        if len(b) != nb:
            raise SystemExit("读 %s 时提前结束" % name)
        with open(os.path.join(outdir, name + ".bin"), "wb") as g:
            g.write(b)
    fp.close()

    man = {k: v for k, v in p.items() if k != "parts"}
    man["parts"] = [{"name": n, "bytes": b} for n, b in p["parts"]]
    with open(os.path.join(outdir, "manifest.json"), "w", encoding="utf-8") as g:
        json.dump(man, g, ensure_ascii=False, indent=1)

    print("拆出 %d 个散件 -> %s" % (len(p["parts"]), outdir))
    print("形状 V/D/HID/L/H/CTX/FF = %d/%d/%d/%d/%d/%d/%d" % (p["V"], p["D"], p["HID"], p["L"], p["H"], p["CTX"], p["FF"]))
    print("段合计 %d B，tag %s，step %d" % (body, tag, step))
    for n, b in p["parts"][:3]:
        print("  %-5s %d B" % (n, b))
    print("  ...（共 %d 段）" % len(p["parts"]))
    return 0


def cmd_merge(indir, out):
    with open(os.path.join(indir, "manifest.json"), encoding="utf-8") as g:
        man = json.load(g)
    parts = [(d["name"], d["bytes"]) for d in man["parts"]]

    body = sum(n for _, n in parts)
    if body != man["wbytes"] - 8:
        raise SystemExit("散件合计 %d B，manifest 要 %d B" % (body, man["wbytes"] - 8))

    crc = 0
    with open(out, "wb") as fp:
        fp.write(b"\0" * CHEAD)
        head2 = struct.pack("<II", MAGIC6, man["step"])
        fp.write(head2)
        crc = zlib.crc32(head2, crc)
        for name, nb in parts:
            b = open(os.path.join(indir, name + ".bin"), "rb").read()
            if len(b) != nb:
                raise SystemExit("%s 长度 %d，manifest 记 %d" % (name, len(b), nb))
            fp.write(b)
            crc = zlib.crc32(b, crc)
        c = crc & 0xFFFFFFFF
        fp.seek(0, os.SEEK_END)
        fp.write(struct.pack("<I", c))
        total = CHEAD + 8 + body + 4

        h = [0] * 20
        h[0] = MAGIC7
        h[1] = man["ver"] or CVER
        h[2] = total
        h[3] = c
        h[4] = man["step"]
        h[5] = man.get("flags", 0)
        h[6] = man["V"]
        h[7] = man["D"]
        h[8] = man["HID"]
        h[9] = man["L"]
        h[10] = man["H"]
        h[11] = man["CTX"]
        h[12] = man["FF"]
        h[15] = man["wbytes"]
        h[19] = 1
        fp.seek(0)
        fp.write(struct.pack("<20I", *h))
        fp.write((man["tag"] or "").encode("ascii")[:16].ljust(16, b"\0"))

    print("合回 %s" % out)
    print("file %d B，crc 0x%08X，tag %s" % (total, c, man["tag"]))
    return 0


def main(argv):
    if len(argv) < 4:
        print("usage: state_parts.py split <state> <dir> | merge <dir> <out.state>")
        return 1
    if argv[1] == "split":
        return cmd_split(argv[2], argv[3])
    if argv[1] == "merge":
        return cmd_merge(argv[2], argv[3])
    print("未知子命令 %s" % argv[1])
    return 1


sys.exit(main(sys.argv))
