/* 3D wiring inspector. Rendering is Forge; geometry and nets are in scene.js. */
(function (C) {
  "use strict";

  const F = window.AEVUM.FORGE;
  const M = F.math;
  const CAD = window.AEVUM.CAD;
  const S = C.scene;

  function Camera() {
    this.fov = 42 * Math.PI / 180;
    this.yaw = 0.35;
    this.pitch = 1.05;
    this.dist = 0.96;
    this.target = [0, 0.030, 0.000];
    this.goal = { yaw: this.yaw, pitch: this.pitch, dist: this.dist, target: this.target.slice() };
    this.lastInput = 0;
    this.presets = {
      hero: { yaw: 0.35, pitch: 1.05, dist: 0.96, target: [0, 0.030, 0.000] },
      power: { yaw: 0.46, pitch: 0.95, dist: 0.98, target: [-0.15, 0.034, -0.100] },
      signal: { yaw: 0.55, pitch: 0.95, dist: 0.92, target: [-0.030, 0.032, 0.020] },
      top: { yaw: 0.00, pitch: 1.42, dist: 0.92, target: [0, 0.026, 0.000] },
      rear: { yaw: 2.80, pitch: 0.80, dist: 0.92, target: [0.030, 0.034, 0.020] }
    };
  }

  Camera.prototype.setView = function (name) {
    const p = this.presets[name] || this.presets.hero;
    this.goal.yaw = p.yaw;
    this.goal.pitch = p.pitch;
    this.goal.dist = p.dist;
    this.goal.target = p.target.slice();
    this.lastInput = performance.now();
  };

  Camera.prototype.orbit = function (dx, dy) {
    this.goal.yaw -= dx * 0.007;
    this.goal.pitch = Math.max(0.04, Math.min(1.42, this.goal.pitch + dy * 0.006));
    this.lastInput = performance.now();
  };

  Camera.prototype.pan = function (dx, dy) {
    const s = this.goal.dist * 0.0011;
    this.goal.target[0] += Math.cos(this.goal.yaw) * dx * s;
    this.goal.target[2] -= Math.sin(this.goal.yaw) * dx * s;
    this.goal.target[1] -= dy * s;
    this.lastInput = performance.now();
  };

  Camera.prototype.zoom = function (delta) {
    this.goal.dist = Math.max(0.28, Math.min(1.7, this.goal.dist + delta * 0.00042));
    this.lastInput = performance.now();
  };

  Camera.prototype.update = function (dt) {
    const k = 1 - Math.exp(-dt * 9.0);
    this.yaw += (this.goal.yaw - this.yaw) * k;
    this.pitch += (this.goal.pitch - this.pitch) * k;
    this.dist += (this.goal.dist - this.dist) * k;
    for (let i = 0; i < 3; i++) this.target[i] += (this.goal.target[i] - this.target[i]) * k;
  };

  Camera.prototype.eye = function () {
    const cp = Math.cos(this.pitch);
    const sp = Math.sin(this.pitch);
    return [
      this.target[0] + this.dist * cp * Math.sin(this.yaw),
      this.target[1] + this.dist * sp,
      this.target[2] + this.dist * cp * Math.cos(this.yaw)
    ];
  };

  Camera.prototype.viewProjection = function (aspect) {
    const eye = this.eye();
    const view = M.lookAt(eye, this.target, [0, 1, 0]);
    const proj = M.perspective(this.fov, aspect, 0.005, 10);
    return { eye: eye, vp: M.mul(proj, view) };
  };

  function project(p, vp, w, h) {
    const cx = vp[0] * p[0] + vp[4] * p[1] + vp[8] * p[2] + vp[12];
    const cy = vp[1] * p[0] + vp[5] * p[1] + vp[9] * p[2] + vp[13];
    const cw = vp[3] * p[0] + vp[7] * p[1] + vp[11] * p[2] + vp[15];
    if (cw <= 0.001) return null;
    return { x: (cx / cw * 0.5 + 0.5) * w, y: (1 - (cy / cw * 0.5 + 0.5)) * h };
  }

  function css(color) {
    return "rgb(" + Math.round(color[0] * 255) + "," +
      Math.round(color[1] * 255) + "," + Math.round(color[2] * 255) + ")";
  }

  function boot() {
    const canvas = document.getElementById("gl");
    const stage = document.getElementById("stage");
    const badge = document.getElementById("badge");
    const labels = document.getElementById("labels");
    const netList = document.getElementById("netList");
    const netTitle = document.getElementById("netTitle");
    const netDesc = document.getElementById("netDesc");
    const netCount = document.getElementById("netCount");
    const stat = document.getElementById("stat");
    const toast = document.getElementById("toast");
    const checkList = document.getElementById("checkList");
    let ctx;
    let buffers;
    let renderer;
    try {
      ctx = F.render.createContext(canvas);
      buffers = F.render.createBuffers(ctx);
      renderer = new CAD.StudioRenderer(ctx, buffers);
    } catch (err) {
      badge.textContent = "WEBGL 初始化失败";
      const box = document.createElement("div");
      box.className = "fatal";
      box.textContent = "WebGL 不可用：" + (err && err.message ? err.message : "unknown");
      stage.appendChild(box);
      return;
    }

    const camera = new Camera();
    const groups = { base: M.mat4(), wire: M.mat4() };
    const state = {
      selected: null,
      view: "hero",
      labels: true,
      grid: true,
      wires: true,
      onlySelected: false
    };

    C.checks.forEach(function (text) {
      const li = document.createElement("li");
      li.textContent = text;
      checkList.appendChild(li);
    });

    window.addEventListener("error", function (e) {
      badge.textContent = "ERR / " + (e.message || "unknown");
    });

    C.scene.nets.forEach(function (net, index) {
      const row = document.createElement("button");
      row.type = "button";
      row.className = "net-row";
      row.dataset.net = net.id;
      row.innerHTML = '<i style="background:' + css(net.color) + '"></i>' +
        '<span>' + net.name + '</span><em>' + net.endpoints.length + '</em>';
      row.addEventListener("click", function () { selectNet(net.id); });
      netList.appendChild(row);
    });

    // Component labels, built once.
    S.components.forEach(function (it) {
      const el = document.createElement("div");
      el.className = "comp-label " + (it.kind || "");
      el.textContent = it.label;
      el.dataset.comp = it.name;
      labels.appendChild(el);
    });

    function selectNet(id) {
      state.selected = (state.selected === id) ? null : id;
      state.onlySelected = !!state.selected;
      refreshNet();
    }

    function refreshNet() {
      const rows = netList.querySelectorAll(".net-row");
      rows.forEach(function (r) {
        r.classList.toggle("selected", r.dataset.net === state.selected);
      });
      const net = state.selected ? S.nets.filter(function (n) { return n.id === state.selected; })[0] : null;
      if (net) {
        netTitle.textContent = net.name;
        netTitle.style.color = css(net.color);
        netDesc.textContent = net.desc;
        netCount.textContent = net.endpoints.length + " 个端点";
        badge.textContent = net.id + " / " + net.endpoints.length + " ENDPOINTS";
      } else {
        netTitle.textContent = "全部网络";
        netTitle.style.color = "";
        netDesc.textContent = "点左侧任一网络，高亮对应导线和端点；再点一次取消。";
        netCount.textContent = S.nets.length + " 个网络";
        badge.textContent = "WEBGL / 3D WIRING INSPECTOR";
      }
      rebuildPinLabels();
    }

    function rebuildPinLabels() {
      labels.querySelectorAll(".pin-label").forEach(function (el) { el.remove(); });
      if (!state.selected) return;
      const net = S.nets.filter(function (n) { return n.id === state.selected; })[0];
      if (!net) return;
      const seen = {};
      net.endpoints.forEach(function (name) {
        if (seen[name]) return;
        seen[name] = 1;
        const pin = S.pins[name];
        if (!pin) return;
        const el = document.createElement("div");
        el.className = "pin-label";
        el.textContent = pin.comp.toUpperCase() + " · " + pin.label;
        el.dataset.pin = name;
        labels.appendChild(el);
      });
    }

    function wireSegments(net) {
      const out = [];
      for (let w = 0; w < net.wires.length; w++) {
        const pts = net.wires[w];
        for (let i = 0; i < pts.length - 1; i++) {
          out.push(pts[i][0], pts[i][1], pts[i][2], pts[i + 1][0], pts[i + 1][1], pts[i + 1][2]);
        }
      }
      return out;
    }

    function staggerPinLabels() {
      const items = [];
      labels.querySelectorAll(".pin-label.show").forEach(function (el) {
        items.push({ el: el, x: parseFloat(el.style.left) || 0, y: parseFloat(el.style.top) || 0 });
      });
      items.sort(function (a, b) { return a.x - b.x || a.y - b.y; });
      const placed = [];
      items.forEach(function (item) {
        let y = item.y;
        for (let n = 0; n < 8; n++) {
          const hit = placed.filter(function (p) {
            return Math.abs(p.x - item.x) < 96 && Math.abs(p.y - y) < 16;
          })[0];
          if (!hit) break;
          y = hit.y + 17;
        }
        item.el.style.top = y + "px";
        placed.push({ x: item.x, y: y });
      });
    }

    function draw() {
      const aspect = canvas.width / Math.max(1, canvas.height);
      const cam = camera.viewProjection(aspect);
      const gl = ctx.gl;

      gl.clearColor(0.012, 0.018, 0.024, 1);
      gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);
      gl.disable(gl.DEPTH_TEST);
      buffers.setEye(cam.eye);
      buffers.drawBg(aspect);
      gl.enable(gl.DEPTH_TEST);
      gl.depthFunc(gl.LEQUAL);
      gl.depthMask(true);
      if (state.grid) buffers.drawGrid(cam.vp);

      renderer.setFrame(cam.vp, cam.eye, {
        fog: true,
        fogDensity: 0.06,
        time: 0,
        mode: "solid",
        xray: false
      });
      renderer.drawParts(S.parts, groups, { mode: "solid", xray: false });

      if (state.wires) {
        const selected = state.selected;
        for (let i = 0; i < S.nets.length; i++) {
          const net = S.nets[i];
          if (selected && net.id === selected) continue;
          if (state.onlySelected && selected) continue;
          net.tubes.forEach(function (t) { t.material = net.dimMaterial; });
          renderer.drawParts(net.tubes, groups, { mode: "solid", xray: false });
        }
        if (selected) {
          const net = S.nets.filter(function (n) { return n.id === selected; })[0];
          if (net) {
            net.tubes.forEach(function (t) { t.material = net.material; });
            renderer.drawParts(net.tubes, groups, { mode: "solid", xray: false });
            renderer.drawParts(net.marks, groups, { mode: "solid", xray: false });
            // Crisp centreline overlay: the tube gives the cable body, this
            // guarantees the route is readable even in a near-top view.
            gl.disable(gl.DEPTH_TEST);
            buffers.drawSegments(wireSegments(net), cam.vp, [1.0, 0.96, 0.86], 0.92);
            gl.enable(gl.DEPTH_TEST);
          }
        }
      }

      // Labels follow the camera.
      const w = canvas.clientWidth;
      const h = canvas.clientHeight;
      labels.querySelectorAll(".comp-label").forEach(function (el) {
        const comp = S.components.filter(function (c) { return c.name === el.dataset.comp; })[0];
        el.classList.toggle("hidden", !state.labels || !comp);
        if (!state.labels || !comp) return;
        const s = project(comp.p, cam.vp, w, h);
        if (!s) { el.classList.remove("show"); return; }
        el.style.left = s.x + "px";
        el.style.top = s.y + "px";
        el.classList.add("show");
      });
      labels.querySelectorAll(".pin-label").forEach(function (el) {
        const pin = S.pins[el.dataset.pin];
        if (!pin || !state.labels) { el.classList.remove("show"); return; }
        const s = project(pin.p, cam.vp, w, h);
        if (!s) { el.classList.remove("show"); return; }
        el.style.left = s.x + "px";
        el.style.top = s.y + "px";
        el.classList.add("show");
      });
      staggerPinLabels();

      stat.textContent = "TRIS " + Math.round(renderer.triangles) +
        " · PARTS " + renderer.parts + " · NETS " + S.nets.length;
    }

    function resize() {
      const dpr = Math.min(window.devicePixelRatio || 1, 1.5);
      const w = canvas.clientWidth || 1;
      const h = canvas.clientHeight || 1;
      const cw = Math.floor(w * dpr);
      const ch = Math.floor(h * dpr);
      if (canvas.width !== cw || canvas.height !== ch) {
        canvas.width = cw;
        canvas.height = ch;
      }
      ctx.gl.viewport(0, 0, cw, ch);
    }

    function showToast(text) {
      toast.textContent = text;
      toast.classList.add("show");
      clearTimeout(showToast.timer);
      showToast.timer = setTimeout(function () { toast.classList.remove("show"); }, 1800);
    }

    let dragging = false;
    let panning = false;
    let lastX = 0;
    let lastY = 0;
    canvas.addEventListener("contextmenu", function (e) { e.preventDefault(); });
    canvas.addEventListener("pointerdown", function (e) {
      dragging = true;
      panning = e.button === 2 || e.button === 1 || e.shiftKey;
      lastX = e.clientX;
      lastY = e.clientY;
      canvas.setPointerCapture(e.pointerId);
      e.preventDefault();
    });
    canvas.addEventListener("pointermove", function (e) {
      if (!dragging) return;
      const dx = e.clientX - lastX;
      const dy = e.clientY - lastY;
      lastX = e.clientX;
      lastY = e.clientY;
      if (panning) camera.pan(dx, dy); else camera.orbit(dx, dy);
    });
    function endDrag(e) {
      dragging = false;
      panning = false;
      try { canvas.releasePointerCapture(e.pointerId); } catch (_) {}
    }
    canvas.addEventListener("pointerup", endDrag);
    canvas.addEventListener("pointercancel", endDrag);
    canvas.addEventListener("wheel", function (e) {
      e.preventDefault();
      camera.zoom(e.deltaY);
    }, { passive: false });
    canvas.addEventListener("dblclick", function () { setView("hero"); });

    function setView(name) {
      camera.setView(name);
      state.view = name;
      document.querySelectorAll("[data-view]").forEach(function (b) {
        b.classList.toggle("active", b.dataset.view === name);
      });
    }

    document.querySelectorAll("[data-view]").forEach(function (b) {
      b.addEventListener("click", function () { setView(b.dataset.view); });
    });
    document.getElementById("btnAll").addEventListener("click", function () { state.selected = null; refreshNet(); });
    document.getElementById("btnOnly").addEventListener("click", function () {
      state.onlySelected = !state.onlySelected;
      showToast(state.onlySelected ? "只显示选中网络" : "显示全部网络");
    });
    document.getElementById("optLabels").addEventListener("change", function (e) { state.labels = e.target.checked; });
    document.getElementById("optGrid").addEventListener("change", function (e) { state.grid = e.target.checked; });
    document.getElementById("optWires").addEventListener("change", function (e) { state.wires = e.target.checked; });
    document.getElementById("btnShot").addEventListener("click", function () {
      const a = document.createElement("a");
      a.download = "aevum-wiring-" + Date.now() + ".png";
      a.href = canvas.toDataURL("image/png");
      a.click();
      showToast("已保存当前 3D 画面（不含 DOM 标签）");
    });
    document.getElementById("btnFull").addEventListener("click", function () {
      if (!document.fullscreenElement) stage.requestFullscreen && stage.requestFullscreen();
      else document.exitFullscreen && document.exitFullscreen();
    });

    window.addEventListener("keydown", function (e) {
      if (e.key === "Escape") { state.selected = null; refreshNet(); }
      if (e.key === "r" || e.key === "R") setView("hero");
      if (e.key === "f" || e.key === "F") stage.requestFullscreen && stage.requestFullscreen();
      if (e.key >= "1" && e.key <= "9") {
        const idx = parseInt(e.key, 10) - 1;
        if (S.nets[idx]) selectNet(S.nets[idx].id);
      }
    });

    let last = performance.now();
    function frame(now) {
      requestAnimationFrame(frame);
      try {
        const dt = Math.min(0.05, (now - last) / 1000 || 0.016);
        last = now;
        camera.update(dt);
        resize();
        draw();
      } catch (err) {
        badge.textContent = "DRAW ERR / " + (err && err.message ? err.message : "unknown");
        stat.textContent = "ERR";
      }
    }

    const params = new URLSearchParams(location.search);
    setView(params.get("view") || "hero");
    if (params.get("net")) selectNet(params.get("net"));
    refreshNet();
    requestAnimationFrame(frame);
  }

  if (document.readyState === "loading") document.addEventListener("DOMContentLoaded", boot);
  else boot();
})(window.AEVUM.CIRCUIT);
