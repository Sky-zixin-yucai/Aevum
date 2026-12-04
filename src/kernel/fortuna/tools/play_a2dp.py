"""一条命令跑完 A2DP 试听：启 QEMU -> 打开音频模式 -> 连耳机 -> 内核把 SBC 播出去。

用法（在 WSL 里，kernel 已 make all）:
    cd /mnt/d/Aevum/src/kernel/fortuna
    python3 tools/play_a2dp.py            # 默认连 EDIFIER W820NB三金标版
    python3 tools/play_a2dp.py <MAC>      # 或者指定别的耳机

前置（只需做一次，脚本不代劳）：
    sudo service bluetooth stop && sudo rmmod btusb   # 把适配器让给 QEMU
    usbipd attach --wsl --busid <总线号>              # Windows 侧把蓝牙 USB 塞进 WSL
"""

import os
import pty
import select
import sys
import time

MAC = "C8:24:78:9A:C0:27"
KERNEL = "build/rv32/kernel.elf"
QEMU = ["qemu-system-riscv32", "-machine", "virt", "-m", "128M",
        "-display", "none", "-monitor", "none",
        "-kernel", KERNEL, "-serial", "stdio",
        "-device", "qemu-xhci,id=xhci",
        "-device", "usb-host,hostbus=1,hostaddr=5,bus=xhci.0"]

t0 = time.time()
buf = b""


def log(msg):
    print("[%5.1fs] %s" % (time.time() - t0, msg), flush=True)


def pump(sec, watch=None):
    """收串口输出；watch 命中就立刻返回 True。"""
    global buf
    end = time.time() + sec
    while time.time() < end:
        r, _, _ = select.select([fd], [], [], 0.1)
        if not r:
            continue
        try:
            d = os.read(fd, 8192)
        except OSError:
            return False
        if not d:
            return False
        buf += d
        while b"\n" in buf:
            line, buf = buf.split(b"\n", 1)
            s = line.decode("utf-8", "replace").strip()
            if not s:
                continue
            if "a2dp:" in s or "bt:" in s or "audio" in s:
                log(s)
            if watch and watch in s:
                return True
    return False


def send(s, wait=1.0):
    os.write(fd, (s + "\r").encode())
    pump(wait)


def main():
    global fd
    mac = sys.argv[1] if len(sys.argv) > 1 else MAC
    if not os.path.exists(KERNEL):
        raise SystemExit("找不到 %s，先 make all" % KERNEL)

    pid, fd = pty.fork()
    if pid == 0:
        os.chdir(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
        os.execvp(QEMU[0], QEMU)

    log("等内核起来…")
    pump(12)
    send("audio on", 1)
    log("连接耳机 %s…" % mac)
    send("bt connect " + mac, 3)
    log("协商 AVDTP，耳机很快就会出声…")
    ok = pump(45, watch="a2dp: done")
    send("audio status", 1)
    if not ok:
        log("没听到 done，可能是耳机没连上（看一下上面 bt: 的行）")
    try:
        os.close(fd)
    except OSError:
        pass
    log("结束")


if __name__ == "__main__":
    main()
