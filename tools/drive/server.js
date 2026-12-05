/*
 * 一个只看画面的页面，需要一个只会说位姿的服务。
 *
 * 这里不做任何决策：把 driver --serve 的标准输出原样转给浏览器，顺手把
 * interface/web 当作静态根。没有依赖，ws 握手与帧都是手写的，够用就好。
 *
 *   node tools/drive/server.js [port]
 *   打开 http://127.0.0.1:8090/drive.html
 */
const http = require('http');
const fs = require('fs');
const path = require('path');
const crypto = require('crypto');
const { spawn } = require('child_process');
const readline = require('readline');

const PORT = parseInt(process.argv[2] || '8090', 10);
const ROOT = path.resolve(__dirname, '..', '..', 'interface', 'web');
const ENGINE = path.resolve(__dirname, '..', '..', 'engine');
const DRIVER = path.resolve(__dirname, '..', '..', 'build', 'driver.exe');

const MIME = {
  '.html': 'text/html; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.json': 'application/json',
  '.gltf': 'model/gltf+json',
  '.glb': 'model/gltf-binary',
  '.bin': 'application/octet-stream',
  '.png': 'image/png',
  '.jpg': 'image/jpeg',
  '.svg': 'image/svg+xml'
};

const clients = new Set();
const last = [];   // 新客户端先补最后两条，免得开场空白
let worldMsg = null;   // 场地只报一次，晚连的人也要拿到

function frame(text) {
  const body = Buffer.from(text);
  let head;
  if (body.length < 126) {
    head = Buffer.from([0x81, body.length]);
  } else if (body.length < 65536) {
    head = Buffer.alloc(4);
    head[0] = 0x81;
    head[1] = 126;
    head.writeUInt16BE(body.length, 2);
  } else {
    head = Buffer.alloc(10);
    head[0] = 0x81;
    head[1] = 127;
    head.writeBigUInt64BE(BigInt(body.length), 2);
  }
  return Buffer.concat([head, body]);
}

function broadcast(line) {
  if (!worldMsg && line.indexOf('"world"') >= 0) worldMsg = line;
  last.push(line);
  if (last.length > 2) last.shift();
  const buf = frame(line);
  for (const ws of clients) {
    try { ws.write(buf); } catch (e) { clients.delete(ws); }
  }
}

const server = http.createServer((req, res) => {
  let url = decodeURIComponent(req.url.split('?')[0]);
  /* 世界页用 /engine/... 引引擎脚本，这里把它映射回仓库里的 engine 目录。 */
  let base = ROOT;
  if (url.startsWith('/engine/')) { base = ENGINE; url = url.slice('/engine'.length); }
  let file = path.join(base, url);
  if (!path.resolve(file).startsWith(path.resolve(base))) { res.writeHead(403).end(); return; }
  if (url.endsWith('/')) file = path.join(file, 'index.html');
  fs.readFile(file, (err, data) => {
    if (err) { res.writeHead(404).end('not found'); return; }
    res.writeHead(200, { 'content-type': MIME[path.extname(file)] || 'application/octet-stream' });
    res.end(data);
  });
});

server.on('upgrade', (req, socket) => {
  if (!req.url.startsWith('/stream')) { socket.destroy(); return; }
  const key = req.headers['sec-websocket-key'];
  if (!key) { socket.destroy(); return; }
  const accept = crypto.createHash('sha1')
    .update(key + '258EAFA5-E914-47DA-95CA-C5AB0DC85B11')
    .digest('base64');
  socket.write(
    'HTTP/1.1 101 Switching Protocols\r\n' +
    'Upgrade: websocket\r\nConnection: Upgrade\r\n' +
    'Sec-WebSocket-Accept: ' + accept + '\r\n\r\n'
  );
  socket.setNoDelay(true);
  clients.add(socket);
  if (worldMsg) socket.write(frame(worldMsg));
  for (const line of last) socket.write(frame(line));

  const drop = () => clients.delete(socket);
  socket.on('error', drop);
  socket.on('close', drop);
  socket.on('data', (buf) => {
    // 只处理关闭帧，别的一律不看：这个通道是单向的。
    if (buf.length && (buf[0] & 0x0f) === 0x8) drop();
  });
});

const driver = spawn(DRIVER, ['--serve'], { stdio: ['ignore', 'pipe', 'pipe'] });
readline.createInterface({ input: driver.stdout }).on('line', broadcast);
driver.stderr.on('data', (d) => process.stderr.write('[driver] ' + d));
driver.on('exit', (code) => {
  console.error('driver exited', code);
  process.exit(1);
});

server.listen(PORT, '127.0.0.1', () => {
  console.log('http://127.0.0.1:' + PORT + '/drive.html');
});
