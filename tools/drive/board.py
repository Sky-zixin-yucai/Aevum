#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
板子当核：把串口对面那台 S31 说成 driver 那套 JSON。

页面（forest.html）只认 driver 的两种话：开机一次的 world，和每拍的 pose。
这里就只说这两种，外加一条规矩——**这个核的"身体"是两个关节，不是一辆车**。

S31 上只有：
    q0  直线轴，Q16.16 米
    q1  转动轴，Q16.16 弧度
极坐标里这两样就是"半径 + 方位"，于是世界平面上的点是
    x = q0·cos(q1)   z = q0·sin(q1)   h = q1
反过来，页面指一个目标点 (x,z)，就是
    r = hypot(x,z)   θ = atan2(z,x)
先转到 θ（turn），再走到 r（move）。这两步中间那一下很关键：板上的外部意图
是**攥住**的（内核里 s31_isr_ext_hold），不喊 free 行为层不许插话，所以两步
之间的参照系不会被人换掉。

用法：
    python tools/drive/board.py COM7                 # 直接对着板子说
    AEVUM_PY=... node tools/drive/server.js 8090 --bridge --board COM7

串口那边的口径（一行一条，全整数，板上没有 FPU）：
    move <毫米>   turn <毫度>   reward   free   status
位姿流（20 Hz，板子自己发）：
    s31: p <q0 hex> <q1 hex> <mood> <hold>
