#!/usr/bin/env python3
"""Virtual Bluetooth controller for the Fortuna HCI demo.

The kernel speaks HCI over a QEMU virtio-console.  This process listens on a
TCP socket, answers HCI commands, and emits LE advertising reports.  It is not
a radio: it is a deterministic controller emulator for local demos and CI.

Start this before QEMU:

    python3 ops/scripts/kernel/bt_hci_demo.py --listen 127.0.0.1:5558
"""

import argparse
import socket
import struct
import sys
import threading
import time

HCI_COMMAND = 0x01
HCI_EVENT = 0x04
HCI_CMD_COMPLETE = 0x0E
HCI_CMD_STATUS = 0x0F
HCI_CONN_COMPLETE = 0x03
HCI_DISCONN_COMPLETE = 0x05
HCI_LE_META = 0x3E

OP_CREATE_CONN = 0x0405
OP_DISCONNECT = 0x0406
OP_RESET = 0x0C03
OP_SET_EVENT_MASK = 0x0C01
OP_READ_BD_ADDR = 0x1009
OP_LE_SET_SCAN_PARAMS = 0x200B
OP_LE_SET_SCAN_ENABLE = 0x200C

BD_ADDR = bytes((0x11, 0x22, 0x33, 0x44, 0x55, 0x66))
DEVICES = (
    ("Fortuna-BLE", bytes((0x66, 0x55, 0x44, 0x33, 0x22, 0x11)), -42),
    ("Aevum-Sensor", bytes((0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6)), -57),
    ("Edifier-BT", bytes((0x10, 0x20, 0x30, 0x40, 0x50, 0x60)), -71),
)


def event(code, params):
    return bytes((HCI_EVENT, code, len(params))) + params


def command_complete(opcode, status=0, ret=b""):
    params = bytes((1, opcode & 0xFF, opcode >> 8, status)) + ret
    return event(HCI_CMD_COMPLETE, params)


def command_status(opcode, status=0):
    params = bytes((status, 1, opcode & 0xFF, opcode >> 8))
    return event(HCI_CMD_STATUS, params)


def connection_complete(addr, handle=1, status=0):
    params = bytes((status, handle & 0xFF, handle >> 8)) + addr
    params += bytes((0x01, 0x00))  # ACL link, no encryption
    return event(HCI_CONN_COMPLETE, params)


def disconnection_complete(handle=1, reason=0x13, status=0):
    params = bytes((status, handle & 0xFF, handle >> 8, reason))
    return event(HCI_DISCONN_COMPLETE, params)


def format_addr(addr):
    return ":".join("%02x" % b for b in reversed(addr))


def adv_report(name, addr, rssi):
    data = bytes((0x02, 0x01, 0x06))  # LE General Discoverable, BR/EDR not supported
    encoded = name.encode("utf-8")[:24]
    data += bytes((len(encoded) + 1, 0x09)) + encoded
    report = bytes((0x00, 0x00)) + addr + bytes((len(data),)) + data
    report += struct.pack("<b", rssi)
    params = bytes((0x02, 1)) + report
    return event(HCI_LE_META, params)


class Controller:
    def __init__(self, conn):
        self.conn = conn
        self.lock = threading.Lock()
        self.running = True
        self.scan_enabled = False

    def send(self, data):
        with self.lock:
            self.conn.sendall(data)

    def parse(self):
        buf = b""
        while self.running:
            try:
                chunk = self.conn.recv(4096)
            except OSError:
                break
            if not chunk:
                break
            buf += chunk
            while len(buf) >= 4:
                if buf[0] != HCI_COMMAND:
                    print("ctrl: unexpected packet 0x%02x" % buf[0])
                    buf = b""
                    break
                plen = buf[3]
                if len(buf) < 4 + plen:
                    break
                packet, buf = buf[:4 + plen], buf[4 + plen:]
                self.handle(packet)

    def handle(self, packet):
        opcode = packet[1] | (packet[2] << 8)
        params = packet[4:]
        print("ctrl: cmd 0x%04x len=%d" % (opcode, len(params)))

        if opcode == OP_RESET:
            self.send(command_complete(opcode))
        elif opcode == OP_CREATE_CONN:
            if len(params) < 6:
                self.send(command_status(opcode, 0x12))
                return
            addr = params[:6]
            print("ctrl: connect %s" % format_addr(addr))
            self.send(command_status(opcode, 0))
            threading.Timer(
                0.35, lambda: self.send(connection_complete(addr))
            ).start()
        elif opcode == OP_DISCONNECT:
            if len(params) < 2:
                self.send(command_status(opcode, 0x12))
                return
            handle = params[0] | (params[1] << 8)
            print("ctrl: disconnect handle=0x%04x" % handle)
            self.send(command_status(opcode, 0))
            threading.Timer(
                0.2, lambda: self.send(disconnection_complete(handle))
            ).start()
        elif opcode == OP_READ_BD_ADDR:
            self.send(command_complete(opcode, 0, BD_ADDR))
        elif opcode == OP_SET_EVENT_MASK:
            self.send(command_complete(opcode))
        elif opcode == OP_LE_SET_SCAN_PARAMS:
            self.send(command_complete(opcode))
        elif opcode == OP_LE_SET_SCAN_ENABLE:
            enabled = len(params) >= 1 and params[0] != 0
            self.scan_enabled = enabled
            self.send(command_complete(opcode))
            if enabled:
                threading.Thread(target=self.advertise_loop, daemon=True).start()
        else:
            print("ctrl: unsupported opcode 0x%04x" % opcode)
            self.send(command_complete(opcode, 0x01))

    def advertise_loop(self):
        index = 0
        while self.running:
            if not self.scan_enabled:
                return
            name, addr, rssi = DEVICES[index % len(DEVICES)]
            self.send(adv_report(name, addr, rssi))
            print("ctrl: adv %s" % name)
            index += 1
            time.sleep(1.5)


def serve(host, port):
    sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind((host, port))
    sock.listen(1)
    print("bt-hci: listening on %s:%d" % (host, port))
    conn, addr = sock.accept()
    print("bt-hci: QEMU connected from %s:%d" % addr)
    ctrl = Controller(conn)
    try:
        ctrl.parse()
    finally:
        ctrl.running = False
        conn.close()
        sock.close()
    return 0


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--listen", default="127.0.0.1:5558")
    args = parser.parse_args()
    host, port = args.listen.rsplit(":", 1)
    return serve(host, int(port))


if __name__ == "__main__":
    sys.exit(main())
