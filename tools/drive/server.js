/*
 * 一个只看画面的页面，需要一个只会说位姿的服务。
 *
 * 这里不做任何决策：把 driver --serve 的标准输出原样转给浏览器，顺手把
 * interface/web 当作静态根。没有依赖，ws 握手与帧都是手写的，够用就好。
 * 核不在跑的时候，这里没有任何东西可发——不缓存、不回放、不代跑。
 *
 *   node tools/drive/server.js [port] [--driver]
 *   打开 http://127.0.0.1:8090/drive.html
 */
const http = require('http');
const fs = require('fs');
const path = require('path');
const crypto = require('crypto');
const dgram = require('dgram');
const { spawn } = require('child_process');
const readline = require('readline');

/* 指令不走 driver 的 stdin：那个口在某些启动方式下拿不到。UDP 一个口最稳。 */
const CMD_PORT = 8094;
const cmdSock = dgram.createSocket('udp4');

const PORT = parseInt(process.argv[2] || '8090', 10);
const ROOT = path.resolve(__dirname, '..', '..', 'interface', 'web');
const ENGINE = path.resolve(__dirname, '..', '..', 'engine');
const DRIVER = path.resolve(__dirname, '..', '..', 'build', 'driver.exe');
const BOARD = path.resolve(__dirname, 'board.py');
/* C 版的桥：和 board.py 说同一套话，但它直接调 driver.c 的世界与技能。
   有 build\board.exe 就用它，没有才退回 python 那份。 */
const BOARD_EXE = path.resolve(__dirname, '..', '..', 'build', 'board.exe');

/*
 * 核也可以不在这个进程里：S31 那块板子上跑着一份行为核，串口那头由
 * tools/drive/board.py 翻译成同样的话。--bridge 表示"核在别处，别报 idle"，
 * --board COM7 顺手把桥拉起来；两个都不用，就还是原来的等 driver。
 */
const bridgeAsk = process.argv.indexOf('--bridge') > 0;
let boardLink = null;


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
let worldMsg = null;   // 场地只报一次，晚连的人也要拿到
let thinkSeen = 0;     // 思考环帧计数，只为留痕
let vocabMsg = null;   // 词表也只报一次，同理
let driver = null;

/* 位姿一律现取现发：没有缓存回放，核不在就没有车。 */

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
  /* 词表只发一次，后连上来的页面也要拿得到，不然没法按它认字写一句。 */
  if (line.indexOf('"vocab"') >= 0) vocabMsg = line;
  /* 检验对话的回话留一行在 stderr 里，出问题时能看出是核没说话还是没送到。 */
  if (line.indexOf('"mouth_probe"') >= 0) console.error('[probe] ' + line.slice(0, 240));
  /* 思考环：每 20 帧留一行痕，证明后台一直在想，又不刷屏。 */
  if (line.indexOf('"think"') >= 0 && (thinkSeen++ % 20) === 0)
    console.error('[think] ' + line.slice(0, 260));
  const buf = frame(line);
  for (const ws of clients) {
    try { ws.write(buf); } catch (e) { clients.delete(ws); }
  }
}

