"""内核事件通知宿主监听器。

监听 UDP 5558，收到内核发来的 "FORTUNA ..." 报文就在 Windows 桌面弹出
气泡通知，并把文本回显到标准输出。QEMU 用户网络下，内核发往 10.0.2.2 的
包会落到宿主回环，所以这里绑 0.0.0.0:5558 即可。

用法:
    python3 tools/notify_listen.py           # 只弹窗
    python3 tools/notify_listen.py --sound    # 弹窗 + 系统提示音
"""

import os
import socket
import subprocess
import sys

PORT = 5558
PS = "powershell.exe"
HERE = os.path.dirname(os.path.abspath(__file__))
POPUP = os.path.join(HERE, "notify_popup.ps1")
SOUND = "[System.Media.SystemSounds]::Exclamation.Play()"


def win_path(path):
    """把 /mnt/d/... 转成 D:\\... 交给 powershell.exe。"""
    if len(path) > 6 and path.startswith("/mnt/") and path[6] == "/":
        return path[5].upper() + ":\\" + path[7:].replace("/", "\\")
    return path


def popup(text):
    try:
        subprocess.run([PS, "-NoProfile", "-ExecutionPolicy", "Bypass",
                        "-File", win_path(POPUP),
                        "-Title", "Fortuna", "-Text", text],
                       check=False, timeout=20)
    except Exception as exc:  # 弹窗失败不影响继续监听
        print("popup failed:", exc, flush=True)


def sound():
    try:
        subprocess.run([PS, "-NoProfile", "-Command", SOUND],
                       check=False, timeout=10)
    except Exception as exc:
        print("sound failed:", exc, flush=True)


def main():
    want_sound = "--sound" in sys.argv[1:]
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(("0.0.0.0", PORT))
    print("listening on udp/%d" % PORT, flush=True)
    while True:
        data, addr = s.recvfrom(512)
        text = data.decode("utf-8", "replace")
        print("notify from %s:%d  %s" % (addr[0], addr[1], text), flush=True)
        if want_sound:
            sound()
        popup(text)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        sys.exit(0)
