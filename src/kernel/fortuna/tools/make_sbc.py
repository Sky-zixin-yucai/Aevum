"""把 WAV 编成 SBC 载荷包，生成内核内嵌用的 notify_sbc.bin。

内核只做 A2DP 传输（AVDTP + RTP 打包 + 发送节奏），SBC 编码留在宿主：
这个脚本用 libsbc 把 WAV 编码成与 BlueZ 一致的 5 帧/包，输出定长记录
（1 字节帧数 + 5×119 字节 SBC 帧，最后一包尾部补零），由 Makefile 内嵌进内核。

用法:
    python3 tools/make_sbc.py tools/notify_voice.wav tools/notify_sbc.bin
"""

import ctypes
import ctypes.util
import struct
import sys
import wave

FRAMES_PER_PACKET = 5
FRAME_BYTES = 119
RECORD = 1 + FRAMES_PER_PACKET * FRAME_BYTES

# 00 00 21 15 35 35：44.1kHz / Joint Stereo / 16 blocks / 8 subbands /
# Loudness / bitpool 53，和内核 net/a2dp.c 里 pick_config 的结果一致
SBC_CONF = bytes([0x00, 0x00, 0x21, 0x15, 0x35, 0x35])


def load_wav(path):
    w = wave.open(path, "rb")
    ch, sw, rate, n = (w.getnchannels(), w.getsampwidth(),
                       w.getframerate(), w.getnframes())
    raw = w.readframes(n)
    w.close()
    if sw != 2:
        raise SystemExit("only 16-bit wav supported")
    print("wav %dch %dbit %dHz %.2fs" % (ch, sw * 8, rate, n / rate))
    samples = list(struct.unpack("<%dh" % (len(raw) // 2), raw))
    if ch > 1:
        samples = samples[::ch]
    if rate != 44100:
        step = rate / 44100.0
        out = []
        for i in range(int(len(samples) / step)):
            pos = i * step
            k = int(pos)
            a = samples[k]
            b = samples[k + 1] if k + 1 < len(samples) else a
            out.append(int(a + (b - a) * (pos - k)))
        samples = out
    pcm = bytearray()
    for v in samples:
        pcm += struct.pack("<hh", v, v)  # mono -> 双声道
    return bytes(pcm)


class Sbc:
    def __init__(self):
        self.lib = ctypes.CDLL(ctypes.util.find_library("sbc") or "libsbc.so.1")
        self.buf = ctypes.create_string_buffer(4096)
        priv = SBC_CONF[2:]
        if self.lib.sbc_init_a2dp(self.buf, ctypes.c_ulong(0), priv, len(priv)):
            raise SystemExit("sbc_init_a2dp failed")
        self.buf[13] = bytes([53])  # 解析出的 bitpool 不可信，强改 53
        self.lib.sbc_get_frame_length.restype = ctypes.c_size_t
        self.lib.sbc_get_codesize.restype = ctypes.c_size_t
        self.frame_len = self.lib.sbc_get_frame_length(self.buf)
        self.codesize = self.lib.sbc_get_codesize(self.buf)
        print("sbc frame=%d codesize=%d" % (self.frame_len, self.codesize))
        if self.frame_len != FRAME_BYTES:
            raise SystemExit("unexpected sbc frame length")

    def encode(self, pcm):
        out = ctypes.create_string_buffer(self.frame_len + 16)
        written = ctypes.c_ssize_t(0)
        self.lib.sbc_encode(self.buf, pcm, len(pcm), out,
                            self.frame_len + 16, ctypes.byref(written))
        return out.raw[:written.value]


def build_records(wav):
    enc = Sbc()
    pcm = load_wav(wav)
    step = enc.codesize
    frames = []
    for off in range(0, len(pcm) - step + 1, step):
        frames.append(enc.encode(pcm[off:off + step]))
    out = bytearray()
    total = 0
    for i in range(0, len(frames), FRAMES_PER_PACKET):
        chunk = frames[i:i + FRAMES_PER_PACKET]
        body = b"".join(chunk)
        rec = bytes([len(chunk)]) + body
        out += rec + b"\x00" * (RECORD - len(rec))
        total += len(chunk)
    print("%d packets, %d frames total" % (len(out) // RECORD, total))
    return bytes(out)


def main():
    if len(sys.argv) < 3:
        raise SystemExit("usage: make_sbc.py <in.wav> <out.bin>")
    blob = build_records(sys.argv[1])
    with open(sys.argv[2], "wb") as f:
        f.write(blob)
    print("wrote %s (%d bytes)" % (sys.argv[2], len(blob)))


if __name__ == "__main__":
    main()