const server = http.createServer((req, res) => {
  let url = decodeURIComponent(req.url.split('?')[0]);

  /*
   * 人手牵车：页面把"拖到哪 / 给一分 / 指个目标"写成 POST，这里原样写进
   * driver 的 stdin。服务照旧不做决定，只当一根线。
   */
  if (url === '/cmd') {
    if (req.method !== 'POST') { res.writeHead(405).end(); return; }
    let body = '';
    req.on('data', (d) => { body += d; if (body.length > 4096) req.destroy(); });
    req.on('end', () => {
      let line = '';
      try {
        const j = JSON.parse(body);
        if (j.op === 'grab' && isFinite(j.x) && isFinite(j.z)) line = 'grab ' + j.x + ' ' + j.z + '\n';
        else if (j.op === 'goal' && isFinite(j.x) && isFinite(j.z)) line = 'goal ' + j.x + ' ' + j.z + '\n';
        /* 关节级：把身体直接摆到那个点（内核那个最小可编程接口在板上的形状） */
        else if (j.op === 'joint' && isFinite(j.x) && isFinite(j.z)) line = 'joint ' + j.x + ' ' + j.z + '\n';
        else if (j.op === 'free') line = 'free\n';
        else if (j.op === 'reward') line = 'reward\n';
        else if (j.op === 'punish') line = 'punish\n';
        else if (j.op === 'talk' && isFinite(j.id)) {
          const n = Math.max(1, Math.min(24, Math.floor(j.n || 8)));
          line = 'talk ' + Math.floor(j.id) + ' ' + n + '\n';
        } else if (j.op === 'ask' && typeof j.text === 'string') {
          /* 一句人话原样交给核：听得懂多少是它自己的事。 */
          line = 'ask ' + j.text.slice(0, 300).replace(/[\r\n]+/g, ' ') + '\n';
        }
      } catch (e) { line = ''; }
      if (line) cmdSock.send(line, CMD_PORT, '127.0.0.1');
      res.writeHead(200, { 'content-type': 'application/json' });
      res.end(JSON.stringify({ ok: !!line && coreUp() }));
    });
    return;
  }

  /* 世界页用 /engine/... 引引擎脚本，这里把它映射回仓库里的 engine 目录。 */
  let base = ROOT;
  if (url.startsWith('/engine/')) { base = ENGINE; url = url.slice('/engine'.length); }
  let file = path.join(base, url);
  if (!path.resolve(file).startsWith(path.resolve(base))) { res.writeHead(403).end(); return; }
  if (url.endsWith('/')) file = path.join(file, 'index.html');
  fs.readFile(file, (err, data) => {
    if (err) { res.writeHead(404).end('not found'); return; }
    /* 不让页面吃自己那份缓存：改完 HTML 一刷新就该看到新的，
       不要靠加 ?r= 时间戳去撞缓存。 */
    res.writeHead(200, {
      'content-type': MIME[path.extname(file)] || 'application/octet-stream',
      'cache-control': 'no-store, must-revalidate'
    });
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
  if (vocabMsg) socket.write(frame(vocabMsg));
  /* 当前核的状态先报一次，页面据此决定画不画车。 */
  socket.write(frame(JSON.stringify({ type: 'core', state: coreUp() ? 'running' : 'idle' })));

  const drop = () => clients.delete(socket);
  socket.on('error', drop);
  socket.on('close', drop);
  socket.on('data', (buf) => {
    // 只处理关闭帧，别的一律不看：这个通道是单向的。
    if (buf.length && (buf[0] & 0x0f) === 0x8) drop();
  });
});

/*
 * 核不由页面代拉。默认只做静态根与转发，谁在跑 driver 谁说了算：
 *
 *   node tools/drive/server.js 8090            只有画面，等一个核把位姿送进来
 *   node tools/drive/server.js 8090 --driver   顺手把 build/driver.exe --serve 拉起来
 *   node tools/drive/server.js 8090 --bridge --board COM7
 *                                              核在 S31 上，串口那头由 board.py 翻译
 *   node tools/drive/server.js 8090 --driver --state build/s.bin
 *                                              带着上次的行当起核，换二进制也用这一行
 *
 * 核退出时向所有页面广播 core/exited，页面把车撤掉，不留最后一帧当活体。
 */
/* 有核就算 running：要么 driver 在这个进程里，要么桥把那块板子接进来了 */
function coreUp() {
  return !!(driver || boardLink || bridgeAsk);
}

/*
 * 桥：把串口对面那块板子说成 driver 的 JSON，页面完全不用改。
 * 解释器允许外部指定——pyserial 不一定装在系统自带那一个里。
 */
function startBoard(port) {
  if (boardLink) return;
  const useC = fs.existsSync(BOARD_EXE) && process.env.AEVUM_BOARD !== 'py';
  const cmd = useC ? BOARD_EXE : (process.env.AEVUM_PY || 'python');
  const args = useC ? [port] : [BOARD, port];
  boardLink = spawn(cmd, args, { stdio: ['ignore', 'pipe', 'pipe'] });
  console.error('board: ' + (useC ? 'board.exe' : 'board.py') + ' ' + port);
  readline.createInterface({ input: boardLink.stdout }).on('line', broadcast);
  boardLink.stderr.on('data', (d) => process.stderr.write('[board] ' + d));
  boardLink.on('exit', (code) => {
    console.error('board exited', code);
    boardLink = null;
  });
}

function startDriver() {
  if (driver) return;  const args = ['--serve'];
  const si = process.argv.indexOf('--state');

  /* 快照路径原样交给 driver：换二进制时两边指着同一个文件，行为接着走。 */
  if (si > 0 && process.argv[si + 1]) args.push('--state', process.argv[si + 1]);
  /* 夹子开关也原样传下去，页面这一层不解释它。 */
  if (process.argv.indexOf('--no-bracket') > 0) args.push('--no-bracket');
  /* 动作头接管比例原样透传：服务不做决定，只把开关交给 driver。 */
  const ai = process.argv.indexOf('--act');
  if (ai > 0 && process.argv[ai + 1]) args.push('--act', process.argv[ai + 1]);
  /* 无限思考环也原样透传：开着就在后台一直想，这几拍想几步由 driver 的默认值定。 */
  if (process.argv.indexOf('--think') > 0) args.push('--think');
  /* 语言核每拍前向也原样透传：开了核里就真的跑注意力与卷积池，页面才计分。 */
  if (process.argv.indexOf('--lang') > 0) args.push('--lang');
  /* 文法奖惩：说的话逐字判一遍，合 +250 / 首处破格 −600 / 收尾 +900。 */
  if (process.argv.indexOf('--gram') > 0) args.push('--gram');
  /* 读出表清零也透传：只有 driver 知道这张表长什么样，服务不碰它。 */
  if (process.argv.indexOf('--fresh') > 0) args.push('--fresh');
  driver = spawn(DRIVER, args, { stdio: ['pipe', 'pipe', 'pipe'] });
  readline.createInterface({ input: driver.stdout }).on('line', broadcast);
  driver.stderr.on('data', (d) => process.stderr.write('[driver] ' + d));
  driver.on('exit', (code) => {
    console.error('driver exited', code);
    driver = null;
    broadcast(JSON.stringify({ type: 'core', state: 'exited', code: code }));
  });
}

if (process.argv.indexOf('--driver') > 0) startDriver();

/* --board COM7: 板上那份行为核当核用，串口进、JSON 出 */
const bp = process.argv.indexOf('--board');
if (bp > 0 && process.argv[bp + 1]) startBoard(process.argv[bp + 1]);

server.listen(PORT, '127.0.0.1', () => {
  console.log('http://127.0.0.1:' + PORT + '/drive.html');
  console.log(driver ? 'driver started' : 'no driver: pass --driver to start build/driver.exe');
});
