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
    /* 地形体素化的两个入口，由引擎注进来（引擎才有那张高度图）：
         heightFn(格x, 格z) -> 该列地面高度（米）
         voxelBounds {x0,x1,z0,z1} -> 只在这一片格子里出地形
       两个都为 null 时，这个文件的行为和以前一模一样。 */
    this.heightFn = null;
    this.voxelBounds = null;
    /* 被挖掉的地形格："x,y,z"。地形本身不进 cells（十六万列存不下），
       只有被挖过的才记一笔，所以这个集合平时是空的，挖一个长一个。
       记录跟方块走同一条路：序列化成 cells 里的一条 "air"，
       服务器不用认识它，照样按 {"x,y,z": 类型} 存。 */
    this.dug = new Set();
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
    /* 挖掉的地形折进同一张表，标成 air：服务器只认“这格当前是什么”，
       不需要为地形单开一个字段。 */
    this.dug.forEach(function (k) { cells[k] = 'air'; });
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
      var p = String(k).split(',');
      if (p.length !== 3) return;
      var x = parseInt(p[0], 10), y = parseInt(p[1], 10), z = parseInt(p[2], 10);
      if (!isFinite(x) || !isFinite(y) || !isFinite(z)) return;
      /* air 不是方块，是“这块地形被挖掉了”。它不进 cells，
         进 dug，不然它会当成一种实心材料参与碰撞和面剔除。 */
      if (t === 'air') {
        self.dug.add(key(x, y, z));
        self.dirty.add(chunkKey(chunkOf(x), chunkOf(z)));
        return;
      }
      if (!t || !TYPES[t]) return;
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

    /* 一片面带颜色推进去。地形层要按格号批量出面，跟方块那套内联写法
       逻辑一样，抽出来省得写六遍。 */
    function pushFace(fi, gx, gy, gz, lc, k) {
      var pf = FACES[fi];
      var pk = pf.s * k;
      var pr = Math.min(1, lc[0] * pk);
      var pg = Math.min(1, lc[1] * pk);
      var pb = Math.min(1, lc[2] * pk);
      var pxx = gx * UNIT, pyy = gy * UNIT, pzz = gz * UNIT;
      for (var pi = 0; pi < 4; pi += 1) {
        var pv = pf.v[pi];
        positions.push(pxx + pv[0] * UNIT, pyy + pv[1] * UNIT, pzz + pv[2] * UNIT);
        normals.push(pf.n[0], pf.n[1], pf.n[2]);
        colors.push(pr, pg, pb);
      }
      indices.push(base, base + 1, base + 2, base, base + 2, base + 3);
      base += 4;
    }

    /* 一片叶子：格内任意尺寸的小盒，六个面照常出，明暗跟着 FACES 走。
       返回顶点数，调用处累加到 base。 */
    function pushLeafBox(px, py, pz, sx, sy, sz, rgb, k) {
      var n = 0;
      for (var lf = 0; lf < 6; lf += 1) {
        var lface = FACES[lf];
        var ls = lface.s * k;
        var lr = Math.min(1, rgb[0] * ls);
        var lg = Math.min(1, rgb[1] * ls);
        var lb = Math.min(1, rgb[2] * ls);
        for (var li = 0; li < 4; li += 1) {
          var lv = lface.v[li];
          positions.push(px + lv[0] * sx * UNIT, py + lv[1] * sy * UNIT, pz + lv[2] * sz * UNIT);
          normals.push(lface.n[0], lface.n[1], lface.n[2]);
          colors.push(lr, lg, lb);
        }
        indices.push(base + n, base + n + 1, base + n + 2, base + n, base + n + 2, base + n + 3);
        n += 4;
      }
      return n;
    }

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

      /* 树叶不画整块立方体：先看哪几面朝空气，把一格拆成几片薄叶，
         朝空气的那侧整体推出去形成毛刺，被完全包住的格子不画。
         MC 的树叶是每个面贴同一张 2D 图，转角处对不上；这里靠邻接信息，
         空隙在三维里是连续的，从侧面能看进去。 */
      if (type === 'leaf') {
        var exposed = 0, eox = 0, eoy = 0, eoz = 0;
        for (var d = 0; d < 6; d += 1) {
          var en = FACES[d].n;
          if (!cells.has(key(x + en[0], y + en[1], z + en[2]))) {
            exposed += 1;
            eox += en[0]; eoy += en[1]; eoz += en[2];
          }
        }
        if (exposed === 0) return;
        /* 越靠外越碎：三个方向都透气的角格撒满十二片，贴着一面墙的八片。
           片要小到像叶子（5~13 厘米），所以数量得多。 */
        var tufts = exposed <= 2 ? 8 : (exposed <= 4 ? 10 : 12);
        var em = Math.sqrt(eox * eox + eoy * eoy + eoz * eoz) || 1;
        var bxp = (eox / em) * 0.10, byp = (eoy / em) * 0.10, bzp = (eoz / em) * 0.10;
        for (var t = 0; t < tufts; t += 1) {
          var ta = (hash3(x * 7 + t, y * 13 + t * 3, z * 11 + t * 5) % 1000) / 1000;
          var tb = (hash3(x * 17 + t * 3, y * 3 + t * 7, z * 23 + t) % 1000) / 1000;
          var tc = (hash3(x * 5 + t * 11, y * 19 + t * 2, z * 7 + t * 9) % 1000) / 1000;
          /* 先按 2×3×2 的槽位摊开再抖，不然十二片会挤成一团 */
          var gx = t % 2, gy = Math.floor(t / 2) % 3, gz = Math.floor(t / 6) % 2;
          var ccx = 0.25 + gx * 0.5 + (ta - 0.5) * 0.46 + bxp;
          var ccy = 0.20 + gy * 0.30 + (tb - 0.5) * 0.34 + byp;
          var ccz = 0.25 + gz * 0.5 + (tc - 0.5) * 0.46 + bzp;
          /* 横向 0.10~0.26 格（5~13 厘米），竖向压到 0.08~0.20 */
          var tsx = 0.10 + ta * 0.16;
          var tsy = 0.08 + tb * 0.12;
          var tsz = 0.10 + tc * 0.16;
          base += pushLeafBox(wx + (ccx - tsx * 0.5) * UNIT,
                              wy + (ccy - tsy * 0.5) * UNIT,
                              wz + (ccz - tsz * 0.5) * UNIT,
                              tsx, tsy, tsz, def.color, grain * (0.86 + ta * 0.26));
        }
        return;
      }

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

    /* ---- 地形体素层 ---------------------------------------------------
       地面不再交给引擎那张平滑三角网，改由这里按 0.5 米的格子抬成台阶。
       高度还是从高度图采样（heightFn），地形形状一点没变，
       变的只是"坡"变成"一级一级的台"。
       地形只读：挖和放照旧进 cells；cells 里有方块的地形格直接让位，
       所以房子和树是站在台阶上的，不会和地面打架。 */
    var hfn = this.heightFn;
    var vb = this.voxelBounds;
    if (hfn && vb) {
      var DIR_FACE = [0, 1, 4, 5];
      var DIR_OPP = [1, 0, 3, 2, 5, 4];
      var DIR_OX = [1, -1, 0, 0];
      var DIR_OZ = [0, 0, 1, -1];
      /* 颜色对齐现在这张草地的观感，不用 TYPES.grass：
         那套色是给方块表看的，直接拿来比地面暗一截。 */
      var C_TOP = [0.30, 0.60, 0.22];
      var C_EDGE = [0.24, 0.40, 0.16];
      var C_DIRT = [0.43, 0.31, 0.21];
      var C_ROCK = [0.50, 0.50, 0.51];
      var tgx0 = Math.max(x0, vb.x0), tgx1 = Math.min(x1, vb.x1);
      var tgz0 = Math.max(z0, vb.z0), tgz1 = Math.min(z1, vb.z1);
      var selfW = this;
      /* 整个区块（带一圈边界）的顶面一次算完：每列要查自己加四个邻居，
         逐次调 columnTop 就是 5×9 次采样；摊到网格上每格只采 9 次。 */
      var WIN = CHUNK + 2;
      var topGrid = new Int16Array(WIN * WIN);
      for (var wi0 = 0; wi0 < WIN; wi0 += 1) {
        for (var wj0 = 0; wj0 < WIN; wj0 += 1) {
          topGrid[wi0 * WIN + wj0] = selfW.baseTop(x0 - 1 + wi0, z0 - 1 + wj0);
        }
      }
      var localTop = function (lgx, lgz) {
        var bt = topGrid[(lgx - x0 + 1) * WIN + (lgz - z0 + 1)];
        if (!selfW.dug.size) return bt;
        var ly = bt, lfl = bt - DEPTH;
        while (ly > lfl && selfW.dug.has(key(lgx, ly, lgz))) ly -= 1;
        return ly;
      };
      var localBase = function (lgx, lgz) {
        return topGrid[(lgx - x0 + 1) * WIN + (lgz - z0 + 1)];
      };
      /* 这一列被挖掉了几层。顶面配色按这个数分层，不走 baseTop 相减——
         挖过之后 baseTop 只是原始量化高度，跟真实顶面能否对上不该由它决定。 */
      var localDig = function (lgx, lgz) {
        if (!selfW.dug.size) return 0;
        var bi = (lgx - x0 + 1) * WIN + (lgz - z0 + 1);
        var by = topGrid[bi];
        var ly = by, n = 0, lfl = by - DEPTH;
        while (ly > lfl && selfW.dug.has(key(lgx, ly, lgz))) { ly -= 1; n += 1; }
        return n;
      };
      for (var tgx = tgx0; tgx <= tgx1; tgx += 1) {
        for (var tgz = tgz0; tgz <= tgz1; tgz += 1) {
          /* 顶面取 ceil：方块顶永远不低于真实地面，
             这样旧的三角网地形被整个盖在下面，不会从缝里冒出来。 */
          var ttop = localTop(tgx, tgz);
          /* 挖过的列，顶面已经在地表以下：从草变成土，再深变成石头。
             不然挖两米深的坑底还是绿草，看着像一块地毯而不是一个坑。 */
          var digd = localDig(tgx, tgz);
          var topC = digd === 0 ? C_TOP : (digd <= 2 ? C_DIRT : C_ROCK);
          /* 这一格已经被方块占了（房子地基、树干），地形让位 */
          if (cells.has(key(tgx, ttop, tgz))) continue;
          var tg = 1 + ((hash3(tgx, 97, tgz) % 1000) / 1000 - 0.5) * 0.10;
          if (!cells.has(key(tgx, ttop + 1, tgz))) {
            pushFace(2, tgx, ttop, tgz, topC, tg);
          }
          for (var td = 0; td < 4; td += 1) {
            var nx = tgx + DIR_OX[td], nz = tgz + DIR_OZ[td];
            var ntop = localTop(nx, nz);
            /* 邻列不比本列低，这一面就是埋着的，不画 */
            if (ntop >= ttop) continue;
            var low = Math.max(ntop + 1, ttop - DEPTH + 1);
            for (var ty = ttop; ty >= low; ty -= 1) {
              if (cells.has(key(tgx, ty, tgz))) continue;
              if (cells.has(key(nx, ty, nz))) continue;
              var lay = ttop - ty;
              /* 侧壁也跟着挖深分层：挖开的坑，最上面一层不是草边，是土。 */
              var lc;
              if (lay === 0) lc = digd === 0 ? C_EDGE : C_DIRT;
              else lc = (digd + lay) <= 3 ? C_DIRT : C_ROCK;
              pushFace(DIR_FACE[td], tgx, ty, tgz, lc, tg);
            }
          }
        }
      }
      /* 掏进去的洞（横着挖）：那一格自己不出面，四周还是实心的邻居
         要把朝向洞的那一面补上，不然看进去是一张空洞的皮。
         竖着挖的情况上面的“列间侧面”已经盖住了。 */
      if (this.dug.size) {
        this.dug.forEach(function (dk) {
          var dp = dk.split(',');
          var dx = +dp[0], dy = +dp[1], dz = +dp[2];
          if (dx < tgx0 || dx > tgx1 || dz < tgz0 || dz > tgz1) return;
          for (var df = 0; df < 6; df += 1) {
            var dn = FACES[df].n;
            var mx = dx + dn[0], my = dy + dn[1], mz = dz + dn[2];
            if (cells.has(key(mx, my, mz))) continue;
            if (!selfW.terrainSolid(mx, my, mz)) continue;
            var mlay = localTop(mx, mz) - my;
            var mlc = mlay === 0 ? C_EDGE : (mlay === 1 ? C_DIRT : C_ROCK);
            pushFace(DIR_OPP[df], mx, my, mz, mlc, 1);
          }
        });
      }
    }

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
    /* 地形铺到哪儿，那些区块就都得建出来：它们没有格子记录，
       只靠 cells 遍历的话一个都不会出现。 */
    if (this.heightFn && this.voxelBounds) {
      var vbx0 = chunkOf(this.voxelBounds.x0), vbx1 = chunkOf(this.voxelBounds.x1);
      var vbz0 = chunkOf(this.voxelBounds.z0), vbz1 = chunkOf(this.voxelBounds.z1);
      for (var vcx = vbx0; vcx <= vbx1; vcx += 1) {
        for (var vcz = vbz0; vcz <= vbz1; vcz += 1) seen.add(chunkKey(vcx, vcz));
      }
    }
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

  /* ---- 地形（方块土地） ------------------------------------------------
     地形不进 cells：十六万列 × 几十层存不下，也没必要——
     它由高度图确定性算出来，只有被挖过的格子才留记录（dug）。
     所以下面每个函数都是“现算 + 查 dug”，不占内存。 */

  /* 一列最多能挖多深（层）。64 层 = 32 米，到底算基岩，再挖不动。 */
  var DEPTH = 64;

  /* 原始顶面层（不管挖没挖）。3×3 平均挡住量化乱跳。 */
  World.prototype.baseTop = function (gx, gz) {
    var hfn = this.heightFn;
    if (!hfn) return 0;
    var sum = 0;
    for (var si = -1; si <= 1; si += 1) {
      for (var sj = -1; sj <= 1; sj += 1) sum += hfn(gx + si, gz + sj);
    }
    return Math.ceil((sum / 9) / UNIT) - 1;
  };

  /* 这一列现在最高的实心层。先做 3×3 平均再量化：
     直接对原始高度 ceil 的话，缓坡上整片地面都挤在同一个阈值附近，
     相邻列会在两层之间乱跳，地面就成一片孤立的方块疙瘩，不是连续台阶。 */
  World.prototype.columnTop = function (gx, gz) {
    if (!this.heightFn) return null;
    var top = this.baseTop(gx, gz);
    if (!this.dug.size) return top;
    var y = top;
    var floor = top - DEPTH;
    while (y > floor && this.dug.has(key(gx, y, gz))) y -= 1;
    return y;
  };

  /* 这一格是不是实心地形（被挖空的格不算）。 */
  World.prototype.terrainSolid = function (gx, gy, gz) {
    if (!this.heightFn) return false;
    var top = this.columnTop(gx, gz);
    return gy <= top && gy > top - DEPTH;
  };

  /* 挖掉一格地形。已经到底就什么都不做，返回 false。 */
  World.prototype.dig = function (x, y, z) {
    if (!this.heightFn) return false;
    var top = this.columnTop(x, z);
    if (y > top || y <= top - DEPTH) return false;
    if (!this.dug.add(key(x, y, z))) return false;
    this._touch(x, z);
    this.ops.push([x, y, z, 'air']);
    return true;
  };

  /* 这一列脚下站多高（米，方块顶面）。引擎的站立判定问这里，
     不是问高度图，不然挖了坑人还站在坑口。 */
  World.prototype.groundAt = function (wx, wz) {
    if (!this.heightFn) return null;
    var gx = Math.floor(wx / UNIT), gz = Math.floor(wz / UNIT);
    var top = this.columnTop(gx, gz);
    if (top === null) return null;
    return (top + 1) * UNIT;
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
    var e = 1e-4;
    var ix0 = Math.floor((x - hw) / UNIT), ix1 = Math.floor((x + hw - e) / UNIT);
    var iz0 = Math.floor((z - hw) / UNIT), iz1 = Math.floor((z + hw - e) / UNIT);
    var iy0 = Math.floor(y / UNIT), iy1 = Math.floor((y + h - e) / UNIT);
    for (var ix = ix0; ix <= ix1; ix += 1) {
      for (var iz = iz0; iz <= iz1; iz += 1) {
        for (var iy = iy0; iy <= iy1; iy += 1) {
          if (this.solidAt(ix, iy, iz)) return true;
        }
      }
    }
    return false;
  };

  /* 脚底踩着的那个面（米）。只看脚底及以下，不往上找——
     往上找就等于"跳起来会被头顶的台面吸上去"，三米高的墙一跳就站上去了。
     一格台阶的抬脚由引擎在移动时做，不归这里。 */
  World.prototype.supportAt = function (x, z, y, hw) {
    var e = 1e-4;
    var ix0 = Math.floor((x - hw) / UNIT), ix1 = Math.floor((x + hw - e) / UNIT);
    var iz0 = Math.floor((z - hw) / UNIT), iz1 = Math.floor((z + hw - e) / UNIT);
    var top = Math.floor(y / UNIT);
    var reach = y + e;
    var best = null;
    for (var ix = ix0; ix <= ix1; ix += 1) {
      for (var iz = iz0; iz <= iz1; iz += 1) {
        /* 脚所在的那一格本身就是实心：人被挤进方块里面了（贴边、掉在半格上、
           抬脚抬早了一帧都会），这时往下找永远找不到"脚下的面"，
           结果是走不动、跳起来立刻撞头按回去，就是卡死。
           这种情况把人顶到这一格的顶面，一格以内才算，别从深处把人拽上来。 */
        if (this.solidAt(ix, top, iz)) {
          var up = (top + 1) * UNIT;
          if (up - y <= UNIT + e && (best === null || up > best)) best = up;
          continue;
        }
        for (var iy = top - 1; iy >= top - 24; iy -= 1) {
          if (!this.solidAt(ix, iy, iz)) continue;
          var surf = (iy + 1) * UNIT;
          if (surf <= reach && (best === null || surf > best)) best = surf;
          break;
        }
      }
    }
    return best;
  };

  /* ---- 射线拾取（DDA 走格子） ------------------------------------------ */

  /* 这一格挡不挡射线：玩家放的方块，或没被挖掉的地形。 */
  World.prototype.solidAt = function (gx, gy, gz) {
    if (this.cells.has(key(gx, gy, gz))) return true;
    return this.terrainSolid(gx, gy, gz);
  };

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
    if (this.solidAt(ix, iy, iz)) {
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
      if (this.solidAt(ix, iy, iz)) {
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
