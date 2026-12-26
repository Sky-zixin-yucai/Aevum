/* 网络荒野 NetworkWild —— 浏览器里的方块世界
   ------------------------------------------------------------------
   这个文件只干四件事，一件 WebGL 的事都不干：

     1. 存方块          一格 0.5 米，按 16×16 的区块分堆
     2. 吐三角形        每块一个 mesh，改一格只重建那一块（dirty 标记）
     3. 回答站立问题    这里能站多高、这里挡不挡人、这一列有没有东西
     4. 射线拾取        从眼睛沿视线走格子，告诉你指着哪一格、从哪一面进入

   引擎拿到 allChunks() / takeDirty() 的数组自己上传显存，自己画。
   它不知道什么是房子、什么是砖，只知道“一堆三角形”。

   加东西就三句话：
     world.fill(x0, y0, z0, x1, y1, z1, 'clay')
     world.set(x, y, z, 'beam')
     world.build()   // 引擎自己会调用
*/
(function (global) {
  'use strict';

  /* 一格 0.5 米：细到能砌出台阶，粗到一栋房子不会碎成十万个面。 */
  var UNIT = 0.5;
  /* 迈得上去的高度，比一格略高，楼梯才连得起来。 */
  var STEP = 0.62;
  /* 身体高度，判断墙面挡不挡人用。 */
  var BODY = 1.7;
  /* 一个区块 16×16 格（8 米见方）。改一格只重建这一块。 */
  var CHUNK = 16;

  /* 方块种类。每个面再乘一点朝向明暗，省得整面墙一个亮度。 */
  /* 方块表。只给顶点色，没有贴图：一种方块一个色，
     顶/侧/底不一样的分开给（草方块、原木、沙岩）。
     名字对齐 Minecraft，方便和原版对照；label 只给界面看。
     一条经验：片元会把竖直面当岩壁混一层灰，所以以竖面示人的颜色
     （泥土、树干、树叶）红通道要压低，不然整片发白。 */
  var TYPES = {
    /* 老房子那几种，名字不能改：服务器里那份世界按这些名字存着 */
    base: { color: [0.50, 0.49, 0.47], label: '地基' },
    clay: { color: [0.87, 0.84, 0.76], label: '陶土' },
    beam: { color: [0.39, 0.27, 0.18], label: '木梁' },
    plank: { color: [0.55, 0.40, 0.26], label: '木板' },
    tile: { color: [0.25, 0.24, 0.23], label: '瓦' },
    glass: { color: [0.56, 0.67, 0.74], label: '玻璃' },
    stair: { color: [0.47, 0.34, 0.22], label: '台阶' },
    earth: { color: [0.38, 0.29, 0.19], label: '夯土' },

    /* 石类 */
    stone: { color: [0.50, 0.50, 0.51], label: '石头' },
    cobble: { color: [0.42, 0.42, 0.43], label: '圆石' },
    stonebrick: { color: [0.46, 0.46, 0.47], label: '石砖' },
    gravel: { color: [0.50, 0.48, 0.47], label: '砂砾' },
    obsidian: { color: [0.10, 0.08, 0.14], label: '黑曜石' },

    /* 土类：竖面为主，红压住 */
    dirt: { color: [0.43, 0.31, 0.21], label: '泥土' },
    grass: { top: [0.30, 0.55, 0.20], side: [0.45, 0.34, 0.23], bottom: [0.43, 0.31, 0.21], label: '草方块' },
    sand: { color: [0.85, 0.80, 0.57], label: '沙' },
    sandstone: { top: [0.88, 0.83, 0.62], side: [0.79, 0.74, 0.54], label: '沙岩' },
    snow: { color: [0.88, 0.91, 0.95], label: '雪' },
    ice: { color: [0.58, 0.76, 0.88], label: '冰' },

    /* 木类 */
    log: { top: [0.62, 0.52, 0.32], side: [0.40, 0.29, 0.17], label: '原木' },
    leaf: { color: [0.10, 0.30, 0.06], label: '树叶' },

    /* 砖石与其它 */
    brick: { color: [0.58, 0.34, 0.29], label: '砖块' },
    water: { color: [0.22, 0.42, 0.66], label: '水' },

    /* 矿石：还没有分层世界，先只做颜色，等挖到深处再谈生成 */
    coal_ore: { color: [0.24, 0.24, 0.25], label: '煤矿石' },
    iron_ore: { color: [0.62, 0.55, 0.47], label: '铁矿石' },
    gold_ore: { color: [0.80, 0.68, 0.28], label: '金矿石' },
    diamond_ore: { color: [0.38, 0.80, 0.78], label: '钻石矿石' }
  };

  /* 六个面：法线 + 四个角（格内 0..1 的局部坐标）+ 明暗系数。
     引擎关了背面剔除，绕序不用管，法线对了就行。 */
  var FACES = [
    { n: [1, 0, 0], v: [[1, 0, 0], [1, 1, 0], [1, 1, 1], [1, 0, 1]], s: 0.94 },
    { n: [-1, 0, 0], v: [[0, 0, 1], [0, 1, 1], [0, 1, 0], [0, 0, 0]], s: 0.86 },
    { n: [0, 1, 0], v: [[0, 1, 1], [1, 1, 1], [1, 1, 0], [0, 1, 0]], s: 1.04 },
    { n: [0, -1, 0], v: [[0, 0, 0], [1, 0, 0], [1, 0, 1], [0, 0, 1]], s: 0.68 },
    { n: [0, 0, 1], v: [[1, 0, 1], [1, 1, 1], [0, 1, 1], [0, 0, 1]], s: 0.97 },
    { n: [0, 0, -1], v: [[0, 0, 0], [0, 1, 0], [1, 1, 0], [1, 0, 0]], s: 0.82 }
  ];

  function key(x, y, z) {
    return x + ',' + y + ',' + z;
  }

  /* 一格一个稳定的伪随机数：同一格每次重建都得到同一个值，
     不跟着页面刷新变，不然整个世界会一闪一闪。 */
  function hash3(x, y, z) {
    var h = Math.imul(x | 0, 73856093) ^ Math.imul(y | 0, 19349663) ^ Math.imul(z | 0, 83492791);
    h = Math.imul(h ^ (h >>> 13), 1274126177);
    return (h ^ (h >>> 16)) >>> 0;
  }
  function chunkOf(v) {
    return Math.floor(v / CHUNK);
  }
  function chunkKey(cx, cz) {
    return cx + ',' + cz;
  }

  function World() {
    this.cells = new Map();
    this.columns = new Set();
    this.dirty = new Set();
    this.blockCount = 0;
    /* 每一列有几块。挖掉最后一块时要把这一列从 columns 里撤掉，
       不然那块地明明空了，人还站在空气上。 */
    this.colCount = new Map();
    /* 尺寸常量挂实例上，引擎那边只拿到 world，不用再去猜 0.5 和 0.62。 */
    this.unit = UNIT;
    this.step = STEP;
    this.body = BODY;
    /* 方块表也挂实例上：引擎只拿到 world，手持栏要拿颜色和中文名，
       以前靠 world.types 取不到，整条手持栏一直是默认的白块。 */
    this.types = TYPES;
    /* 还没上报的改动。玩家没有存档这回事，但服务器要留着这份记录，
       所以每一格改动都记一笔，页面定时取走发给服务器。 */
    this.ops = [];
  }

  /* 标脏：一格动了，本块要重建；贴在块边上还要带上旁边那块，
     因为邻居的面剔除结果变了（不然交界处会留一条缝或重一面）。 */
  World.prototype._touch = function (x, z) {
    var cx = chunkOf(x), cz = chunkOf(z);
    this.dirty.add(chunkKey(cx, cz));
    var lx = x - cx * CHUNK, lz = z - cz * CHUNK;
    if (lx === 0) this.dirty.add(chunkKey(cx - 1, cz));
    if (lx === CHUNK - 1) this.dirty.add(chunkKey(cx + 1, cz));
    if (lz === 0) this.dirty.add(chunkKey(cx, cz - 1));
    if (lz === CHUNK - 1) this.dirty.add(chunkKey(cx, cz + 1));
  };

  /* ---- 存方块 ---------------------------------------------------------- */

  World.prototype.set = function (x, y, z, type) {
    if (!type) return this;
    x = Math.round(x); y = Math.round(y); z = Math.round(z);
    var k = key(x, y, z);
    if (this.cells.get(k) === type) return this;
    if (!this.cells.has(k)) {
      this.blockCount += 1;
      var ck = x + ',' + z;
      this.colCount.set(ck, (this.colCount.get(ck) || 0) + 1);
      this.columns.add(ck);
    }
    this.cells.set(k, type);
    this._touch(x, z);
    this.ops.push([x, y, z, type]);
    return this;
  };

  World.prototype.unset = function (x, y, z) {
    x = Math.round(x); y = Math.round(y); z = Math.round(z);
    var k = key(x, y, z);
    if (!this.cells.delete(k)) return this;
    this.blockCount -= 1;
    var ck = x + ',' + z;
    var n = (this.colCount.get(ck) || 1) - 1;
    if (n <= 0) { this.colCount.delete(ck); this.columns.delete(ck); }
    else { this.colCount.set(ck, n); }
    this._touch(x, z);
    this.ops.push([x, y, z, null]);
    return this;
  };

  World.prototype.get = function (x, y, z) {
    return this.cells.get(key(Math.round(x), Math.round(y), Math.round(z))) || null;
  };

  World.prototype.solid = function (x, y, z) {
    return this.cells.has(key(x, y, z));
  };

  /* ---- 世界记录（服务器的，不是玩家的存档） -----------------------------
     玩家没有存/读档这回事：页面打开就是当前世界，关掉也不问要不要保存。
     这一套只解决一件事——服务器进程重启以后，世界别退回出厂那栋房子。 */

  /* 把攒下的改动取走。没有改动就返回 null，页面据此决定要不要发请求。 */
  World.prototype.takeOps = function () {
    if (!this.ops.length) return null;
    var out = this.ops;
    this.ops = [];
    return out;
  };

  /* 服务器那份世界换上来之后，本地攒的旧改动一律作废：
     那些记的是“出厂世界长什么样”，回写会把玩家挖掉的方块又长回去。 */
  World.prototype.clearOps = function () {
    this.ops = [];
    return this;
  };

  /* 整份导出：键就是 "x,y,z"，值是方块名。世界不大，不做压缩。 */
  World.prototype.serialize = function () {
    var cells = {};
    this.cells.forEach(function (type, k) { cells[k] = type; });
    return { unit: UNIT, count: this.blockCount, cells: cells };
  };

  /* 整份恢复：清空后按记录重建，列索引和区块脏标记一起补回来。
     返回铺了多少格；调用方拿到之后要让引擎整份重建一次。 */
  World.prototype.restore = function (data) {
    if (!data || !data.cells) return 0;
    var self = this;
    this.cells.clear();
    this.colCount.clear();
    this.columns.clear();
    this.dirty.clear();
    this.blockCount = 0;
    var n = 0;
    Object.keys(data.cells).forEach(function (k) {
      var t = data.cells[k];
      if (!t || !TYPES[t]) return;
      var p = String(k).split(',');
      if (p.length !== 3) return;
      var x = parseInt(p[0], 10), y = parseInt(p[1], 10), z = parseInt(p[2], 10);
      if (!isFinite(x) || !isFinite(y) || !isFinite(z)) return;
      self.cells.set(key(x, y, z), t);
      self.blockCount += 1;
      var ck = x + ',' + z;
      self.colCount.set(ck, (self.colCount.get(ck) || 0) + 1);
      self.columns.add(ck);
      n += 1;
    });
    /* 所有区块都标脏，引擎重建时不会有漏掉的块。 */
    this.columns.forEach(function (ck) {
      var p = ck.split(',');
      self.dirty.add(chunkKey(parseInt(p[0], 10), parseInt(p[1], 10)));
    });
    return n;
  };

  /* 填一个实心长方体，含两个端点。 */
  World.prototype.fill = function (x0, y0, z0, x1, y1, z1, type) {
    var xa = Math.min(x0, x1), xb = Math.max(x0, x1);
    var ya = Math.min(y0, y1), yb = Math.max(y0, y1);
    var za = Math.min(z0, z1), zb = Math.max(z0, z1);
    for (var x = xa; x <= xb; x += 1) {
      for (var z = za; z <= zb; z += 1) {
        for (var y = ya; y <= yb; y += 1) this.set(x, y, z, type);
      }
    }
    return this;
  };

  /* 只铺一层顶面，用来做地板、楼板、屋顶（省掉内部方块）。 */
  World.prototype.plate = function (x0, z0, x1, z1, y, type) {
    for (var x = Math.min(x0, x1); x <= Math.max(x0, x1); x += 1) {
      for (var z = Math.min(z0, z1); z <= Math.max(z0, z1); z += 1) this.set(x, y, z, type);
    }
    return this;
  };

  /* 挖掉一块（开窗、开门洞、留楼梯洞）。 */
  World.prototype.hole = function (x0, y0, z0, x1, y1, z1) {
    for (var x = Math.min(x0, x1); x <= Math.max(x0, x1); x += 1) {
      for (var z = Math.min(z0, z1); z <= Math.max(z0, z1); z += 1) {
        for (var y = Math.min(y0, y1); y <= Math.max(y0, y1); y += 1) this.unset(x, y, z);
      }
    }
    return this;
  };


  /* ---- 吐三角形（按区块） ---------------------------------------------- */

  /* 只做这一块里的方块；邻格查全局表，所以跨块的面不会重画。 */
  World.prototype.buildChunk = function (cx, cz) {
    var x0 = cx * CHUNK, x1 = x0 + CHUNK - 1;
    var z0 = cz * CHUNK, z1 = z0 + CHUNK - 1;
    var positions = [];
    var normals = [];
    var colors = [];
    var indices = [];
    var base = 0;
    var cells = this.cells;

    cells.forEach(function (type, k) {
      var p = k.split(',');
      var x = +p[0], z = +p[2];
      if (x < x0 || x > x1 || z < z0 || z > z1) return;
      var y = +p[1];
      var def = TYPES[type] || TYPES.clay;
      var wx = x * UNIT, wy = y * UNIT, wz = z * UNIT;
      /* 逐格 3% 的明暗差：纯顶点色没有贴图，整片一个色看着像塑料。
         按格取而不是按面取，一格的六个面还得是同一种材料。 */
      var grain = 1 + ((hash3(x, y, z) % 1000) / 1000 - 0.5) * 0.06;

      for (var f = 0; f < 6; f += 1) {
        var face = FACES[f];
        if (cells.has(key(x + face.n[0], y + face.n[1], z + face.n[2]))) continue;
        /* 顶/侧/底分开给色的方块（草、原木、沙岩）按法线挑一组。 */
        var c = def.color;
        if (def.top || def.side || def.bottom) {
          if (face.n[1] > 0) c = def.top || def.side || def.color;
          else if (face.n[1] < 0) c = def.bottom || def.side || def.color;
          else c = def.side || def.color;
        }
        var s = face.s * grain;
        var r = Math.min(1, c[0] * s);
        var g = Math.min(1, c[1] * s);
        var b = Math.min(1, c[2] * s);
        for (var i = 0; i < 4; i += 1) {
          var v = face.v[i];
          positions.push(wx + v[0] * UNIT, wy + v[1] * UNIT, wz + v[2] * UNIT);
          normals.push(face.n[0], face.n[1], face.n[2]);
          colors.push(r, g, b);
        }
        indices.push(base, base + 1, base + 2, base, base + 2, base + 3);
        base += 4;
      }
    });

    return {
      positions: positions,
      normals: normals,
      colors: colors,
      indices: indices,
      quads: base / 4
    };
  };

  /* 启动时全建：返回所有非空区块。 */
  World.prototype.allChunks = function () {
    var seen = new Set();
    var cells = this.cells;
    cells.forEach(function (type, k) {
      var p = k.split(',');
      seen.add(chunkKey(chunkOf(+p[0]), chunkOf(+p[2])));
    });
    var out = [];
    seen.forEach(function (ck) {
      var parts = ck.split(',');
      var data = this.buildChunk(+parts[0], +parts[1]);
      if (data.quads) out.push({ key: ck, cx: +parts[0], cz: +parts[1], data: data });
    }, this);
    this.dirty.clear();
    return out;
  };

  /* 每帧问一次：哪些块脏了。返回 [{key,cx,cz,data}]，空数组表示没变。 */
  World.prototype.takeDirty = function () {
    if (!this.dirty.size) return null;
    var keys = [];
    this.dirty.forEach(function (ck) { keys.push(ck); });
    this.dirty.clear();
    var out = [];
    for (var i = 0; i < keys.length; i += 1) {
      var parts = keys[i].split(',');
      var cx = +parts[0], cz = +parts[1];
      out.push({ key: keys[i], cx: cx, cz: cz, data: this.buildChunk(cx, cz) });
    }
    return out;
  };

  /* ---- 回答站立问题 ---------------------------------------------------- */

  World.prototype.occupied = function (wx, wz) {
    return this.columns.has(Math.floor(wx / UNIT) + ',' + Math.floor(wz / UNIT));
  };

  World.prototype.floorAt = function (wx, wz, currentY) {
    var ix = Math.floor(wx / UNIT);
    var iz = Math.floor(wz / UNIT);
    if (!this.columns.has(ix + ',' + iz)) return null;
    var top = Math.floor((currentY + STEP) / UNIT);
    for (var y = top; y >= top - 24; y -= 1) {
      if (this.cells.has(key(ix, y, iz))) return (y + 1) * UNIT;
    }
    return null;
  };

  World.prototype.blocked = function (wx, wz, currentY) {
    var ix = Math.floor(wx / UNIT);
    var iz = Math.floor(wz / UNIT);
    if (!this.columns.has(ix + ',' + iz)) return false;
    var feet = currentY + STEP;
    var head = currentY + BODY;
    var from = Math.floor(feet / UNIT);
    var to = Math.floor(head / UNIT);
    for (var y = from; y <= to; y += 1) {
      if (this.cells.has(key(ix, y, iz))) return true;
    }
    return false;
  };

  /* ---- 盒子物理（人不是一个点，是一个盒子） ----------------------------- */

  /* 盒子：脚底中心 (x, y, z)，半宽 hw，身高 h，单位米。
     和任何实心格重叠就算撞上。e 让“正好贴着面”不算撞，
     不然站在格边会一直判定为卡住。 */
  World.prototype.boxHits = function (x, y, z, hw, h) {
    if (!this.blockCount) return false;
    var e = 1e-4;
    var ix0 = Math.floor((x - hw) / UNIT), ix1 = Math.floor((x + hw - e) / UNIT);
    var iz0 = Math.floor((z - hw) / UNIT), iz1 = Math.floor((z + hw - e) / UNIT);
    var iy0 = Math.floor(y / UNIT), iy1 = Math.floor((y + h - e) / UNIT);
    for (var ix = ix0; ix <= ix1; ix += 1) {
      for (var iz = iz0; iz <= iz1; iz += 1) {
        if (!this.columns.has(ix + ',' + iz)) continue;
        for (var iy = iy0; iy <= iy1; iy += 1) {
          if (this.cells.has(key(ix, iy, iz))) return true;
        }
      }
    }
    return false;
  };

  /* 脚能踩到的最高面（米）。盒子压到的每一列都查，取最高那块，
     所以站在台阶边缘不会掉，也不会半只脚陷进去。
     抬高不超过 STEP 的才算能踩：一格 0.5 能上，两层 1.0 就得跳了。
     没东西返回 null，让引擎退回地形高度。 */
  World.prototype.supportAt = function (x, z, y, hw) {
    var e = 1e-4;
    var ix0 = Math.floor((x - hw) / UNIT), ix1 = Math.floor((x + hw - e) / UNIT);
    var iz0 = Math.floor((z - hw) / UNIT), iz1 = Math.floor((z + hw - e) / UNIT);
    var top = Math.floor((y + STEP) / UNIT);
    var reach = y + STEP + e;
    var best = null;
    for (var ix = ix0; ix <= ix1; ix += 1) {
      for (var iz = iz0; iz <= iz1; iz += 1) {
        if (!this.columns.has(ix + ',' + iz)) continue;
        for (var iy = top; iy >= top - 24; iy -= 1) {
          if (this.cells.has(key(ix, iy, iz))) {
            var surf = (iy + 1) * UNIT;
            /* 高过抬脚的够不着——这一列当没踩到，别把人硬顶上去。 */
            if (surf <= reach && (best === null || surf > best)) best = surf;
            break;
          }
        }
      }
    }
    return best;
  };

  /* ---- 射线拾取（DDA 走格子） ------------------------------------------ */

  /* 从 (ox,oy,oz) 沿单位方向 (dx,dy,dz) 走，返回第一个实心格：
       { x, y, z, nx, ny, nz, dist }
     nx/ny/nz 是进入该格时穿过的那个面的法线（放置方块就用它）。
     maxDist 单位是米。 */
  World.prototype.pick = function (ox, oy, oz, dx, dy, dz, maxDist) {
    var len = Math.sqrt(dx * dx + dy * dy + dz * dz) || 1;
    dx /= len; dy /= len; dz /= len;

    var px = ox / UNIT, py = oy / UNIT, pz = oz / UNIT;
    var ix = Math.floor(px), iy = Math.floor(py), iz = Math.floor(pz);

    var stepX = dx > 0 ? 1 : -1;
    var stepY = dy > 0 ? 1 : -1;
    var stepZ = dz > 0 ? 1 : -1;

    var tdx = dx !== 0 ? Math.abs(1 / dx) : Infinity;
    var tdy = dy !== 0 ? Math.abs(1 / dy) : Infinity;
    var tdz = dz !== 0 ? Math.abs(1 / dz) : Infinity;

    var tmx = dx !== 0 ? (dx > 0 ? (ix + 1 - px) : (px - ix)) * tdx : Infinity;
    var tmy = dy !== 0 ? (dy > 0 ? (iy + 1 - py) : (py - iy)) * tdy : Infinity;
    var tmz = dz !== 0 ? (dz > 0 ? (iz + 1 - pz) : (pz - iz)) * tdz : Infinity;

    var maxT = maxDist / UNIT;
    var nx = 0, ny = 0, nz = 0;
    var t = 0;

    /* 起点已经在方块里（眼睛贴墙），直接算命中。 */
    if (this.cells.has(key(ix, iy, iz))) {
      return { x: ix, y: iy, z: iz, nx: 0, ny: 1, nz: 0, dist: 0 };
    }

    while (t <= maxT) {
      if (tmx < tmy && tmx < tmz) {
        ix += stepX; t = tmx; tmx += tdx;
        nx = -stepX; ny = 0; nz = 0;
      } else if (tmy < tmz) {
        iy += stepY; t = tmy; tmy += tdy;
        nx = 0; ny = -stepY; nz = 0;
      } else {
        iz += stepZ; t = tmz; tmz += tdz;
        nx = 0; ny = 0; nz = -stepZ;
      }
      if (t > maxT) break;
      if (this.cells.has(key(ix, iy, iz))) {
        return { x: ix, y: iy, z: iz, nx: nx, ny: ny, nz: nz, dist: t * UNIT };
      }
    }
    return null;
  };

  /* 世界坐标 → 格坐标，外面摆选中框用。 */
  World.prototype.centerOf = function (x, y, z) {
    return [
      (x + 0.5) * UNIT,
      (y + 0.5) * UNIT,
      (z + 0.5) * UNIT
    ];
  };

  /* ---- 第一个场景：一栋两层楼 ------------------------------------------ */

  /* 全部单位是“格”，乘 0.5 才是米。
     x ∈ [-20, 20]   20 米宽
     z ∈ [-48, -20]  14 米深，门朝 +z，人在 z=0 出生，走 10 米到门前
     地面 y=0，地板压在 y=0 那一层，站面 0.5
     一楼 y=1..5，二楼楼板 y=6，二楼 y=7..11，屋顶 y=12 起 */
  function buildHouse(w) {
    var W = 20;            // 半宽（格）
    var F = -20;           // 前墙 z
    var B = -48;           // 后墙 z
    var EAVE = 12;         // 屋顶起始层

    w.fill(-W - 2, -1, B - 2, W + 2, -1, F + 2, 'base');
    w.plate(-W, B, W, F, 0, 'plank');

    w.fill(-W, 1, B, -W, 11, F, 'clay');
    w.fill(W, 1, B, W, 11, F, 'clay');
    w.fill(-W, 1, B, W, 11, B, 'clay');
    w.fill(-W, 1, F, W, 11, F, 'clay');
    w.fill(-W, 1, B, -W, 11, B, 'beam');
    w.fill(W, 1, B, W, 11, B, 'beam');
    w.fill(-W, 1, F, -W, 11, F, 'beam');
    w.fill(W, 1, F, W, 11, F, 'beam');

    w.hole(-4, 1, F, 4, 5, F);
    w.fill(-5, 1, F, -5, 6, F, 'beam');
    w.fill(5, 1, F, 5, 6, F, 'beam');
    w.fill(-5, 6, F, 5, 6, F, 'beam');

    var sx0 = -18, sx1 = -13, sz0 = -44, sz1 = -30;
    w.plate(-W + 1, B + 1, W - 1, F - 1, 6, 'plank');
    w.hole(sx0, 6, sz0, sx1, 6, sz1);

    for (var k = 0; k <= 6; k += 1) {
      var zA = sz1 - (k + 1) * 2;
      var zB = sz1 - k * 2;
      w.fill(sx0, 0, zA, sx1, k, zB, 'stair');
    }

    function windowHole(cx, y0, cz) {
      w.fill(cx - 2, y0, cz, cx + 2, y0 + 2, cz, 'glass');
    }
    windowHole(-12, 2, F);
    windowHole(12, 2, F);
    windowHole(-12, 8, F);
    windowHole(12, 8, F);
    w.fill(-W, 2, -32, -W, 4, -26, 'glass');
    w.fill(-W, 8, -32, -W, 10, -26, 'glass');
    w.fill(W, 2, -32, W, 4, -26, 'glass');
    w.fill(W, 8, -32, W, 10, -26, 'glass');

    for (var t = 0; t <= 4; t += 1) {
      w.plate(-W - 1, B - 1 + t * 3, W + 1, F + 1 - t * 3, EAVE + t, 'tile');
    }
    w.fill(-W - 1, EAVE + 4, -35, W + 1, EAVE + 4, -33, 'beam');

    for (var s = 0; s < 3; s += 1) {
      w.fill(-5, 0, F + 1 + s * 2, 5, 0, F + 2 + s * 2, 'stair');
    }

    return w;
  }

  /* ---- 树：方块长出来的 ------------------------------------------------
     没有写实树那套几何，就只有格子。那就把格子长好：
     干会歪、冠是不规则球壳、同 seed 同形状。
     为什么强行要求「同 seed 同形状」：树每局都由页面重种一遍，
     形状必须一模一样，set() 才会发现值没变、不产生 ops；
     一旦每次随机，服务器上的世界就会被自己反复改写。

     gy 是树根所在的那一格（不是米），树往 +y 长。 */
  function seedRandom(seed) {
    var h = (seed | 0) ^ 0x9e3779b9;
    return function () {
      h = (h * 1664525 + 1013904223) >>> 0;
      return h / 4294967296;
    };
  }

  function plantTree(w, gx, gy, gz, seed) {
    var rnd = seedRandom(seed);
    var h = 10 + Math.floor(rnd() * 5);          // 干 10~14 格 = 5~7 米
    var lean = (rnd() - 0.5) * 2.2;              // 整棵的歪斜
    var bend = (rnd() - 0.5) * 1.6;              // 中段再拐一下
    var tx = gx, tz = gz;
    for (var i = 0; i < h; i++) {
      var k = i / h;
      /* k*k 让根部笔直、梢头才偏出去，不是一根斜棍 */
      tx = gx + Math.round(lean * k * k * 1.6 + bend * k * k * k * 1.2);
      w.set(tx, gy + i, tz, 'beam');
    }

    var r = 3 + Math.round(rnd() * 2);           // 冠半径 3~5 格 = 1.5~2.5 米
    var cy = gy + h - 1;                          // 冠心：梢头往下压一点
    var inner = (r - 1.9) * (r - 1.9);           // 内部掏空，只留一层壳
    for (var dy = -r; dy <= r; dy++) {
      for (var dx = -r - 1; dx <= r + 1; dx++) {
        for (var dz = -r - 1; dz <= r + 1; dz++) {
          var dyw = dy * 1.35;                    // 竖向压扁，树冠不是正球
          var d2 = dx * dx + dz * dz + dyw * dyw;
          if (d2 > r * r + 0.7) continue;
          if (d2 < inner) continue;
          /* 冠缘随机缺口：不然一眼就是个标准球 */
          if (d2 > r * r - 2.0 && rnd() < 0.24) continue;
          w.set(tx + dx, cy + dy, tz + dz, 'leaf');
        }
      }
    }
    return w;
  }

  /* ---- 出厂 ------------------------------------------------------------ */

  var world = buildHouse(new World());

  global.NetworkWild = {
    unit: UNIT,
    step: STEP,
    body: BODY,
    chunk: CHUNK,
    types: TYPES,
    /* 手持栏顺序。数字键 1..9 选前九个，[ ] 往前/往后翻一整圈。
       前九个按“搭房子最顺手”排：草、土、石头、圆石、石砖、沙、沙岩、砂砾、原木。 */
    order: ['grass', 'dirt', 'stone', 'cobble', 'stonebrick', 'sand', 'sandstone', 'gravel', 'log',
            'plank', 'leaf', 'brick', 'glass', 'water', 'coal_ore', 'iron_ore', 'gold_ore',
            'diamond_ore', 'snow', 'obsidian'],
    World: World,
    create: function () { return new World(); },
    house: buildHouse,
    plantTree: plantTree,
    world: world
  };

  /* 引擎只要看到这个东西就接上：它给顶点，也给“能不能站”“指着哪”的答案。 */
  global.AEVUM_WORLD_SOLID = world;

})(window);
