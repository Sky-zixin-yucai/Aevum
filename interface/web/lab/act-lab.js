/* Aevum 行为智能训练观察台。
   相机、拖拽、缩放、投影、拾取全部走 interface/web/js/scene/scene-core.js 这套 3D 引擎层；
   本文件只加一条地形 pass：读 scene.getViewProjection()，把 dump 出来的
   “输入位置 × 训练步数 × 单维误差”画成带深度缓冲的真实 3D 网格。 */
(function () {
  "use strict";

  var STORE = window.ACT3D && window.ACT3D.datasets;
  var SERIES = (window.ACT_LAB && window.ACT_LAB.series) || [];
  var FULL_SCALE = 32768;

  var el = {
    stage: document.getElementById("stage"),
    terrain: document.getElementById("terrain"),
    curve: document.getElementById("curve"),
    inside: document.getElementById("inside"),
    tip: document.getElementById("tip"),
    axA: document.getElementById("ax-a"),
    axB: document.getElementById("ax-b"),
    axC: document.getElementById("ax-c"),
    axD: document.getElementById("ax-d"),
    ds: document.getElementById("ds"),
    cols: document.getElementById("cols"),
    height: document.getElementById("height"),
    grid: document.getElementById("grid"),
    footer: document.getElementById("footer"),
    stat: document.getElementById("stat")
  };

  if (!STORE) {
    el.stage.textContent = "缺少营造数据：先跑 lab-3d.ps1 生成 act-lab-3d.js";
    return;
  }

  var state = {
    view: "terrain",
    ds: "v256",
    cols: 64,
    height: 1,
    grid: false,
    built: null,
    hover: null
  };

  /* ---------- 颜色 ---------- */

  function hsl2rgb(h, s, l) {
    h = ((h % 1) + 1) % 1;
    var a = s * Math.min(l, 1 - l);
    function f(n) {
      var k = (n + h * 12) % 12;
      return l - a * Math.max(-1, Math.min(k - 3, 9 - k, 1));
    }
    return [f(0), f(8), f(4)];
  }

  // 0 = 冷蓝（误差低），1 = 红（误差高），中间青→绿→黄
  function heat(t) {
    t = Math.max(0, Math.min(1, t));
    return hsl2rgb(0.597 * (1 - t), 0.78, 0.5 + 0.08 * Math.sin(Math.PI * t));
  }

  /* ---------- 数据 → 网格 ---------- */

  function thinRows(samples, rowsMax) {
    var n = samples.length;
    if (n <= rowsMax) return samples.slice();
    var out = [];
    for (var i = 0; i < rowsMax; i += 1) {
      out.push(samples[Math.round((i * (n - 1)) / (rowsMax - 1))]);
    }
    return out;
  }

  function binned(ds, cols, rowsMax) {
    var dim = ds.dim;
    var rows = thinRows(ds.samples, rowsMax);
    var grid = [];
    var peak = 0;
    var sum = 0;
    var cnt = 0;
    rows.forEach(function (s) {
      var line = new Float32Array(cols);
      for (var c = 0; c < cols; c += 1) {
        var a = Math.floor((c * dim) / cols);
        var b = Math.max(a + 1, Math.floor(((c + 1) * dim) / cols));
        var acc = 0;
        var k = 0;
        for (var i = a; i < b && i < dim; i += 1) {
          acc += s.d[i];
          k += 1;
        }
        var v = k ? acc / k : 0;
        line[c] = v;
        if (v > peak) peak = v;
        sum += v;
        cnt += 1;
      }
      grid.push(line);
    });
    return {
      grid: grid,
      rows: rows.length,
      steps: rows.map(function (s) { return s.s; }),
      peak: peak || 1,
      ref: colorRef(grid, peak),
      mean: cnt ? sum / cnt : 0,
      dim: dim
    };
  }

  // 少数维度误差会高出十几倍，直接拿最大值归一，其余全被压成一片冷色。
  // 配色与高度都按 92 分位取值，峰值另外单独显示。
  function colorRef(grid, peak) {
    var vals = [];
    grid.forEach(function (line) {
      for (var i = 0; i < line.length; i += 1) vals.push(line[i]);
    });
    if (!vals.length) return peak;
    vals.sort(function (a, b) { return a - b; });
    var v = vals[Math.floor((vals.length - 1) * 0.92)];
    return v > 0 ? v : peak;
  }

  function smooth(grid) {
    var rows = grid.length;
    var cols = grid[0].length;
    var out = [];
    for (var r = 0; r < rows; r += 1) {
      var line = new Float32Array(cols);
      for (var c = 0; c < cols; c += 1) {
        var acc = 0;
        var k = 0;
        for (var dr = -1; dr <= 1; dr += 1) {
          var rr = Math.min(rows - 1, Math.max(0, r + dr));
          for (var dc = -1; dc <= 1; dc += 1) {
            var cc = Math.min(cols - 1, Math.max(0, c + dc));
            acc += grid[rr][cc];
            k += 1;
          }
        }
        line[c] = acc / k;
      }
      out.push(line);
    }
    return out;
  }

  var SPAN = 18;      // 世界单位：地形横纵各 18，引擎 grid 坐标乘 2 后约 ±4.5
  var BASE_Y = 0.14;  // 谷底离台面留一点缝，避免和底座穿插
  var RELIEF = 4.2;   // 满量程时的峰高

  function buildMesh(data) {
    var grid = data.grid;
    var rows = grid.length;
    var cols = grid[0].length;
    var peak = data.ref || data.peak;
    var scaleY = (state.height || 1) * RELIEF;

    var dx = SPAN / Math.max(1, cols - 1);
    var dz = SPAN / Math.max(1, rows - 1);

    function heightAt(r, c) {
      var rel = Math.pow(Math.min(1, grid[r][c] / peak), 0.85);
      return BASE_Y + rel * scaleY;
    }

    var vCount = rows * cols;
    var pos = new Float32Array(vCount * 3);
    var nor = new Float32Array(vCount * 3);
    var col = new Float32Array(vCount * 3);
    var i, r, c;

    for (r = 0; r < rows; r += 1) {
      var z = (0.5 - r / Math.max(1, rows - 1)) * SPAN;
      for (c = 0; c < cols; c += 1) {
        i = r * cols + c;
        var x = (c / Math.max(1, cols - 1) - 0.5) * SPAN;
        var y = heightAt(r, c);
        pos[i * 3] = x;
        pos[i * 3 + 1] = y;
        pos[i * 3 + 2] = z;

        var hl = heightAt(r, Math.max(0, c - 1));
        var hr = heightAt(r, Math.min(cols - 1, c + 1));
        var hd = heightAt(Math.min(rows - 1, r + 1), c);
        var hu = heightAt(Math.max(0, r - 1), c);
        var nx = (hl - hr) / (2 * dx);
        var nz = (hd - hu) / (2 * dz);
        var len = Math.sqrt(nx * nx + 1 + nz * nz) || 1;
        nor[i * 3] = nx / len;
        nor[i * 3 + 1] = 1 / len;
        nor[i * 3 + 2] = nz / len;

        var rgb = heat(Math.min(1, grid[r][c] / peak));
        col[i * 3] = rgb[0];
        col[i * 3 + 1] = rgb[1];
        col[i * 3 + 2] = rgb[2];
      }
    }

    // 台面：一块深色底板，给地形一个落座面，避免边缘悬空
    var baseStart = vCount;
    var base = [
      -SPAN / 2, -0.01, SPAN / 2,
      SPAN / 2, -0.01, SPAN / 2,
      SPAN / 2, -0.01, -SPAN / 2,
      -SPAN / 2, -0.01, -SPAN / 2
    ];
    var allPos = new Float32Array((vCount + 4) * 3);
    var allNor = new Float32Array((vCount + 4) * 3);
    var allCol = new Float32Array((vCount + 4) * 3);
    allPos.set(pos);
    allNor.set(nor);
    allCol.set(col);
    for (i = 0; i < 4; i += 1) {
      var o = (baseStart + i) * 3;
      allPos[o] = base[i * 3];
      allPos[o + 1] = base[i * 3 + 1];
      allPos[o + 2] = base[i * 3 + 2];
      allNor[o] = 0;
      allNor[o + 1] = 1;
      allNor[o + 2] = 0;
      allCol[o] = 0.07;
      allCol[o + 1] = 0.09;
      allCol[o + 2] = 0.115;
    }

    var tris = [];
    for (r = 0; r < rows - 1; r += 1) {
      for (c = 0; c < cols - 1; c += 1) {
        var a = r * cols + c;
        var b = a + 1;
        var d = a + cols;
        var e = d + 1;
        tris.push(a, d, b, b, d, e);
      }
    }
    tris.push(baseStart, baseStart + 2, baseStart + 1, baseStart, baseStart + 3, baseStart + 2);

    // 网格线：把地形顶点复制一份抬 0.02，避免和面 z-fighting
    var lineVerts = [];
    var lineIdx = [];
    var lc = 0;
    for (r = 0; r < rows; r += 1) {
      for (c = 0; c < cols; c += 1) {
        i = r * cols + c;
        lineVerts.push(pos[i * 3], pos[i * 3 + 1] + 0.02, pos[i * 3 + 2]);
        lc += 1;
      }
    }
    for (r = 0; r < rows; r += 1) {
      for (c = 0; c < cols - 1; c += 1) {
        lineIdx.push(r * cols + c, r * cols + c + 1);
      }
    }
    for (c = 0; c < cols; c += 1) {
      for (r = 0; r < rows - 1; r += 1) {
        lineIdx.push(r * cols + c, (r + 1) * cols + c);
      }
    }

    return {
      pos: allPos,
      nor: allNor,
      col: allCol,
      tri: new Uint16Array(tris),
      linePos: new Float32Array(lineVerts),
      lineIdx: new Uint16Array(lineIdx),
      lineCount: lc,
      meta: {
        rows: rows,
        cols: cols,
        steps: data.steps,
        dim: data.dim,
        peak: data.peak,
        ref: data.ref,
        mean: data.mean,
        binWidth: data.dim / cols
      }
    };
  }

  /* ---------- WebGL 地形 pass ---------- */

  var VS = [
    "attribute vec3 aPos;",
    "attribute vec3 aNor;",
    "attribute vec3 aCol;",
    "uniform mat4 uVP;",
    "varying vec3 vNor;",
    "varying vec3 vCol;",
    "varying vec3 vPos;",
    "void main() {",
    "  vNor = aNor;",
    "  vCol = aCol;",
    "  vPos = aPos;",
    "  gl_Position = uVP * vec4(aPos, 1.0);",
    "}"
  ].join("\n");

  var FS = [
    "precision highp float;",
    "uniform vec3 uCam;",
    "varying vec3 vNor;",
    "varying vec3 vCol;",
    "varying vec3 vPos;",
    "void main() {",
    "  vec3 n = normalize(vNor);",
    "  vec3 key = normalize(vec3(0.42, 0.86, 0.30));",
    "  vec3 fill = normalize(vec3(-0.55, 0.28, -0.60));",
    "  float d = max(dot(n, key), 0.0);",
    "  float f = max(dot(n, fill), 0.0);",
    "  vec3 v = normalize(uCam - vPos);",
    "  float rim = pow(1.0 - max(dot(n, v), 0.0), 3.0);",
    "  vec3 c = vCol * (0.34 + 0.80 * d + 0.20 * f);",
    "  c += rim * vec3(0.30, 0.48, 0.72) * 0.32;",
    "  gl_FragColor = vec4(c, 1.0);",
    "}"
  ].join("\n");

  function compile(gl, type, src) {
    var sh = gl.createShader(type);
    gl.shaderSource(sh, src);
    gl.compileShader(sh);
    if (!gl.getShaderParameter(sh, gl.COMPILE_STATUS)) {
      throw new Error("shader: " + gl.getShaderInfoLog(sh));
    }
    return sh;
  }

  var pass = null;

  function initPass(canvas) {
    var gl = canvas.getContext("webgl", { antialias: true, alpha: true, premultipliedAlpha: false });
    if (!gl) {
      el.stage.insertAdjacentHTML("beforeend", '<div class="axis" style="left:50%;top:50%">当前浏览器没有 WebGL</div>');
      return null;
    }
    var prog = gl.createProgram();
    gl.attachShader(prog, compile(gl, gl.VERTEX_SHADER, VS));
    gl.attachShader(prog, compile(gl, gl.FRAGMENT_SHADER, FS));
    gl.linkProgram(prog);
    if (!gl.getProgramParameter(prog, gl.LINK_STATUS)) {
      throw new Error("link: " + gl.getProgramInfoLog(prog));
    }
    var loc = {
      aPos: gl.getAttribLocation(prog, "aPos"),
      aNor: gl.getAttribLocation(prog, "aNor"),
      aCol: gl.getAttribLocation(prog, "aCol"),
      uVP: gl.getUniformLocation(prog, "uVP"),
      uCam: gl.getUniformLocation(prog, "uCam")
    };
    gl.enable(gl.DEPTH_TEST);
    gl.depthFunc(gl.LEQUAL);
    gl.disable(gl.CULL_FACE);

    return {
      gl: gl,
      prog: prog,
      loc: loc,
      triVbo: null,
      triIbo: null,
      triCount: 0,
      lineVbo: null,
      lineIbo: null,
      lineCount: 0
    };
  }

  function uploadMesh(mesh) {
    var gl = pass.gl;
    if (!pass.triVbo) {
      pass.triVbo = gl.createBuffer();
      pass.triIbo = gl.createBuffer();
      pass.lineVbo = gl.createBuffer();
      pass.lineIbo = gl.createBuffer();
    }

    var vcount = mesh.pos.length / 3;
    var interleaved = new Float32Array(vcount * 9);
    for (var i = 0; i < vcount; i += 1) {
      interleaved[i * 9] = mesh.pos[i * 3];
      interleaved[i * 9 + 1] = mesh.pos[i * 3 + 1];
      interleaved[i * 9 + 2] = mesh.pos[i * 3 + 2];
      interleaved[i * 9 + 3] = mesh.nor[i * 3];
      interleaved[i * 9 + 4] = mesh.nor[i * 3 + 1];
      interleaved[i * 9 + 5] = mesh.nor[i * 3 + 2];
      interleaved[i * 9 + 6] = mesh.col[i * 3];
      interleaved[i * 9 + 7] = mesh.col[i * 3 + 1];
      interleaved[i * 9 + 8] = mesh.col[i * 3 + 2];
    }
    gl.bindBuffer(gl.ARRAY_BUFFER, pass.triVbo);
    gl.bufferData(gl.ARRAY_BUFFER, interleaved, gl.STATIC_DRAW);
    gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, pass.triIbo);
    gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, mesh.tri, gl.STATIC_DRAW);
    pass.triCount = mesh.tri.length;

    var lineCount = mesh.linePos.length / 3;
    var lineBuf = new Float32Array(lineCount * 9);
    for (i = 0; i < lineCount; i += 1) {
      lineBuf[i * 9] = mesh.linePos[i * 3];
      lineBuf[i * 9 + 1] = mesh.linePos[i * 3 + 1];
      lineBuf[i * 9 + 2] = mesh.linePos[i * 3 + 2];
      lineBuf[i * 9 + 3] = 0;
      lineBuf[i * 9 + 4] = 1;
      lineBuf[i * 9 + 5] = 0;
      lineBuf[i * 9 + 6] = 0.55;
      lineBuf[i * 9 + 7] = 0.68;
      lineBuf[i * 9 + 8] = 0.85;
    }
    gl.bindBuffer(gl.ARRAY_BUFFER, pass.lineVbo);
    gl.bufferData(gl.ARRAY_BUFFER, lineBuf, gl.STATIC_DRAW);
    gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, pass.lineIbo);
    gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, mesh.lineIdx, gl.STATIC_DRAW);
    pass.lineCount = mesh.lineIdx.length;
  }

  function bindAttribs(vbo) {
    var gl = pass.gl;
    gl.bindBuffer(gl.ARRAY_BUFFER, vbo);
    gl.enableVertexAttribArray(pass.loc.aPos);
    gl.vertexAttribPointer(pass.loc.aPos, 3, gl.FLOAT, false, 36, 0);
    gl.enableVertexAttribArray(pass.loc.aNor);
    gl.vertexAttribPointer(pass.loc.aNor, 3, gl.FLOAT, false, 36, 12);
    gl.enableVertexAttribArray(pass.loc.aCol);
    gl.vertexAttribPointer(pass.loc.aCol, 3, gl.FLOAT, false, 36, 24);
  }

  function drawTerrain(vp, camPos, canvas) {
    if (!pass) return;
    var gl = pass.gl;
    if (canvas.width < 2 || canvas.height < 2) return;

    gl.viewport(0, 0, canvas.width, canvas.height);
    gl.clearColor(0, 0, 0, 0);
    gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);
    if (!pass.triCount) return;

    gl.useProgram(pass.prog);
    gl.uniformMatrix4fv(pass.loc.uVP, false, vp);
    gl.uniform3f(pass.loc.uCam, camPos[0], camPos[1], camPos[2]);

    bindAttribs(pass.triVbo);
    gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, pass.triIbo);
    gl.drawElements(gl.TRIANGLES, pass.triCount, gl.UNSIGNED_SHORT, 0);

    if (state.grid && pass.lineCount) {
      gl.depthMask(false);
      gl.enable(gl.BLEND);
      gl.blendFunc(gl.SRC_ALPHA, gl.ONE_MINUS_SRC_ALPHA);
      bindAttribs(pass.lineVbo);
      gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, pass.lineIbo);
      gl.drawElements(gl.LINES, pass.lineCount, gl.UNSIGNED_SHORT, 0);
      gl.disable(gl.BLEND);
      gl.depthMask(true);
    }
  }

  /* ---------- 曲线视图 ---------- */

  function drawCurve() {
    var canvas = el.curve;
    var dpr = Math.min(window.devicePixelRatio || 1, 2);
    var w = canvas.clientWidth;
    var h = canvas.clientHeight;
    if (!w || !h) return;
    canvas.width = Math.round(w * dpr);
    canvas.height = Math.round(h * dpr);
    var g = canvas.getContext("2d");
    g.setTransform(dpr, 0, 0, dpr, 0, 0);
    g.clearRect(0, 0, w, h);

    var pad = { l: 56, r: 22, t: 22, b: 38 };
    var iw = w - pad.l - pad.r;
    var ih = h - pad.t - pad.b;
    if (iw <= 10 || ih <= 10) return;

    var maxS = 1;
    var maxV = 1;
    SERIES.forEach(function (s) {
      s.points.forEach(function (p) {
        if (p.s > maxS) maxS = p.s;
        maxV = Math.max(maxV, (p.tr / FULL_SCALE) * 100, (p.te / FULL_SCALE) * 100);
      });
    });
    // 各维度量级差到两个数量级，线性轴会把小维度压成一条贴底的直线，所以纵轴取对数。
    var bottomExp = -1;
    var topExp = Math.max(2, Math.ceil(Math.log10(Math.max(maxV, 10))));

    function X(s) { return pad.l + (s / maxS) * iw; }
    function Y(v) {
      var lv = Math.log10(Math.max(v, 0.1));
      return pad.t + ih - ((lv - bottomExp) / (topExp - bottomExp)) * ih;
    }

    g.font = '11px ui-monospace, "Cascadia Mono", monospace';
    g.lineWidth = 1;
    for (var k = 0; k <= topExp - bottomExp; k += 1) {
      var v = Math.pow(10, bottomExp + k);
      var y = Y(v);
      g.strokeStyle = "#1a2431";
      g.beginPath();
      g.moveTo(pad.l, y);
      g.lineTo(pad.l + iw, y);
      g.stroke();
      g.fillStyle = "#6f7f94";
      g.textAlign = "right";
      g.textBaseline = "middle";
      var label = v >= 1e6 ? (v / 1e6) + "M%" : v >= 1000 ? (v / 1000) + "k%" : v + "%";
      g.fillText(label, pad.l - 8, y);
    }
    var ticks = 5;
    for (k = 0; k <= ticks; k += 1) {
      var s = (maxS / ticks) * k;
      var x = X(s);
      g.strokeStyle = "#151d28";
      g.beginPath();
      g.moveTo(x, pad.t);
      g.lineTo(x, pad.t + ih);
      g.stroke();
      g.fillStyle = "#6f7f94";
      g.textAlign = "center";
      g.textBaseline = "top";
      g.fillText(s >= 1000 ? (s / 1000).toFixed(0) + "k" : String(s), x, pad.t + ih + 8);
    }

    SERIES.forEach(function (s) {
      if (!s.points.length) return;
      g.strokeStyle = s.color;
      g.lineWidth = 1.6;
      g.setLineDash([]);
      g.beginPath();
      var pen = false;
      s.points.forEach(function (p) {
        var v = (p.tr / FULL_SCALE) * 100;
        // 训练误差为负说明这一拍发散，对数轴没有意义，断开而不是压到底边
        if (!(v > 0)) { pen = false; return; }
        var x = X(p.s);
        var y = Y(v);
        if (!pen) { g.moveTo(x, y); pen = true; } else g.lineTo(x, y);
      });
      g.stroke();

      g.setLineDash([4, 3]);
      g.lineWidth = 1.2;
      g.globalAlpha = 0.85;
      g.beginPath();
      pen = false;
      s.points.forEach(function (p) {
        var v = (p.te / FULL_SCALE) * 100;
        if (!(v > 0)) { pen = false; return; }
        var x = X(p.s);
        var y = Y(v);
        if (!pen) { g.moveTo(x, y); pen = true; } else g.lineTo(x, y);
      });
      g.stroke();
      g.globalAlpha = 1;
      g.setLineDash([]);
    });

    g.fillStyle = "#6f7f94";
    g.textAlign = "center";
    g.textBaseline = "top";
    g.fillText("训练步数", pad.l + iw / 2, pad.t + ih + 20);
  }

  /* ---------- 轴标签 ---------- */

  function placeLabel(node, point) {
    if (!scene) return;
    var p = scene.project(point);
    if (!p) {
      node.style.display = "none";
      return;
    }
    node.style.display = "";
    node.style.left = p.x + "px";
    node.style.top = p.y + "px";
  }

  function updateLabels() {
    if (state.view !== "terrain" || !scene) return;
    var half = SPAN / 2;
    placeLabel(el.axA, [-half, 0.1, half + 1.3]);
    placeLabel(el.axB, [half, 0.1, half + 1.3]);
    placeLabel(el.axC, [-half - 1.5, 0.1, half]);
    placeLabel(el.axD, [-half - 1.5, 0.1, -half]);
  }

  /* ---------- 场景 ---------- */

  var scene = null;
  var canvas = el.terrain;

  function makeTerrain() {
    var ds = STORE[state.ds];
    if (!ds) return;
    if (state.cols > ds.dim) state.cols = ds.dim;
    var binnedData = binned(ds, state.cols, 90);
    binnedData.grid = smooth(smooth(binnedData.grid));
    var mesh = buildMesh(binnedData);
    state.built = mesh.meta;
    pass && uploadMesh(mesh);
    if (el.cols.value !== String(state.cols)) el.cols.value = String(state.cols);
    el.stat.textContent =
      state.ds + " · " + ds.dim + " 维 · " + mesh.meta.rows + " 个时刻（每 " +
      Math.max(1, Math.round(20000 / Math.max(1, ds.samples.length))) * 100 + " 步）· 峰值 " +
      (mesh.meta.peak / FULL_SCALE * 100).toFixed(0) + "% · 均值 " +
      (mesh.meta.mean / FULL_SCALE * 100).toFixed(1) + "%";
    renderFooter();
    updateLabels();
    render();
  }

  function renderFooter() {
    if (state.view === "curve") {
      var html = "";
      SERIES.forEach(function (s) {
        html += '<span class="chip"><span class="swatch" style="background:' + s.color + '"></span>' +
          s.name + " · " + s.points.length + " 点</span>";
      });
      html += '<span style="color:#5d6b7e">实线 = 训练流 · 虚线 = 测试流 · 纵轴为对数刻度 · 负误差（发散）断开不画</span>';
      el.footer.innerHTML = html;
      return;
    }
    var peak = state.built ? state.built.peak : 0;
    var ref = state.built ? state.built.ref : 0;
    el.footer.innerHTML =
      '<span class="legend"><span>0</span><span class="grad"></span>' +
      '<span>色标上限 ' + (ref / FULL_SCALE * 100).toFixed(0) + '%（92 分位）· 峰值 ' +
      (peak / FULL_SCALE * 100).toFixed(0) + '%（32768 满量程）</span></span>' +
      '<span style="color:#5d6b7e">数据来自 fit_real --dump；每一格是这一列区间内的平均绝对误差</span>';
  }

  function render() {
    if (state.view !== "terrain" || !scene || !pass) return;
    var dpr = Math.min(window.devicePixelRatio || 1, 2);
    var w = canvas.clientWidth;
    var h = canvas.clientHeight;
    if (!w || !h) return;
    if (canvas.width !== Math.round(w * dpr) || canvas.height !== Math.round(h * dpr)) {
      canvas.width = Math.round(w * dpr);
      canvas.height = Math.round(h * dpr);
    }
    drawTerrain(scene.getViewProjection(), scene.camera.position, canvas);
  }

  function setView(name) {
    state.view = name;
    document.querySelectorAll(".tab").forEach(function (b) {
      b.setAttribute("aria-selected", String(b.dataset.view === name));
    });
    var isTerrain = name === "terrain";
    document.getElementById("stage-terrain").classList.toggle("is-hidden", !isTerrain);
    el.curve.style.display = isTerrain ? "none" : "block";
    if (isTerrain) {
      render();
      updateLabels();
    } else {
      drawCurve();
      var total = 0;
      SERIES.forEach(function (s) { total += s.points.length; });
      el.stat.textContent = SERIES.length + " 组维度 · 共 " + total + " 个采样点";
    }
    renderFooter();
  }

  /* ---------- 悬停 ---------- */

  function describe(clientX, clientY) {
    if (!scene || !state.built) return null;
    var point = scene.screenRay(clientX, clientY);
    if (!point) return null;
    var meta = state.built;
    var x = point[0];
    var z = point[2];
    if (Math.abs(x) > SPAN / 2 || Math.abs(z) > SPAN / 2) return null;
    var c = Math.round((x / SPAN + 0.5) * (meta.cols - 1));
    var r = Math.round((0.5 - z / SPAN) * (meta.rows - 1));
    if (c < 0 || c >= meta.cols || r < 0 || r >= meta.rows) return null;
    var ds = STORE[state.ds];
    var dim = ds.dim;
    var a = Math.floor((c * dim) / meta.cols);
    var b = Math.min(dim - 1, Math.max(a, Math.floor(((c + 1) * dim) / meta.cols) - 1));
    return {
      col: c,
      row: r,
      a: a,
      b: b,
      step: meta.steps[r],
      value: 0
    };
  }

  function bindHover() {
    el.stage.addEventListener("pointermove", function (event) {
      if (state.view !== "terrain" || !scene) return;
      var hit = describe(event.clientX, event.clientY);
      if (!hit) {
        el.tip.style.display = "none";
        return;
      }
      var meta = state.built;
      var rect = el.stage.getBoundingClientRect();
      el.tip.style.display = "block";
      el.tip.style.left = Math.min(rect.width - 190, event.clientX - rect.left + 14) + "px";
      el.tip.style.top = Math.max(8, event.clientY - rect.top - 46) + "px";
      el.tip.textContent =
        "位置 " + hit.a + " – " + hit.b + "\n" +
        "步数 " + hit.step + "\n" +
        "列 " + hit.col + " / " + meta.cols + " · 行 " + hit.row + " / " + meta.rows;
    });
    el.stage.addEventListener("pointerleave", function () {
      el.tip.style.display = "none";
    });
  }

  /* ---------- 启动 ---------- */

  function fillDatasets() {
    Object.keys(STORE).forEach(function (key) {
      var ds = STORE[key];
      var opt = document.createElement("option");
      opt.value = key;
      opt.textContent = (ds.label || key) + " · " + ds.dim + " 维 · " + ds.samples.length + " 时刻";
      el.ds.appendChild(opt);
    });
  }

  function bindControls() {
    document.querySelectorAll(".tab").forEach(function (btn) {
      btn.addEventListener("click", function () { setView(btn.dataset.view); });
    });
    el.ds.addEventListener("change", function () {
      state.ds = el.ds.value;
      var ds = STORE[state.ds];
      state.cols = Math.min(64, ds.dim);
      makeTerrain();
    });
    el.cols.addEventListener("change", function () {
      var ds = STORE[state.ds];
      var v = parseInt(el.cols.value, 10) || 32;
      state.cols = Math.max(8, Math.min(ds.dim, v));
      makeTerrain();
    });
    el.height.addEventListener("change", function () {
      state.height = Math.max(0.2, Math.min(4, parseFloat(el.height.value) || 1));
      makeTerrain();
    });
    el.grid.addEventListener("change", function () {
      state.grid = el.grid.checked;
      render();
    });
    window.addEventListener("resize", function () {
      if (state.view === "curve") drawCurve();
      else render();
    });
    bindHover();
  }

  function boot() {
    fillDatasets();

    var params = new URLSearchParams(location.search);
    state.ds = params.get("ds") && STORE[params.get("ds")] ? params.get("ds") : Object.keys(STORE)[0];
    el.ds.value = state.ds;
    state.cols = Math.min(64, STORE[state.ds].dim);
    el.cols.value = String(state.cols);

    pass = initPass(canvas);

    scene = AEVUM.scene.create({
      mount: el.inside,
      nodes: [],
      slots: [],
      ground: false,
      nodeLabels: false,
      nodePick: false
    });
    scene.mount();
    var cam = scene.camera;
    cam.target = [0, 2.0, 0];
    cam.distance = 27;
    cam.rotationX = 0.72;
    cam.rotationY = 0.34;
    cam.minDistance = 9;
    cam.maxDistance = 56;
    cam.update(0);

    scene.onFrame(function () {
      render();
      updateLabels();
    });

    bindControls();
    makeTerrain();

    if (params.get("view") === "curve") setView("curve");
    if (params.get("grid") === "1") {
      el.grid.checked = true;
      state.grid = true;
    }
  }

  if (window.AEVUM && window.AEVUM.scene) {
    boot();
  } else {
    el.stage.textContent =
      "3D 场景层没有装载成功 · " +
      (window.AEVUM ? (window.AEVUM.math ? "math 就绪" : "math 缺失") : "AEVUM 缺失") +
      " · " + (window.World3DEngine ? "pipeline 就绪" : "pipeline 缺失") +
      " · " + (window.AEVUM && window.AEVUM.scene ? "scene 就绪" : "scene 缺失") +
      (window.__fail && window.__fail.length ? " · 加载失败：" + window.__fail.join(" ") : "");
  }
})();