"""

import json
import math
import os
import socket
import sys
import threading
import time

TWO_PI = 2.0 * math.pi

# 页面上"拖到哪 / 给一分 / 松手"这三件事从 server.js 走 UDP 进来，和 driver 同一口
CMD_PORT = 8094

# 先转到位再前进：容差大一点，动作层自己会收尾，来回追反而抖
TURN_TOL = math.radians(3.0)
MOVE_TOL = 0.03            # 米
# 补一次要隔这么久：板上一条命令够它走一小段，追太紧只会互相顶掉
REISSUE_GAP = 0.5


def wrap(a):
    """角度收进 [-pi, pi)：+170° 到 -170° 是转 20°，不是转 340°。"""
    while a >= math.pi:
        a -= TWO_PI
    while a < -math.pi:
        a += TWO_PI
    return a


class Board(object):
    def __init__(self, port, baud=115200, reset=False):
        import serial  # 只有真要碰硬件时才需要 pyserial

        self.ser = serial.Serial()
        self.ser.port = port
        self.ser.baudrate = baud
        self.ser.timeout = 0.2
        self.ser.write_timeout = 1.0
        self.ser.open()
        # 开串口这一下会把 DTR/RTS 拉到"正在复位"的组合上：板子在跑就别动它
        self.ser.dtr = False
        self.ser.rts = False
        if reset:
            self.ser.rts = True
            time.sleep(0.1)
            self.ser.rts = False

        self.lock = threading.Lock()
        self.q0 = 0.0          # 米
        self.q1 = 0.0          # 弧度
        self.mood = 'idle'
        self.hold = 0          # 1 = 外部攥着
        self.credit = 0
        self.goal_taken = 0
        self.seen_pose = False
        self.last_rx = 0.0
        self.target = None     # (r, theta) 或者 None
        self.rewards = 0
        self.speed = 0.0
        self.last_pose = None
        self.closing = False

    # ---------- 串口 ----------
    def send(self, line):
        if not line:
            return
        with self.lock:
            try:
                self.ser.write((line + '\n').encode('ascii'))
            except Exception as e:      # 拔线、驱动掉了：说清楚，别静默
                sys.stderr.write('serial write failed: %r\n' % (e,))

    def _read_loop(self):
        buf = b''
        while not self.closing:
            try:
                chunk = self.ser.read(256)
            except Exception as e:
                sys.stderr.write('serial read failed: %r\n' % (e,))
                time.sleep(0.2)
                continue
            if not chunk:
                continue
            buf += chunk
            while b'\n' in buf:
                raw, buf = buf.split(b'\n', 1)
                self._line(raw.decode('utf-8', 'replace').strip())

    def _line(self, s):
        if not s.startswith('s31: '):
            return
        body = s[5:]
        if body.startswith('p '):
            f = body.split()
            if len(f) < 5:
                return
            try:
                q0 = self._fixed(f[1])
                q1 = self._fixed(f[2])
            except ValueError:
                return
            self.q0, self.q1 = q0, q1
            self.mood = f[3]
            try:
                self.hold = int(f[4])
            except ValueError:
                self.hold = 0
            self.seen_pose = True
        elif body.startswith('mem st '):
            # c 是行为层结算次数，g 是执行了几个目标；页面上不画，但排障要看
            f = body.split()
            for i, tok in enumerate(f):
                if tok == 'c' and i + 1 < len(f):
                    try:
                        self.credit = int(f[i + 1])
                    except ValueError:
                        pass
                elif tok == 'g' and i + 1 < len(f):
                    try:
                        self.goal_taken = int(f[i + 1])
                    except ValueError:
                        pass
        elif body.startswith('rx '):
            self.last_rx = time.time()
            sys.stderr.write('%s\n' % (s,))

    @staticmethod
    def _fixed(tok):
        v = int(tok, 16)
        if v >= 0x80000000:
            v -= 0x100000000
        return v / 65536.0

    # ---------- 世界 <-> 关节 ----------
    def pose_xy(self):
        return (self.q0 * math.cos(self.q1), self.q0 * math.sin(self.q1))

    def goto(self, x, z):
        """页面给的是平面点；换成"先转向、再前进"，然后闭上环修。"""
        r = math.hypot(x, z)
        th = math.atan2(z, x)
        self.send('turn %d' % int(round(math.degrees(wrap(th - self.q1)) * 1000)))
        with self.lock:
            self.target = (r, th, x, z, 'go', time.time())

    def free(self):
        with self.lock:
            self.target = None
        self.send('free')

    def reward(self):
        self.rewards += 1
        self.send('reward')

    # ---------- 阶段推进 ----------
    def step(self):
        with self.lock:
            t = self.target
        if t is None or t[4] == 'done':
            return
        r, th, x, z, _phase, last = t
        now = time.time()
        err_t = wrap(th - self.q1)
        err_r = r - self.q0
        if abs(err_t) <= TURN_TOL and abs(err_r) <= MOVE_TOL:
            with self.lock:
                self.target = (r, th, x, z, 'done', now)
            return
        if now - last < REISSUE_GAP:
            return
        # 一次只修一个轴，转向优先：两个一起发，第二条会把第一条顶掉（板上
        # 一次只有一个外部目标），等于白说。
        #
        # 为什么非要在外面闭环：板上收的是相对量，而外部目标要等动作层空闲才
        # 被取走。这中间后台还在按自己的心情转，等到取走时基准已经变了。实测
        # 一次 -37.2° 的命令落到关节上差 8.6°——差值就是这段等待里后台转过去
        # 的那些。所以这里每 0.5 s 重测一次，把剩下的补上。
        if abs(err_t) > TURN_TOL:            self.send('turn %d' % int(round(math.degrees(err_t) * 1000)))
        else:
            self.send('move %d' % int(round(err_r * 1000.0)))
        with self.lock:
            self.target = (r, th, x, z, 'go', now)

    # ---------- 说给页面听 ----------
    def emit(self):
        x, z = self.pose_xy()
        now = time.time()
        # 速度按两次位姿差分算：关节走的是绝对位置，速度只有这里能看
        if self.last_pose is not None:
            px, pz, pt = self.last_pose
            d = math.hypot(x - px, z - pz)
            dt = max(now - pt, 1e-3)
            self.speed = 0.7 * self.speed + 0.3 * (d / dt)
        self.last_pose = (x, z, now)
        with self.lock:
            t = self.target
        msg = {
            'type': 'pose',
            't': round(now % 10000, 2),
            'x': round(x, 3),
            'z': round(z, 3),
            'h': round(self.q1, 4),
            'v': round(self.speed, 3),
            'mood': self.mood,
            'hits': 0,
            'rw': self.rewards,
        }
        if t is not None:
            msg['tx'] = round(t[2], 2)
            msg['tz'] = round(t[3], 2)
        sys.stdout.write(json.dumps(msg, ensure_ascii=False) + '\n')
        sys.stdout.flush()

    def close(self):
        self.closing = True
        try:
            self.ser.close()
        except Exception:
            pass


def udp_loop(board):
    """和 server.js 的 /cmd 同一条线：它发什么，这里就照着做。"""
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind(('127.0.0.1', CMD_PORT))
    sys.stderr.write('udp %d ready\n' % CMD_PORT)
    while not board.closing:
        try:
            data, _ = sock.recvfrom(2048)
        except Exception:
            continue
        line = data.decode('utf-8', 'replace').strip()
        if not line:
            continue
        f = line.split()
        op = f[0]
        if op == 'reward':
            board.reward()
        elif op == 'free':
            board.free()
        elif op in ('goal', 'grab') and len(f) >= 3:
            try:
                board.goto(float(f[1]), float(f[2]))
            except ValueError:
                pass
        elif op in ('move', 'turn', 'status'):
            board.send(line)   # 调试直通：关节量原样下去
        else:
            sys.stderr.write('ignored: %s\n' % (line[:60],))


def main(argv):
    port = 'COM7'
    baud = 115200
    reset = False
    emit_hz = 10.0
    for a in argv[1:]:
        if a.startswith('--baud='):
            baud = int(a.split('=', 1)[1])
        elif a == '--reset':
            reset = True
        elif a.startswith('--hz='):
            emit_hz = float(a.split('=', 1)[1])
        elif not a.startswith('-'):
            port = a

    board = Board(port, baud, reset)
    threading.Thread(target=board._read_loop, daemon=True).start()
    threading.Thread(target=udp_loop, args=(board,), daemon=True).start()

    # 场地只说一次，且只说"我知道的"：板上没有世界模型，就没有树。
    # 世界坐标那一侧由文件提供，落到这里就是一条 --world 的事。
    sys.stdout.write(json.dumps({'type': 'world', 'half': 30.0, 'obs': []}) + '\n')
    sys.stdout.flush()

    period = 1.0 / emit_hz
    nxt = time.time()
    try:
        while True:
            board.step()
            now = time.time()
            if now >= nxt:
                if board.seen_pose:
                    board.emit()
                nxt = now + period
            time.sleep(0.01)
    except KeyboardInterrupt:
        pass
    finally:
        board.close()


if __name__ == '__main__':
    main(sys.argv)
