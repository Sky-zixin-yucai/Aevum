"""把 PC 训练出来的 behavior.state 压到 S31 板核的容量上。

训练机按 MEM_UNITS_MAX=3 / MEM_HID_MAX=64 存快照，段 1 里的行为网是
462,124 B；S31 的核按 MEM_UNITS_MAX=2 / MEM_HID_MAX=32 编译，行为网只有
161,996 B。两者布局的差别只在 unit[] 里的行宽/列宽，前后的字段一模一样。

所以这里做的不是训练、不是裁剪精度，只是把 active 的 32 宽重新排进 32 宽的
槽位、把多出来的容量清零。凡是 active 区间之外的行列，板核本来就不会读到。

用法：
    python tools/gpu/s31pack.py dist/models/behavior.state out.state
"""

import struct
import sys
import zlib

DIM = 16
IN_WIDTH = 18
DRIVES = 8
PRED_IN = 25
PER_UNIT_SLOTS = 9

# unit[] 之前的字节数（in_w/in_b/gate/q1..v2），与容量无关
UNIT_OFF = 6848
# unit[] 之后的字节数（units/hid/subnet_res/unit_res/tri/out/predict）
TAIL = 4172


def proc_bytes(hid_max):
    return (hid_max * DIM * 3 + hid_max + DIM * hid_max + DIM) * 4


def unit_bytes(hid_max):
    return PER_UNIT_SLOTS * proc_bytes(hid_max) + 32  # +unit_w/fuse/order/pad


def repack_unit(src, dst, dst_at, hid_from, hid_to):
    """把一个 unit 从 hid_from 宽的布局搬进 hid_to 宽的布局。"""
    sp = 0
    dp = dst_at
    n = min(hid_from, hid_to)
    w1_cols = DIM * 3
    for _slot in range(PER_UNIT_SLOTS):
        for _row in range(n):
            dst[dp:dp + w1_cols * 4] = src[sp:sp + w1_cols * 4]
            sp += w1_cols * 4
            dp += w1_cols * 4
        sp += (hid_from - n) * w1_cols * 4
        dp += (hid_to - n) * w1_cols * 4

        dst[dp:dp + n * 4] = src[sp:sp + n * 4]
        sp += hid_from * 4
        dp += hid_to * 4

        for _row in range(DIM):
            dst[dp:dp + n * 4] = src[sp:sp + n * 4]
            sp += hid_from * 4
            dp += hid_to * 4

        dst[dp:dp + DIM * 4] = src[sp:sp + DIM * 4]
        sp += DIM * 4
        dp += DIM * 4

    dst[dp:dp + 32] = src[sp:sp + 32]
    return dp + 32


def find_capacity(wbytes):
    for hid in (16, 32, 64, 96, 128):
        for nu in (1, 2, 3, 4, 5, 6, 8):
            if UNIT_OFF + unit_bytes(hid) * nu + TAIL == wbytes:
                return hid, nu
    return None, None


def main():
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    src_path, dst_path = sys.argv[1], sys.argv[2]
    d = bytearray(open(src_path, 'rb').read())

    magic, ver, nbytes, dim, steps, _crc, nsec, flags = struct.unpack_from('<8I', d, 0)
    if magic != 0x4B50434D or ver != 5 or dim != DIM:
        print('not a v5 dim16 state:', hex(magic), ver, dim)
        return 1

    off = 32
    secs = []
    for _ in range(nsec):
        sid, sb = struct.unpack_from('<II', d, off)
        secs.append((off, sid, sb))
        off += 8 + sb

    wsec = [s for s in secs if s[1] == 1]
    if not wsec:
        print('no weights section')
        return 1
    hdr_at, _, _sbytes = wsec[0]
    body = hdr_at + 8
    wmagic, _wver, wbytes, lbytes = struct.unpack_from('<4I', d, body)
    if wmagic != 0x314B4257:
        print('weights tag is not WBK1')
        return 1

    hid_from, units_from = find_capacity(wbytes)
    if hid_from is None:
        print('unknown source capacity: wbytes', wbytes)
        return 1

    wsrc = bytes(d[body + 16:body + 16 + wbytes])
    print('source: wbytes', wbytes, 'hid_max', hid_from, 'units_max', units_from,
          'section', _sbytes, 'lbytes', lbytes)

    tail_at = UNIT_OFF + unit_bytes(hid_from) * units_from
    active_units, active_hid = struct.unpack_from('<II', wsrc, tail_at)
    print('active: units', active_units, 'hid', active_hid,
          'steps', struct.unpack_from('<I', wsrc, UNIT_OFF + TAIL - 20)[0])

    hid_to = 32
    if active_units > 2 or active_hid > hid_to:
        print('does not fit the board core:', active_units, active_hid)
        return 1

    out_w = bytearray(UNIT_OFF + unit_bytes(hid_to) * 2 + TAIL)
    out_w[0:UNIT_OFF] = wsrc[0:UNIT_OFF]
    for u in range(active_units):
        s = UNIT_OFF + u * unit_bytes(hid_from)
        repack_unit(wsrc[s:s + unit_bytes(hid_from)], out_w,
                    UNIT_OFF + u * unit_bytes(hid_to), hid_from, hid_to)
    # units/hid/残差/三平衡/输出/预测头整体搬过去（它们与容量无关）
    dst_tail = UNIT_OFF + unit_bytes(hid_to) * 2
    out_w[dst_tail:dst_tail + TAIL] = wsrc[tail_at:tail_at + TAIL]
    struct.pack_into('<I', out_w, dst_tail + TAIL - 20,
                     struct.unpack_from('<I', wsrc, tail_at + TAIL - 20)[0])

    new_wbytes = len(out_w)
    blob = bytearray()
    blob += struct.pack('<II', 1, 16 + new_wbytes + lbytes)
    blob += struct.pack('<4I', 0x314B4257, 1, new_wbytes, lbytes)
    blob += bytes(out_w)
    if lbytes:
        blob += d[body + 16 + wbytes:body + 16 + wbytes + lbytes]

    rest = bytearray()
    for s_off, sid, sb in secs:
        if sid == 1:
            continue
        rest += d[s_off:s_off + 8 + sb]

    payload = blob + rest
    head = struct.pack('<8I', 0x4B50434D, 5, len(payload), DIM, steps, 0, nsec, flags)
    packed = bytearray(head + payload)
    struct.pack_into('<I', packed, 20, zlib.crc32(bytes(payload)) & 0xFFFFFFFF)
    open(dst_path, 'wb').write(bytes(packed))
    print('wrote', dst_path, len(packed), 'B  weights', new_wbytes)
    return 0


if __name__ == '__main__':
    sys.exit(main())
