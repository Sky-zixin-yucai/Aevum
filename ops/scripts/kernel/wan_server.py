#!/usr/bin/env python3
"""Fortuna WAN control server.

The device initiates registration, so this server works through NAT: it replies
to the UDP source address it observed, never to a configured device address.

Run:
    python3 ops/scripts/kernel/wan_server.py --listen 0.0.0.0:5557

Commands:
    list
    bind <device> [joints]
    move <device> <metres>
    turn <device> <degrees>
    joint <device> <q0,q1,...>
    stop <device>
    quit

`--demo` waits for the first device, declares two joints, sends MOVE 1.0 and
prints the returned joint status.  This is the QEMU acceptance path.
"""

import argparse
import random
import socket
import struct
import sys
import threading
import time

WAN_MAGIC = 0x57
WAN_VERSION = 1
WAN_HDR = struct.Struct("<BBBBI I I H H")
INTENT_HDR = struct.Struct("<BBBBI H B B")
FXONE = 65536
DEFAULT_PORT = 5557

WAN_HELLO = 1
WAN_HELLO_ACK = 2
WAN_INTENT = 3
WAN_RESULT = 4
WAN_STATUS = 5
WAN_HEARTBEAT = 6
WAN_PING = 7
WAN_PONG = 8

INTENT_BIND = 1
INTENT_JOINT = 2
INTENT_MOVE = 3
INTENT_TURN = 4
INTENT_STOP = 5
INTENT_HOLD = 6
INTENT_PING = 7

ARG_JOINTS = 1
ARG_TARGETS = 2
ARG_DISTANCE = 3
ARG_ANGLE = 4

RESULT_NAMES = {
    1: "ACCEPTED",
    2: "REJECTED",
    3: "STALE",
    4: "UNSUPPORTED",
    5: "BAD_FRAME",
}


def fx(value):
    return int(round(value * FXONE))


def intent_frame(op, intent_id, args=(), ttl_ms=0):
    body = bytearray(INTENT_HDR.pack(
        0x49, 1, op, 0, intent_id, ttl_ms, len(args), 0))
    for arg_type, data in args:
        body += struct.pack("<BH", arg_type, len(data))
        body += data
    return bytes(body)


def joint_desc(joint_id, home, qmin, qmax, forward, turn):
    return struct.pack("<BBBBIiiii", joint_id, 1, 0, 0,
                       home, qmin, qmax, forward, turn)


def default_body(count):
    body = bytearray((count, 0))
    for i in range(count):
        body += joint_desc(
            i,
            0,
            -fx(1.5707963),
            fx(1.5707963),
            fx(1.0) if i == 0 else fx(0.5),
            fx(0.5),
        )
    return bytes(body)


class Device:
    def __init__(self, device_id, addr, session):
        self.id = device_id
        self.addr = addr
        self.session = session
        self.last_seen = time.monotonic()
        self.seq = 0
        self.joints = 0
        self.q = [0] * 8
        self.target = [0] * 8
        self.hello = None

    def label(self):
        return "0x%08x" % self.id


