#!/usr/bin/env python
"""网络荒野（NetworkWild）的世界服务器。

一个进程干两件事：

  1. 把仓库根目录当静态站点发出去（和 python -m http.server 一样）
  2. 在 /world 上收发世界记录，落盘成一份 JSON

     GET  /world   整份世界 {"cells": {"x,y,z": "clay", ...}, "saved": "..."}
     POST /world   增量 {"ops": [[x, y, z, "clay"], [x, y, z, null], ...]}
                   null 表示这一格被挖掉，字符串表示放上了这个方块

玩家那边没有存档这回事，页面上也没有任何“读档/存档”入口；
这份文件只归服务器，进程重启后世界接着上次继续。

    D:\\venv\\Scripts\\python.exe tools\\wild_server.py --port 8898
"""

import argparse
import json
import os
import sys
import threading
import time
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer

LOCK = threading.Lock()

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_STATE = os.path.join(REPO_ROOT, 'data', 'wild', 'world-state.json')


class WorldHandler(SimpleHTTPRequestHandler):
    root = REPO_ROOT
    state_path = DEFAULT_STATE

    def __init__(self, *args, **kwargs):
        super().__init__(*args, directory=WorldHandler.root, **kwargs)

    # 这是本机开发服务器：页面和脚本改完就要立刻看到，一律不许缓存。
    # 否则 index.html 命中缓存时，里面引用的脚本版本号根本没机会变，
    # 改了 network-wild.js 却看着像没改。
    def end_headers(self):
        self.send_header('Cache-Control', 'no-store, must-revalidate')
        self.send_header('Pragma', 'no-cache')
        self.send_header('Expires', '0')
        super().end_headers()

    # 静态资源不刷屏，只把 /world 的读写记一行
    def log_message(self, fmt, *args):
        line = fmt % args
        if '/world' in line:
            sys.stderr.write('[world] %s\n' % line)

    def _read_state(self):
        if not os.path.exists(WorldHandler.state_path):
            return {'cells': {}}
        try:
            with open(WorldHandler.state_path, 'r', encoding='utf-8') as fp:
                data = json.load(fp)
        except Exception as exc:  # 文件坏了就当空世界，不让整个服务倒下
            sys.stderr.write('[world] state unreadable (%s), starting empty\n' % exc)
            return {'cells': {}}
        if not isinstance(data, dict):
            return {'cells': {}}
        if not isinstance(data.get('cells'), dict):
            data['cells'] = {}
        return data

    def _write_state(self, state):
        path = WorldHandler.state_path
        os.makedirs(os.path.dirname(path), exist_ok=True)
        tmp = path + '.tmp'
        with open(tmp, 'w', encoding='utf-8') as fp:
            json.dump(state, fp, ensure_ascii=False, separators=(',', ':'))
        os.replace(tmp, path)

    def _send_json(self, payload, code=200):
        body = json.dumps(payload, ensure_ascii=False).encode('utf-8')
        self.send_response(code)
        self.send_header('Content-Type', 'application/json; charset=utf-8')
        self.send_header('Content-Length', str(len(body)))
        self.send_header('Cache-Control', 'no-store')
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if self.path.split('?', 1)[0] == '/world':
            with LOCK:
                initialized = os.path.exists(WorldHandler.state_path)
                state = self._read_state()
            # 从没记录过 和 记录为空 是两件事：前者要页面把出厂世界交上来当起点
            state['initialized'] = initialized
            self._send_json(state)
            return
        super().do_GET()

    def do_POST(self):
        if self.path.split('?', 1)[0] != '/world':
            self.send_error(404, 'only /world accepts POST')
            return
        length = int(self.headers.get('Content-Length') or 0)
        raw = self.rfile.read(length) if length else b'{}'
        try:
            payload = json.loads(raw.decode('utf-8'))
        except Exception as exc:
            self._send_json({'ok': False, 'error': 'bad json: %s' % exc}, 400)
            return

        ops = payload.get('ops') if isinstance(payload, dict) else None
        if not isinstance(ops, list):
            self._send_json({'ok': False, 'error': 'ops must be a list'}, 400)
            return

        with LOCK:
            state = self._read_state()
            cells = state['cells']
            applied = 0
            for op in ops:
                if not isinstance(op, (list, tuple)) or len(op) < 4:
                    continue
                try:
                    k = '%d,%d,%d' % (int(op[0]), int(op[1]), int(op[2]))
                except (TypeError, ValueError):
                    continue
                kind = op[3]
                if kind:
                    cells[k] = str(kind)
                else:
                    cells.pop(k, None)
                applied += 1
            state['cells'] = cells
            state['saved'] = time.strftime('%Y-%m-%d %H:%M:%S')
            state['unit'] = 0.5
            self._write_state(state)

        self._send_json({'ok': True, 'applied': applied, 'count': len(cells)})


def main():
    parser = argparse.ArgumentParser(description='网络荒野世界服务器（静态文件 + 世界记录）')
    parser.add_argument('--port', type=int, default=8898)
    parser.add_argument('--host', default='127.0.0.1')
    parser.add_argument('--state', default=DEFAULT_STATE, help='世界记录文件路径')
    parser.add_argument('--root', default=REPO_ROOT, help='静态站点根目录')
    args = parser.parse_args()

    WorldHandler.root = os.path.abspath(args.root)
    WorldHandler.state_path = os.path.abspath(args.state)

    server = ThreadingHTTPServer((args.host, args.port), WorldHandler)
    sys.stderr.write('[world] serving %s on http://%s:%d\n' % (WorldHandler.root, args.host, args.port))
    sys.stderr.write('[world] state file %s\n' % WorldHandler.state_path)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()


if __name__ == '__main__':
    main()
