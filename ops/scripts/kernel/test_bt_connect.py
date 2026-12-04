#!/usr/bin/env python3
"""QEMU acceptance test for the kernel-side HCI connection state machine.

It starts the virtual controller and one QEMU guest, waits for the Fortuna
shell, then runs `bt connect <mac>` and checks both the kernel log and the
controller log.  This is a virtual peer: it proves HCI Create Connection /
Connection Complete handling, not RF.
"""

import argparse
import os
import socket
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
KERNEL = os.path.join(ROOT, "src/kernel/fortuna/build/rv32/kernel.elf")
CONTROLLER = os.path.join(ROOT, "ops/scripts/kernel/bt_hci_demo.py")
PEER = "c8:24:78:9a:c0:27"


def wait_for(proc, timeout):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if proc.poll() is not None:
            return False
        time.sleep(0.1)
    return True


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--peer", default=PEER)
    parser.add_argument("--serial-port", type=int, default=5561)
    parser.add_argument("--bt-port", type=int, default=5558)
    args = parser.parse_args()

    ctrl_log = open("/tmp/fortuna-bt-connect-ctrl.log", "w+")
    qemu_log = open("/tmp/fortuna-bt-connect-qemu.log", "w+")
    ctrl = subprocess.Popen(
        [sys.executable, "-u", CONTROLLER, "--listen",
         "127.0.0.1:%d" % args.bt_port],
        stdout=ctrl_log, stderr=subprocess.STDOUT)
    time.sleep(0.4)

    qemu = subprocess.Popen([
        "qemu-system-riscv32",
        "-machine", "virt", "-m", "128M", "-bios", "default",
        "-display", "none", "-monitor", "none",
        "-kernel", KERNEL,
        "-serial", "tcp:127.0.0.1:%d,server,nowait" % args.serial_port,
        "-chardev", "socket,id=bt,host=127.0.0.1,port=%d" % args.bt_port,
        "-device", "virtio-serial-device",
        "-device", "virtconsole,chardev=bt,nr=0",
    ], stdout=qemu_log, stderr=subprocess.STDOUT)

    try:
        deadline = time.monotonic() + 20
        sock = None
        while time.monotonic() < deadline and sock is None:
            try:
                sock = socket.create_connection(("127.0.0.1", args.serial_port), 0.5)
            except OSError:
                time.sleep(0.1)
        if sock is None:
            print("FAIL: serial socket did not open", file=sys.stderr)
            return 1
        sock.settimeout(0.3)

        buf = b""
        deadline = time.monotonic() + 15
        while b"fortuna>" not in buf and time.monotonic() < deadline:
            try:
                buf += sock.recv(4096)
            except socket.timeout:
                sock.sendall(b"\n")
        if b"fortuna>" not in buf:
            print("FAIL: shell prompt not found", file=sys.stderr)
            print(buf.decode("utf-8", "replace"), file=sys.stderr)
            return 1

        sock.sendall(("bt connect %s\n" % args.peer).encode())
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            try:
                buf += sock.recv(4096)
            except socket.timeout:
                pass
        text = buf.decode("utf-8", "replace")
        checks = [
            ("bt: connecting", "kernel sent Create Connection"),
            ("bt: connected", "kernel received Connection Complete"),
        ]
        for needle, label in checks:
            if needle not in text:
                print("FAIL: %s" % label, file=sys.stderr)
                print(text, file=sys.stderr)
                return 1
            print("ok: %s" % label)

        sock.sendall(b"bt disconnect\n")
        deadline = time.monotonic() + 3
        while time.monotonic() < deadline:
            try:
                buf += sock.recv(4096)
            except socket.timeout:
                pass
        text = buf.decode("utf-8", "replace")
        for needle, label in [
            ("bt: disconnecting", "kernel sent Disconnect"),
            ("bt: disconnected", "kernel received Disconnection Complete"),
        ]:
            if needle not in text:
                print("FAIL: %s" % label, file=sys.stderr)
                print(text, file=sys.stderr)
                return 1
            print("ok: %s" % label)

        ctrl_log.flush()
        ctrl_log.seek(0)
        ctrl_text = ctrl_log.read()
        if ("ctrl: connect %s" % args.peer) not in ctrl_text:
            print("FAIL: controller did not see Create Connection", file=sys.stderr)
            print(ctrl_text, file=sys.stderr)
            return 1
        print("ok: controller saw Create Connection")
        if "ctrl: disconnect handle=0x0001" not in ctrl_text:
            print("FAIL: controller did not see Disconnect", file=sys.stderr)
            print(ctrl_text, file=sys.stderr)
            return 1
        print("ok: controller saw Disconnect")
        print("PASS: kernel HCI connection state machine")
        return 0
    finally:
        qemu.terminate()
        ctrl.terminate()
        try:
            qemu.wait(timeout=3)
        except subprocess.TimeoutExpired:
            qemu.kill()
        try:
            ctrl.wait(timeout=3)
        except subprocess.TimeoutExpired:
            ctrl.kill()
        ctrl_log.close()
        qemu_log.close()


if __name__ == "__main__":
    sys.exit(main())
