"""
把一个平铺的二进制正文包成 ESP 镜像（header 24 B + 段头 8 B + 正文 + 校验和）。

字段按本机读到的厂测镜像反解出来的：
  0x10000: e9 05 02 1f 7a 0a 00 2f ee 00 00 00 20 00 00 00
           00 63 00 00 00 00 00 01
  magic=0xE9, segs=5, spi_mode=2(DIO), speed/size=0x1F(80MHz/2MB),
  entry=0x2F000A7A, wp_pin=0xEE, chip_id=0x0020, min_rev=0x00,
  min_rev_full=0x0000, max_rev_full=0x0063, hash_appended=1
"""

import argparse
import hashlib
import struct
from pathlib import Path


def app_desc(project: str, version: str, idf_ver: str) -> bytes:
    """256 字节 esp_app_desc_t。esp_image 校验要求段 0 至少这么长，且以魔数开头。"""
    d = bytearray()
    d += struct.pack("<IIII", 0xABCD5432, 0, 0, 0)        # magic, secure_version, reserv1[2]
    d += version.encode()[:31].ljust(32, b"\x00")
    d += project.encode()[:31].ljust(32, b"\x00")
    d += b"00:00:00".ljust(16, b"\x00")
    d += b"Jan  1 2026".ljust(16, b"\x00")
    d += idf_ver.encode()[:31].ljust(32, b"\x00")
    d += b"\x00" * 32                                      # app_elf_sha256
    d += b"\x00" * 80                                      # reserv2[20]
    assert len(d) == 256, len(d)
    return bytes(d)


def build(payload: bytes, load_addr: int, entry: int, out: Path,
          chip_id: int, hash_appended: bool,
          desc_addr: int = 0x40000020) -> None:
    segs = [
        # 段 0：应用描述表。bootloader 要求在段 0 里找到 0xABCD5432。
        (desc_addr, app_desc("fortuna-bringup", "0.0.1", "v6.2-dev")),
        # 段 1：哑映射段。S31 的 D/I 共址窗口要求映射段恰好 2 个
        # （bootloader_utility.c: unpack_load_app 里 assert(rom_index == 2)）。
        (desc_addr + 0x108, b"\x00\x00\x00\x00"),
        # 段 2：我们的代码，装到 SRAM 里执行。
        (load_addr, payload),
    ]

    # 段长度必须是 4 的倍数，否则 esp_image 直接报 invalid segment length
    segs = [(addr, data + b"\x00" * (-len(data) % 4)) for addr, data in segs]
    body = bytearray()
    for addr, data in segs:
        body += struct.pack("<II", addr, len(data))
        body += data
        if len(data) % 4:
            body += b"\x00" * (4 - len(data) % 4)

    header = struct.pack(
        "<BBBBI", 0xE9, len(segs), 2, 0x1F, entry
    )
    header += struct.pack(
        "<B3sHBHH4sB",
        0xEE,            # wp_pin 关闭
        b"\x00\x00\x00", # spi_pin_drv
        chip_id,
        0x00,            # min_chip_rev
        0x0000,          # min_chip_rev_full
        0x0063,          # max_chip_rev_full
        b"\x00\x00\x00\x00",
        1 if hash_appended else 0,
    )
    assert len(header) == 24, len(header)

    image = bytearray(header) + body

    # 校验和只覆盖各段正文，不含 24 字节头和段头；初值 0xEF
    csum = 0xEF
    for _, data in segs:
        for b in data:
            csum ^= b

    # 校验字节落在“段尾向上取整到 16 字节”的最后一个字节上
    while len(image) % 16 != 15:
        image.append(0x00)
    image.append(csum)          # 此时长度是 16 的整数倍

    if hash_appended:
        image += hashlib.sha256(bytes(image)).digest()

    out.write_bytes(bytes(image))
    print("image      : %s" % out)
    print("size       : %d bytes" % len(image))
    print("entry      : 0x%08X" % entry)
    print("segment    : load 0x%08X len %d" % (load_addr, len(payload)))
    print("checksum   : 0x%02X" % csum)
    print("hash       : %s" % ("sha256 appended" if hash_appended else "none"))


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("payload")
    ap.add_argument("out")
    ap.add_argument("--load", type=lambda s: int(s, 0), default=0x2F000000)
    ap.add_argument("--entry", type=lambda s: int(s, 0), default=0x2F000000)
    ap.add_argument("--chip-id", type=lambda s: int(s, 0), default=0x0020)
    ap.add_argument("--hash", action="store_true")
    a = ap.parse_args()
    build(Path(a.payload).read_bytes(), a.load, a.entry, Path(a.out),
          a.chip_id, a.hash)
