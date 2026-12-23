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
位姿流（20 Hz，板子自己发；q 是现在，t 是关节层正要去哪）：
    s31: p <q0 hex> <q1 hex> <t0 hex> <t1 hex> <mood> <hold>
"""

import collections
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

# 板子 20 Hz 一行，页面要的是帧率：桥按 50 Hz 吐，用一阶低通把台阶抹平。
# 不做按到达时刻插值——串口按块到，时间轴不均匀，插出来的速度会蹦。
EMIT_HZ = 50.0
SMOOTH_TAU = 0.07          # 秒：抹平的时间常数，滞后约 70 ms

# 场地：main() 里用 forest() 算一次，页面画它、板子躲它，同一批树
TREES = []


def forest(world=14.0, seed=20261205):
    """同一片林子：照 driver.c 里 place_forest 的口径，一个数不差地重算一遍。

    页面上的树不该是另画的一批。driver 训练时看的就是这片（LCG 种子写死），
    这里只是把同一套规则再说一次：两道林带夹着跑道、树与树之间留 2.6 m 净空。
    """
    state = seed
    obs = []
    gap = 2.6

    def rnd():
        nonlocal state
        state = (state * 1103515245 + 12345) & 0xFFFFFFFF
        return (state >> 16) & 0x7FFF

    tries = 0
    while tries < 8000 and len(obs) < 64:
        tries += 1
        ang = (rnd() % 1000) / 1000.0 * TWO_PI
        if rnd() & 1:
            rad = 2.4 + (rnd() % 1000) / 1000.0 * 0.7
        else:
            rad = 7.8 + (rnd() % 1000) / 1000.0 * 1.5
        x = math.cos(ang) * rad
        z = math.sin(ang) * rad
        r = 0.52 + (rnd() % 40) / 100.0
        if all(math.hypot(x - ox, z - oz) >= r + orr + gap for ox, oz, orr in obs):
            obs.append((x, z, r))
    return world, obs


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
        self.tgt_q0 = 0.0      # 关节层正要去的地方（绝对）
        self.tgt_q1 = 0.0
        self.mood = 'idle'
        self.hold = 0          # 1 = 外部攥着
        self.credit = 0
        self.goal_taken = 0
        self.seen_pose = False
        self.last_rx = 0.0
        self.target = None     # (x, z, t) 页面给的那一点，None = 没有靶
        self.arrived = 0       # 板子自己记的到点次数
        self.task_on = 0
        self.rewards = 0
        self.punished = 0
        self.speed = 0.0
        self.last_emit = None
        self.disp = None       # 抹平后的显示位置 [x, z, h, tx, tz]
        self.closing = False
        self.n_emit = 0
        self.obs_on = False    # 上一拍有没有把树报下去（0 = 视野里没有）
        self.pinned = False    # 关节被外部钉住（人手摆身体）

        # 板子那 20 Hz 的样本，只留最近几条；吐帧时朝最新的一条靠近
        self.hist = collections.deque(maxlen=4)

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
            # p q0 q1 t0 t1 mood hold
            if len(f) < 7:
                return
            try:
                q0 = self._fixed(f[1])
                q1 = self._fixed(f[2])
                t0 = self._fixed(f[3])
                t1 = self._fixed(f[4])
            except ValueError:
                return
            self.q0, self.q1 = q0, q1
            self.tgt_q0, self.tgt_q1 = t0, t1
            self.mood = f[5]
            try:
                self.hold = int(f[6])
            except ValueError:
                self.hold = 0
            self.seen_pose = True
            self.hist.append((time.time(),
                              q0 * math.cos(q1), q0 * math.sin(q1), q1,
                              t0 * math.cos(t1), t0 * math.sin(t1)))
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
                elif tok == 'tk' and i + 1 < len(f):
                    try:
                        self.task_on = int(f[i + 1])
                    except ValueError:
                        pass
                elif tok == 'arr' and i + 1 < len(f):
                    try:
                        n = int(f[i + 1])
                    except ValueError:
                        continue
                    if n > self.arrived:
                        self.arrived = n
                        # 板子到自己记了账：靶子作废，让它站住，别让页面还画着环
                        with self.lock:
                            self.target = None
                elif tok == 'pin' and i + 1 < len(f):
                    try:
                        self.pinned = int(f[i + 1]) != 0
                    except ValueError:
                        pass
        elif body.startswith('arrived '):
            sys.stderr.write('%s\n' % (s,))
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
        """页面给的是平面点；板上没有 atan2，所以这里换成 (r, θ) 发下去。

        以前是"turn 一次 + move 一次 + 在这边闭环修"，两次下单之间板子的基准
        会变（实测差 8.6°），而且桥得一直盯着。现在把靶子整个交给板子：
        距离和方位都进它的 drives，它自己转向、自己前进、自己判到点。
        """
        r = math.hypot(x, z)
        th = math.atan2(z, x)
        if r > 3.9:
            r = 3.9   # 关节量程 ±4 m，超了它去不了，别下一条注定失败的靶
        self.send('task %d %d' % (int(round(r * 1000.0)),
                                  int(round(math.degrees(th) * 1000.0))))
        with self.lock:
            self.target = (x, z, time.time())

    def punish(self):
        self.punished += 1
        self.send('punish')

    def joint(self, x, z):
        """把身体摆到那个点：外壳算好关节目标，内核只负责钳位并攥住。

        这就是那个最小可编程接口：q0 是半径（米）、q1 是方位（弧度），
        两个都是 Q16.16，按位姿行同一口径写成十六进制下去。极坐标换算、
        量程、正反手全在这边——内核不认识这台机器的形状，只被告知
        "外部现在攥着关节"，动作层就不抢方向盘了。
        """
        r = math.hypot(x, z)
        if r > 3.9:
            r = 3.9
        th = math.atan2(z, x)
        self.send('joint %08x %08x' % (int(round(r * 65536.0)) & 0xFFFFFFFF,
                                       int(round(th * 65536.0)) & 0xFFFFFFFF))
        with self.lock:
            self.pinned = True

    def free(self):
        with self.lock:
            self.target = None
            self.pinned = False
        self.send('free')

    def sight(self):
        """把最近的一棵树报给板子：距离（毫米）+ 相对方位（毫度）。

        板子上没有雷达，树是这边按场地算出来的——同一套 forest() 种子，
        所以它躲的树和页面上画的是同一批，不是两批。树的半径要从距离里
        扣掉，不然它会贴着树冠继续走。3 m 之外不报（省串口，也没意义），
        从有到无时报一次 0，避免它抱着上一棵树一直绕。
        """
        if not TREES:
            return
        x = self.q0 * math.cos(self.q1)
        z = self.q0 * math.sin(self.q1)
        best = None
        for tx, tz, tr in TREES:
            d = math.hypot(tx - x, tz - z) - tr
            if best is None or d < best[0]:
                best = (d, math.atan2(tz - z, tx - x))
        d, bearing = best
        if d > 3.0:
            if self.obs_on:
                self.send('obs 0 0')
                self.obs_on = False
            return
        th = (bearing - self.q1 + math.pi) % (2.0 * math.pi) - math.pi
        self.send('obs %d %d' % (int(round(max(d, 0.0) * 1000.0)),
                                 int(round(math.degrees(th) * 1000.0))))
        self.obs_on = True

    def reward(self):
        self.rewards += 1
        self.send('reward')

    # ---------- 阶段推进 ----------
    def step(self):
        """以前这里是闭环：算误差、补 turn、再补 move。

        现在靶子在板子上，方向、步子、到点都由它自己判，桥不再插手——
        它只留一件事：靶子还挂着就让它挂着，板子报"到了"就把靶撤掉
        （`_line` 里认 arr 那一支）。
        """
        return

    # ---------- 说给页面听 ----------
    def emit(self, now):
        """按 50 Hz 吐帧，位置用一阶低通把 20 Hz 的台阶抹平。

        不做按时间戳插值：串口是按块到的，一行 34 字符也可能攒两行一起到，
        拿到达时刻当时间轴，插出来的"速度"会蹦到 5 m/s（实测）。低通不需要
        时间轴是均匀的，只要每帧朝最新样本靠近一点：视觉上连续，滞后约 70 ms。
        """
        if not self.hist:
            return
        s = self.hist[-1]
        if self.disp is None:
            self.disp = [s[1], s[2], s[3], s[4], s[5]]
            self.last_emit = (now, self.disp[0], self.disp[1])
        else:
            dt = max(now - self.last_emit[0], 1e-3)
            k = 1.0 - math.exp(-dt / SMOOTH_TAU)
            d = self.disp
            d[0] += (s[1] - d[0]) * k
            d[1] += (s[2] - d[1]) * k
            d[2] += wrap(s[3] - d[2]) * k
            d[3] += (s[4] - d[3]) * k
            d[4] += (s[5] - d[4]) * k
            px, pz = self.last_emit[1], self.last_emit[2]
            inst = math.hypot(d[0] - px, d[1] - pz) / dt
            # 卡在 2 m/s 以内：那是这台机器的量级，再大就是离散台阶的假象
            self.speed = 0.75 * self.speed + 0.25 * min(2.0, inst)
            self.last_emit = (now, d[0], d[1])
        msg = {
            'type': 'pose',
            't': round(now % 10000, 2),
            'x': round(self.disp[0], 3),
            'z': round(self.disp[1], 3),
            'h': round(self.disp[2], 4),
            'v': round(self.speed, 3),
            'mood': self.mood,
            'hits': 0,
            'rw': self.rewards,
            'pu': self.punished,
            'c': self.credit,
            'arr': self.arrived,
            'tk': 1 if self.target is not None else 0,
            'pin': 1 if self.pinned else 0,
            # 目标点是要去的那一点，不是关节现在指向哪儿
            'tx': round(self.target[0], 2) if self.target else round(self.disp[0], 2),
            'tz': round(self.target[1], 2) if self.target else round(self.disp[1], 2),
        }
        sys.stdout.write(json.dumps(msg, ensure_ascii=False) + '\n')
        sys.stdout.flush()
        # 树不用 50 Hz 报：10 Hz 够板子反应，串口也留出余量给位姿
        self.n_emit += 1
        if self.n_emit % 5 == 0 and self.seen_pose:
            self.sight()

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
        elif op == 'punish':
            board.punish()
        elif op == 'free':
            board.free()
        elif op in ('goal', 'grab') and len(f) >= 3:
            try:
                board.goto(float(f[1]), float(f[2]))
            except ValueError:
                pass
        elif op == 'joint' and len(f) >= 3:
            try:
                board.joint(float(f[1]), float(f[2]))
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
    emit_hz = EMIT_HZ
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

    # 场地只说一次：这片林子和 driver 训练时看的是同一片（同一个种子、同一条规则）
    half, obs = forest()
    TREES[:] = obs
    sys.stdout.write(json.dumps({'type': 'world', 'half': half,
                                 'obs': [[round(x, 2), round(z, 2), round(r, 2)]
                                         for x, z, r in obs]}) + '\n')
    sys.stdout.flush()
    sys.stderr.write('forest %d trees half %.1f m\n' % (len(obs), half))

    period = 1.0 / emit_hz
    nxt = time.time()
    try:
        while True:
            board.step()
            now = time.time()
            if now >= nxt:
                if board.seen_pose:
                    board.emit(now)
                nxt = now + period
            time.sleep(0.004)
    except KeyboardInterrupt:
        pass
    finally:
        board.close()


if __name__ == '__main__':
    main(sys.argv)