class WanServer:
    def __init__(self, host, port):
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind((host, port))
        self.sock.settimeout(0.2)
        self.devices = {}
        self.running = False
        self.thread = None
        self.debug = False

    def start(self):
        self.running = True
        self.thread = threading.Thread(target=self._loop, daemon=True)
        self.thread.start()

    def shutdown(self):
        self.running = False
        if self.thread:
            self.thread.join(timeout=1.0)
        self.sock.close()

    def _loop(self):
        while self.running:
            try:
                data, addr = self.sock.recvfrom(2048)
            except socket.timeout:
                continue
            except OSError:
                break
            except Exception:
                continue
            try:
                self._handle(data, addr)
            except Exception as exc:
                print("packet error from %s: %s" % (addr, exc), file=sys.stderr)

    def _handle(self, data, addr):
        if len(data) < WAN_HDR.size:
            return
        magic, version, msg_type, _flags, device_id, session, seq, _ttl, plen = \
            WAN_HDR.unpack_from(data, 0)
        if magic != WAN_MAGIC or version != WAN_VERSION:
            return
        if WAN_HDR.size + plen != len(data):
            return
        payload = data[WAN_HDR.size:]
        if self.debug:
            print("rx type=%d dev=0x%08x seq=%d len=%d" %
                  (msg_type, device_id, seq, plen))

        if msg_type == WAN_HELLO:
            dev = self.devices.get(device_id)
            if dev is None:
                dev = Device(device_id, addr, random.getrandbits(32))
                self.devices[device_id] = dev
            else:
                if dev.addr != addr:
                    print("device %s moved %s -> %s" % (dev.label(), dev.addr, addr))
                dev.addr = addr
            dev.last_seen = time.monotonic()
            if len(payload) >= 8:
                caps = struct.unpack_from("<I", payload, 0)[0]
                dev.joints = payload[4]
                dev.hello = {"caps": caps, "joints": dev.joints}
            ack = struct.pack("<I H H", dev.session, 500, 0)
            self._send(dev, WAN_HELLO_ACK, ack, 0)
            print("registered %s from %s joints=%d" %
                  (dev.label(), addr, dev.joints))
            return

        dev = self.devices.get(device_id)
        if dev is None:
            return
        if session != dev.session:
            return
        dev.last_seen = time.monotonic()

        if msg_type == WAN_HEARTBEAT:
            if len(payload) >= 8:
                dev.joints = payload[1]
            return

        if msg_type == WAN_STATUS:
            if len(payload) >= 68:
                dev.joints = payload[0]
                dev.q = list(struct.unpack_from("<8i", payload, 4))
                dev.target = list(struct.unpack_from("<8i", payload, 36))
                print("status %s joints=%d q=%s target=%s" %
                      (dev.label(), dev.joints,
                       fmt_q(dev.q[:dev.joints]),
                       fmt_q(dev.target[:dev.joints])))
            return

        if msg_type == WAN_RESULT and len(payload) >= 12:
            intent_id, state, fault, _reserved, tick = \
                struct.unpack_from("<I B B H I", payload, 0)
            print("result %s intent=%d state=%s fault=%d tick=%d" %
                  (dev.label(), intent_id, RESULT_NAMES.get(state, state),
                   fault, tick))
            return

    def _send(self, dev, msg_type, payload, seq):
        frame = WAN_HDR.pack(
            WAN_MAGIC, WAN_VERSION, msg_type, 0,
            dev.id, dev.session, seq, 0, len(payload)) + payload
        self.sock.sendto(frame, dev.addr)

    def send_intent(self, dev, op, args=(), ttl_ms=0):
        dev.seq = (dev.seq + 1) & 0xffffffff
        body = intent_frame(op, dev.seq, args, ttl_ms)
        self._send(dev, WAN_INTENT, body, dev.seq)
        print("intent -> %s op=%d id=%d bytes=%d" %
              (dev.label(), op, dev.seq, len(body)))
        return dev.seq

    def bind(self, dev, count=2):
        return self.send_intent(dev, INTENT_BIND,
                                ((ARG_JOINTS, default_body(count)),))

    def move(self, dev, metres):
        return self.send_intent(
            dev, INTENT_MOVE,
            ((ARG_DISTANCE, struct.pack("<i", fx(metres))),))

    def turn(self, dev, degrees):
        radians = degrees * 3.141592653589793 / 180.0
        return self.send_intent(
            dev, INTENT_TURN,
            ((ARG_ANGLE, struct.pack("<i", fx(radians))),))

    def joint(self, dev, targets):
        if len(targets) > 8:
            raise ValueError("at most 8 joints")
        blob = b"".join(struct.pack("<i", int(v)) for v in targets)
        return self.send_intent(dev, INTENT_JOINT, ((ARG_TARGETS, blob),))

    def stop(self, dev):
        return self.send_intent(dev, INTENT_STOP)

    def find(self, token):
        if token in ("last", "-1"):
            if not self.devices:
                return None
            return max(self.devices.values(), key=lambda d: d.last_seen)
        try:
            value = int(token, 0)
        except ValueError:
            value = int(token, 16)
        return self.devices.get(value)

    def list_devices(self):
        if not self.devices:
            print("no devices")
            return
        now = time.monotonic()
        for dev in sorted(self.devices.values(), key=lambda d: d.id):
            print("%s addr=%s:%d session=0x%08x joints=%d age=%.1fs" %
                  (dev.label(), dev.addr[0], dev.addr[1], dev.session,
                   dev.joints, now - dev.last_seen))


def fmt_q(values):
    return "[" + ", ".join("%.3f" % (v / FXONE) for v in values) + "]"


def demo(server, timeout):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline and not server.devices:
        time.sleep(0.2)
    if not server.devices:
        print("demo: no device registered", file=sys.stderr)
        return 1
    dev = max(server.devices.values(), key=lambda d: d.last_seen)
    print("demo: device %s" % dev.label())
    server.bind(dev, 2)
    deadline = time.monotonic() + 5.0
    while time.monotonic() < deadline and dev.joints < 2:
        time.sleep(0.2)
    server.move(dev, 1.0)
    deadline = time.monotonic() + 3.0
    while time.monotonic() < deadline:
        time.sleep(0.2)
    print("demo: final q=%s target=%s" %
          (fmt_q(dev.q[:dev.joints]), fmt_q(dev.target[:dev.joints])))
    return 0


def repl(server):
    print("Fortuna WAN server. Type 'help'.")
    while True:
        try:
            line = input("wan> ").strip()
        except (EOFError, KeyboardInterrupt):
            print()
            return 0
        if not line:
            continue
        parts = line.split()
        cmd = parts[0].lower()
        if cmd in ("quit", "exit"):
            return 0
        if cmd == "help":
            print(__doc__)
            continue
        if cmd == "list":
            server.list_devices()
            continue
        if len(parts) < 2:
            print("usage: %s <device>" % cmd)
            continue
        dev = server.find(parts[1])
        if dev is None:
            print("unknown device %s" % parts[1])
            continue
        try:
            if cmd == "bind":
                n = int(parts[2]) if len(parts) > 2 else 2
                server.bind(dev, n)
            elif cmd == "move":
                server.move(dev, float(parts[2]))
            elif cmd == "turn":
                server.turn(dev, float(parts[2]))
            elif cmd == "joint":
                server.joint(dev, [fx(float(v)) for v in parts[2].split(",")])
            elif cmd == "stop":
                server.stop(dev)
            else:
                print("unknown command %s" % cmd)
        except (IndexError, ValueError) as exc:
            print("bad arguments: %s" % exc)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--listen", default="0.0.0.0:%d" % DEFAULT_PORT)
    parser.add_argument("--demo", action="store_true")
    parser.add_argument("--timeout", type=float, default=20.0)
    parser.add_argument("--debug", action="store_true")
    args = parser.parse_args()

    host, port = args.listen.rsplit(":", 1)
    server = WanServer(host, int(port))
    server.debug = args.debug
    server.start()
    print("Fortuna WAN server listening on %s:%s" % (host, port))
    try:
        if args.demo:
            return demo(server, args.timeout)
        return repl(server)
    finally:
        server.shutdown()


if __name__ == "__main__":
    sys.exit(main())
