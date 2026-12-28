/* services/render/sdk.js —— 渲染引擎的对外接口
 *
 * UMD：浏览器 script、CommonJS、打包器三处都能吃。对外只出四个东西：
 * mount / Viewer / setEngineBase / version。
 *
 *   浏览器： <script src=".../services/render/sdk.js"> → globalThis.AevumRender
 *   ESM：    import { mount, setEngineBase } from ".../services/render/sdk.esm.js"
 *   CJS：    const { mount } = require(".../services/render/sdk.js")
 *
 * 调用方给"容器 + 模型 URL"，拿到 Viewer；引擎脚本的加载顺序、相机、帧循环、
 * resize 与 DPR 全在内部。渲染发生在调用方的浏览器里，本层没有服务端进程。
 *
 * 为什么要有这一层：引擎脚本是 IIFE 挂 globalThis.AEVUM 的，谁想用谁得先知道
 * 加载顺序、场景对象该提供哪些方法（getViewProjection / camera / onFrame）。
 * 那些是内部约定，不该让外部调用方学。这里把它们收进一个 Viewer。
 */
(function (root, factory) {
  "use strict";
  var api = factory(root);
  if (typeof module === "object" && module.exports) module.exports = api;
  if (typeof define === "function" && define.amd) define([], function () { return api; });
  root.AevumRender = api;
})(typeof globalThis !== "undefined" ? globalThis : this, function (global) {
  "use strict";

  var NS = {};
  NS.version = "0.1.0";

  /* 每个 kind 的引擎脚本顺序，与 interface/web/desktop.html 里的装载顺序一致。 */
  var CHAIN = {
    vrm: [
      "math/math.js",
      "formats/gltf/glb.js",
      "formats/gltf/gltf-accessor.js",
      "formats/vrm/vrm.js",
      "render/procedural/procedural-animation.js",
      "render/vrm/vrm-renderer.js"
    ],
    pmx: [
      "math/math.js",
      "formats/pmx/pmx.js",
      "formats/texture/tga.js",
      "render/procedural/procedural-animation.js",
      "render/pmx/webgl-renderer.js"
    ]
  };

  var ENGINE = null;

  /* 走 script 标签时能自动推；走 ESM / CJS / 打包器时没有 currentScript，
   * 必须显式给——要么 opts.engineBase，要么调这个一次。 */
  NS.setEngineBase = function (url) {
    ENGINE = url ? String(url).replace(/\/*$/, "/") : null;
    return NS;
  };

  /* sdk.js 自己在 .../services/render/ 下，引擎在仓库根的 engine/。 */
  function engineBase(explicit) {
    if (explicit) return String(explicit).replace(/\/*$/, "/");
    if (ENGINE) return ENGINE;
    var el = (typeof document !== "undefined") && document.currentScript;
    if (el && el.src) {
      var u = new URL(el.src, global.location.href);
      var parts = u.pathname.split("/");
      parts.splice(-3, 3);            /* 去掉 services/render/sdk.js */
      ENGINE = u.origin + parts.join("/") + "/engine/";
      return ENGINE;
    }
    return "/engine/";
  }

  var scriptCache = Object.create(null);

  function loadScript(url) {
    if (scriptCache[url]) return scriptCache[url];
    var p = new Promise(function (resolve, reject) {
      var el = document.createElement("script");
      el.src = url;
      el.async = false;
      el.onload = function () { resolve(url); };
      el.onerror = function () {
        delete scriptCache[url];
        reject(new Error("引擎脚本加载失败：" + url));
      };
      (document.head || document.documentElement).appendChild(el);
    });
    scriptCache[url] = p;
    return p;
  }

  function loadChain(list, base) {
    return list.reduce(function (p, rel) {
      return p.then(function () { return loadScript(base + rel); });
    }, Promise.resolve());
  }

  function lerpAngle(from, to, alpha) {
    var d = (to - from + Math.PI) % (Math.PI * 2);
    if (d < 0) d += Math.PI * 2;
    d -= Math.PI;
    return from + d * alpha;
  }

  /* ---------------------------------------------------------------- Viewer */

  function Viewer(host, opts) {
    opts = opts || {};
    this.host = host;
    this.opts = opts;
    this.kind = opts.kind || "vrm";
    this.modelUrl = opts.model || "";
    this.height = Number(opts.height) || 1.75;
    this.lighting = Object.assign({
      direction: [0.35, 0.85, 0.42],
      color: [0.78, 0.74, 0.66],
      ambient: [0.22, 0.24, 0.3],
      rim: [0.55, 0.78, 1],
      rimStrength: 0.2,
      specular: 0.08
    }, opts.lighting || {});
    this.clearColor = opts.background || [0, 0, 0, 0];
    this.camera = {
      position: (opts.camera && opts.camera.position) || [2.2, 1.55, 3.4],
      target: (opts.camera && opts.camera.target) || [0, 0.85, 0],
      fov: (opts.camera && opts.camera.fov) || 45 * Math.PI / 180,
      near: 0.05,
      far: 100
    };
    this.listeners = { frame: [], ready: [], error: [] };
    this.state = {
      status: "idle", title: "", motion: "idle",
      position: [0, 0, 0]
    };

    this.renderer = null;
    this.model = null;
    this.math = null;
    this.bindings = null;
    this.scale = 1;
    this.center = [0, 0, 0];

    this.canvas = null;
    this.observing = false;
    this.raf = 0;
    this.alive = false;

    this.position = [0, 0, 0];
    this.yaw = Number(opts.yaw) || 0;
    this.baseYaw = this.yaw;
    this.target = null;
    this.runMode = false;
    this.speed = Number(opts.speed) || 1.8;
    this.runSpeed = Number(opts.runSpeed) || 3.2;
    this.runDistance = Number(opts.runDistance) || 5;

    this.pendingSnapshot = null;
  }

  Viewer.prototype.on = function (name, fn) {
    (this.listeners[name] || (this.listeners[name] = [])).push(fn);
    return this;
  };

  Viewer.prototype.off = function (name, fn) {
    var list = this.listeners[name];
    if (!list) return this;
    this.listeners[name] = list.filter(function (f) { return f !== fn; });
    return this;
  };

  Viewer.prototype.emit = function (name, payload) {
    var list = this.listeners[name] || [];
    for (var i = 0; i < list.length; i++) {
      try { list[i](payload, this); } catch (e) {
        if (global.console) console.warn("AevumRender: 监听器出错", name, e);
      }
    }
    return this;
  };

  Viewer.prototype.mount = function () {
    var self = this;
    if (!this.host) return Promise.reject(new Error("mount 需要一个容器元素"));
    if (!CHAIN[this.kind]) {
      return Promise.reject(new Error("不支持的 kind：" + this.kind +
        "（已接 " + Object.keys(CHAIN).join(" / ") + "）"));
    }
    if (!this.modelUrl) return Promise.reject(new Error("缺少 model：要给模型 URL"));

    var base = engineBase(this.opts.engineBase);

    if (getComputedStyle(this.host).position === "static") {
      this.host.style.position = "relative";
    }
    if (this.host.clientHeight < 10) this.host.style.height = "480px";
    if (this.host.clientWidth < 10) this.host.style.width = "100%";

    var canvas = document.createElement("canvas");
    canvas.style.cssText = "position:absolute;inset:0;width:100%;height:100%;display:block";
    canvas.setAttribute("aria-hidden", "true");
    this.canvas = canvas;
    this.host.appendChild(canvas);

    this.state.status = "loading";
    this.emit("status", this.state);

    return loadChain(CHAIN[this.kind], base)
      .then(function () {
        var A = global.AEVUM;
        if (!A || !A.render || !A.math) throw new Error("引擎已加载但没挂出 AEVUM.render / AEVUM.math");
        self.math = A.math;

        if (self.kind !== "vrm") {
          throw new Error("kind=" + self.kind + " 的渲染器还没接进这一层：PMX 的贴图要靠外部 URL，" +
                          "接口留在 Viewer.loadModel 里，见 services/render/README.md");
        }
        if (!A.render.VRMRenderer) throw new Error("缺 VRMRenderer");
        if (!A.formats || !A.formats.parseVRM) throw new Error("缺 parseVRM");

        self.renderer = new A.render.VRMRenderer(canvas, {
          context: { alpha: true, antialias: true },
          clearColor: self.clearColor
        });

        return fetch(self.modelUrl).then(function (r) {
          if (!r.ok) throw new Error("模型加载失败 " + r.status + " · " + self.modelUrl);
          return r.arrayBuffer();
        });
      })
      .then(function (buf) {
        return self.loadParsed(global.AEVUM.formats.parseVRM(buf));
      })
      .then(function () {
        self.alive = true;
        self.loop();
        self.observe();
        return self;
      })
      .catch(function (err) {
        self.state.status = "error";
        self.state.error = err;
        if (canvas) canvas.style.opacity = "0.25";
        self.emit("error", err);
        throw err;
      });
  };

  /* 把解析好的模型装进渲染器，算好"站在地面上、身高 = height"的变换参数。 */
  Viewer.prototype.loadParsed = function (parsed) {
    var self = this;
    return Promise.resolve(this.renderer.loadVRM(parsed)).then(function () {
      var b = self.renderer.bounds;
      var h = b.max[1] - b.min[1];
      if (!h || !isFinite(h)) h = 1;
      self.scale = self.height / h;
      self.center = [(b.min[0] + b.max[0]) / 2, b.min[1], (b.min[2] + b.max[2]) / 2];
      var anim = global.AEVUM.render.ProceduralAnimation;
      if (anim && anim.detectVRMBones) self.bindings = anim.detectVRMBones(parsed);
      self.model = parsed;
      self.state.status = "ready";
      self.state.title = (parsed.meta && parsed.meta.title) || "";
      self.emit("ready", self);
      return self;
    });
  };

  Viewer.prototype.frame = function (t, dt) {
    if (!this.renderer || !this.model || !this.math) return;
    var math = this.math;
    var step = Math.max(dt, 0.001);

    var moving = false;
    if (this.target) {
      var dx = this.target[0] - this.position[0];
      var dz = this.target[1] - this.position[2];
      var dist = Math.sqrt(dx * dx + dz * dz);
      if (dist > 0.01) {
        var adv = Math.min(dist, (this.runMode ? this.runSpeed : this.speed) * step);
        this.position[0] += dx / dist * adv;
        this.position[2] += dz / dist * adv;
        this.yaw = lerpAngle(this.yaw, this.baseYaw + Math.atan2(dx, dz), 1 - Math.exp(-step * 7));
        moving = true;
      } else {
        this.position[0] = this.target[0];
        this.position[2] = this.target[1];
        this.target = null;
        this.runMode = false;
      }
    } else {
      this.yaw = lerpAngle(this.yaw, this.baseYaw, 1 - Math.exp(-step * 3));
    }

    this.state.position[0] = this.position[0];
    this.state.position[1] = this.position[1];
    this.state.position[2] = this.position[2];
    this.state.motion = moving ? (this.runMode ? "run" : "walk") : "idle";

    var k = this.scale;
    var c = Math.cos(this.yaw);
    var s = Math.sin(this.yaw);
    var ctr = this.center;
    var m = math.M4.create();
    m[0] = c * k; m[1] = 0; m[2] = -s * k; m[3] = 0;
    m[4] = 0; m[5] = k; m[6] = 0; m[7] = 0;
    m[8] = s * k; m[9] = 0; m[10] = c * k; m[11] = 0;
    m[12] = this.position[0] - (c * k * ctr[0] + s * k * ctr[2]);
    m[13] = this.position[1] - k * ctr[1];
    m[14] = this.position[2] - (-s * k * ctr[0] + c * k * ctr[2]);
    m[15] = 1;

    var w = this.canvas.clientWidth || 1;
    var hgt = this.canvas.clientHeight || 1;
    var proj = math.M4.create();
    var view = math.M4.create();
    var vp = math.M4.create();
    math.M4.perspective(proj, this.camera.fov, w / hgt, this.camera.near, this.camera.far);
    math.M4.lookAt(view, this.camera.position, this.camera.target, [0, 1, 0]);
    math.M4.mult(vp, view, proj);   /* 与 VRMRenderer 内部同序：它写的是 mult(view, projection) */

    var A = global.AEVUM;
    var anim = A.render.ProceduralAnimation;
    var pose = (anim && anim.makeVRMPose)
      ? anim.makeVRMPose(this.model, t, { state: this.state.motion, bindings: this.bindings })
      : A.render.makeVRMIdlePose(this.model, t);

    this.renderer.render(t, pose, null, {
      viewProjection: vp,
      modelMatrix: m,
      cameraPosition: this.camera.position,
      lighting: this.lighting,
      clearColor: this.clearColor
    });

    /* 同一帧里取，画完还没被清掉，才拿得到像素。 */
    if (this.pendingSnapshot) {
      var done = this.pendingSnapshot;
      this.pendingSnapshot = null;
      try { done(this.canvas.toDataURL("image/png")); }
      catch (e) { done(null, e); }
    }

    this.emit("frame", { t: t, dt: dt, state: this.state });
  };

  Viewer.prototype.loop = function () {
    var self = this;
    var last = 0;
    function tick(now) {
      if (!self.alive) return;
      var t = (now || 0) / 1000;
      var dt = last ? Math.min(0.05, t - last) : 0.016;
      last = t;
      try {
        self.frame(t, dt);
      } catch (err) {
        self.state.error = err;
        if (global.console) console.error("AevumRender: 帧内出错", err);
      }
      self.raf = global.requestAnimationFrame(tick);
    }
    this.raf = global.requestAnimationFrame(tick);
  };

  Viewer.prototype.observe = function () {
    if (this.observing || typeof ResizeObserver === "undefined") return;
    var self = this;
    this.resizeObserver = new ResizeObserver(function () { self.resize(); });
    this.resizeObserver.observe(this.host);
    this.observing = true;
  };

  Viewer.prototype.resize = function () {
    if (this.state.status === "ready") this.frame((Date.now()) / 1000, 0.016);
    return this;
  };

  /* ------------------------------------------------------------- 对外动作 */

  Viewer.prototype.setCamera = function (next) {
    if (!next) return this;
    if (next.position) this.camera.position = next.position.slice();
    if (next.target) this.camera.target = next.target.slice();
    if (next.fov) this.camera.fov = Number(next.fov) > 3 ? Number(next.fov) : Number(next.fov) * Math.PI / 180;
    return this;
  };

  Viewer.prototype.setLighting = function (next) {
    if (next) Object.assign(this.lighting, next);
    return this;
  };

  /* 走到地面上的某个位置。参数是 [x, z]，因为角色一直站在 y=0。 */
  Viewer.prototype.moveTo = function (point, moveOpts) {
    if (!point) return this;
    var x = Math.max(-18, Math.min(18, Number(point[0]) || 0));
    var z = Math.max(-18, Math.min(18, Number(point[1] || point[2]) || 0));
    var d = Math.hypot(x - this.position[0], z - this.position[2]);
    this.target = [x, z];
    this.runMode = Boolean(moveOpts && moveOpts.run) || d > this.runDistance;
    return this;
  };

  Viewer.prototype.getPosition = function () {
    return this.position.slice();
  };

  /* 动作：目前是程序化姿态，名字沿用状态机的 idle / walk / run。 */
  Viewer.prototype.playAnimation = function (name) {
    var allowed = { idle: 1, walk: 1, run: 1 };
    if (!allowed[name]) {
      if (global.console) console.warn("AevumRender: playAnimation 只认 idle / walk / run，" +
                                       "拿到 " + name + "；不假装播了");
      return this;
    }
    this.state.motion = name;
    this.lockedMotion = name === "idle" ? null : name;
    return this;
  };

  /* 拍一张 PNG。返回 Promise<dataURL>。 */
  Viewer.prototype.snapshot = function () {
    var self = this;
    return new Promise(function (resolve, reject) {
      if (!self.canvas || self.state.status !== "ready") {
        return reject(new Error("还没渲染过，拍不了"));
      }
      self.pendingSnapshot = function (url, err) { return err ? reject(err) : resolve(url); };
    });
  };

  Viewer.prototype.destroy = function () {
    this.alive = false;
    if (this.raf) global.cancelAnimationFrame(this.raf);
    this.raf = 0;
    if (this.resizeObserver) { this.resizeObserver.disconnect(); this.resizeObserver = null; }
    if (this.canvas && this.canvas.parentNode) this.canvas.parentNode.removeChild(this.canvas);
    this.canvas = null;
    this.renderer = null;
    this.state.status = "destroyed";
    return this;
  };

  /* ------------------------------------------------------------------ 入口 */

  NS.mount = function (host, opts) {
    var v = new Viewer(host, opts);
    return v.mount();
  };

  NS.Viewer = Viewer;
  NS.engineBase = engineBase;

  return NS;
});
