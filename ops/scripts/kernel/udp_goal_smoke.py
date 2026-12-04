#!/usr/bin/env python3
"""Send Fortuna goal frames over UDP and print the kernel's status frames.

This is the host-side smoke test for the App network control path:

    python3 ops/scripts/kernel/udp_goal_smoke.py --wait-boot 12
    python3 ops/scripts/kernel/udp_goal_smoke.py --script replace --wait-boot 12

The kernel listens on 10.0.2.15:5556 inside QEMU user networking.  QEMU maps
host 127.0.0.1:5556 to that guest port.
"""

import argparse
import socket
import struct
import sys
import time

GOAL_MAGIC = 0x47
GOAL_VERSION = 1
GOAL_KIND = {
    "move": 1,
    "turn": 2,
    "orbit": 3,
    "drive": 4,
    "stop": 5,
    "hold": 6,
}
GOAL_PARAM = {
    "distance": 1,
    "angle": 2,
    "x": 3,
    "z": 4,
    "yaw": 5,
    "radius": 6,
}
GOAL_STATE = {
    0: "IDLE",
    1: "ACCEPTED",
    2: "RUN",
    3: "DONE",
    4: "SUPERSEDED",
    5: "REJECTED",
    6: "HOLD",
}
PATH_STATE = {
    0: "IDLE",
    1: "RUN",
    2: "DONE",
    3: "FAULT",
    4: "HOLD",
}
FXONE = 65536


def fx(value):
    return int(round(value * FXONE))


def encode_goal(goal_id, kind, params=(), flags=0, ttl_ms=0):
    body = bytearray()
    body += bytes((GOAL_MAGIC, GOAL_VERSION, flags, GOAL_KIND[kind]))
    body += struct.pack("<I", goal_id)
    body += struct.pack("<H", ttl_ms)
    body += bytes((len(params), 0))
    for name, value in params:
        body += bytes((GOAL_PARAM[name], 4))
        body += struct.pack("<i", value)
    return bytes(body)


def parse_frame(data):
    if len(data) >= 3 and data[0] == 0xA5 and data[1] == 0x5A:
        frame_type = data[2]
        count = data[3]
        if frame_type == 5 and len(data) >= 4 + count * 4 + 1:
            values = struct.unpack_from("<%di" % count, data, 4)
            return ("path", values)
        return ("unknown-a5", data.hex())
    if len(data) >= 16 and data[0] == 0x53:
        goal_id = struct.unpack_from("<I", data, 4)[0]
        tick = struct.unpack_from("<I", data, 10)[0]
        return ("goal", {
            "id": goal_id,
            "state": GOAL_STATE.get(data[2], str(data[2])),
            "kind": data[3],
            "fault": data[8],
            "tick": tick,
        })
    return ("unknown", data.hex())


def path_summary(values):
    tick, kind, state, fault, s, t, x, z, dx, dz, kappa, speed, length = values
    return (
        "tick=%d kind=%d state=%s fault=%d s=%.4f t=%.3f "
        "x=%.4f z=%.4f kappa=%.3f speed=%.3f length=%.4f"
        % (
            tick, kind, PATH_STATE.get(state, str(state)), fault,
            s / FXONE, t / FXONE, x / FXONE, z / FXONE,
            kappa / FXONE, speed / FXONE, length / FXONE,
        )
    )


def recv_until(sock, deadline, last_goal, last_path):
    while time.monotonic() < deadline:
        try:
            data, _ = sock.recvfrom(2048)
        except socket.timeout:
            continue
        kind, payload = parse_frame(data)
        if kind == "goal":
            key = (payload["id"], payload["state"], payload["fault"])
            if key != last_goal:
                print("goal", payload)
                last_goal = key
        elif kind == "path":
            key = (payload[2], payload[3], payload[12], payload[0] // 30)
            if key != last_path:
                print("path", path_summary(payload))
                last_path = key
    return last_goal, last_path


def send_goal(sock, goal_id, kind, params=(), flags=0):
    frame = encode_goal(goal_id, kind, params, flags=flags)
    sock.sendto(frame, (args.host, args.port))
    print("sent", kind, "id", goal_id, "flags", flags, "bytes", len(frame))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=5556)
    parser.add_argument("--wait-boot", type=float, default=12.0)
    parser.add_argument("--script",
                        choices=("move", "replace", "turn", "drive-stop"),
                        default="move")
    parser.add_argument("--id", type=int, default=1)
    parser.add_argument("--distance", type=float, default=1.0)
    parser.add_argument("--angle", type=float, default=90.0)
    parser.add_argument("--timeout", type=float, default=8.0)
    global args
    args = parser.parse_args()

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.settimeout(0.2)
    sock.bind(("0.0.0.0", 0))

    if args.wait_boot > 0:
        print("waiting %.1f s for boot and RT benchmark" % args.wait_boot)
        time.sleep(args.wait_boot)

    last_goal = None
    last_path = None
    if args.script == "move":
        send_goal(sock, args.id, "move", (("distance", fx(args.distance)),))
        last_goal, last_path = recv_until(
            sock, time.monotonic() + args.timeout, last_goal, last_path)
    elif args.script == "replace":
        send_goal(sock, args.id, "move", (("distance", fx(1.0)),))
        time.sleep(0.6)
        send_goal(sock, args.id + 1, "move", (("distance", fx(0.5)),))
        last_goal, last_path = recv_until(
            sock, time.monotonic() + args.timeout, last_goal, last_path)
    elif args.script == "drive-stop":
        send_goal(sock, args.id, "drive")
        time.sleep(0.5)
        send_goal(sock, args.id + 1, "stop")
        last_goal, last_path = recv_until(
            sock, time.monotonic() + 2.0, last_goal, last_path)
    else:
        send_goal(sock, args.id, "turn",
                  (("angle", fx(args.angle * 3.141592653589793 / 180.0)),))
        last_goal, last_path = recv_until(
            sock, time.monotonic() + args.timeout, last_goal, last_path)

    return 0


if __name__ == "__main__":
    sys.exit(main())
