/* Bootstrap + frame loop. Owns canvas, FBO, input routing and HUD updates. */
(function (C) {
  "use strict";

  const F = window.AEVUM.FORGE;

  function boot() {
    const canvas = document.getElementById("gl");
    const stage = document.getElementById("stage");
    const badge = document.getElementById("badge");
    let ctx;
    let buffers;
    let renderer;
    let postfx;

    try {
      ctx = F.render.createContext(canvas);
      buffers = F.render.createBuffers(ctx);
      renderer = new C.StudioRenderer(ctx, buffers);
      postfx = new C.PostFX(ctx.gl);
    } catch (err) {
      badge.textContent = "WEBGL 初始化失败";
      const box = document.createElement("div");
      box.className = "fatal";
      box.textContent = "WebGL 不可用：" + (err && err.message ? err.message : "unknown");
      const hint = document.createElement("span");
      hint.textContent = "请用支持 WebGL 的 Chrome / Edge 打开，并允许硬件加速。";
      box.appendChild(document.createElement("br"));
      box.appendChild(hint);
      stage.textContent = "";
      stage.appendChild(box);
      return;
    }

    const model = C.ToyCar.build();
    const camera = new C.OrbitCamera();
    const demo = new C.Demo(model);
    const labels = new C.Labels(document.getElementById("labels"), model, C.config);
    const annotations = new C.Annotations(buffers);
    const panel = new C.Panel(model, C.config);

    camera.setFov(panel.state.fov);
    demo.speed = panel.state.speed;
    camera.autoRotate = panel.state.autoRotate;
    const autoEl = document.getElementById("optAutoRotate");
    if (autoEl) {
      autoEl.addEventListener("change", function () {
        camera.autoRotate = autoEl.checked;
        if (autoEl.checked) camera.lastInput = 0;
      });
    }

    let last = performance.now();
    let fpsTime = 0;
    let fpsFrames = 0;
    let fps = 0;

    panel.onView = function (view) {
      camera.setView(view);
      panel.toast("相机：" + view.toUpperCase());
    };
    panel.onDemo = function () {
      demo.elapsed = 0;
      demo.time = 0;
      demo.wheelSpin = 0;
      demo.setPaused(false);
      panel.state.paused = false;
      panel.state.explode = 0;
      const slider = document.getElementById("optExplode");
      if (slider) slider.value = 0;
      camera.setView("chase");
      setViewActive("chase");
      panel.toast("自动追猫演示开始");
    };
    panel.onSelect = function (id) {
      labels.select(id);
      const item = model.interfaces.filter(function (it) { return it.id === id; })[0];
      if (item) panel.toast(item.id + " · " + item.name);
    };
    panel.onShot = function () {
      const a = document.createElement("a");
      a.download = "aevum-cat-chaser-" + Date.now() + ".png";
      a.href = canvas.toDataURL("image/png");
      a.click();
      panel.toast("已保存当前画面");
    };
    panel.onFull = function () {
      if (!document.fullscreenElement) {
        stage.requestFullscreen && stage.requestFullscreen();
      } else {
        document.exitFullscreen && document.exitFullscreen();
      }
    };

    function setViewActive(name) {
      document.querySelectorAll("[data-view]").forEach(function (b) {
        b.classList.toggle("active", b.dataset.view === name);
      });
    }

    // Pointer input: left orbit, right/middle pan, wheel zoom.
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
      if (panning) camera.pan(dx, dy);
      else camera.orbit(dx, dy);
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
    canvas.addEventListener("dblclick", function () {
      camera.setView("hero");
      setViewActive("hero");
    });

    window.addEventListener("keydown", function (e) {
      if (e.code === "Space") {
        e.preventDefault();
        panel.togglePause();
      } else if (e.key === "r" || e.key === "R") {
        camera.setView("hero");
        setViewActive("hero");
      } else if (e.key === "f" || e.key === "F") {
        panel.onFull();
      }
    });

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
      postfx.resize(cw, ch);
      ctx.gl.viewport(0, 0, cw, ch);
    }

    function updateHud() {
      const lockState = document.getElementById("lockState");
      const lockConf = document.getElementById("lockConfidence");
      const lockRange = document.getElementById("lockRange");
      const lockBearing = document.getElementById("lockBearing");
      const bars = document.querySelectorAll(".lock-bars i");
      const pct = Math.round(demo.confidence * 100);
      lockState.textContent = demo.lock ? "CAT LOCK" : "SEARCHING";
      lockConf.textContent = demo.lock ? pct + "%" : "--%";
      lockRange.textContent = demo.range.toFixed(2) + " m";
      lockBearing.textContent = demo.bearing.toFixed(1) + "°";
      for (let i = 0; i < bars.length; i++) {
        bars[i].classList.toggle("on", demo.lock && i < Math.round(demo.confidence * bars.length));
      }
      document.getElementById("statFps").textContent = fps.toFixed(0);
      document.getElementById("statTris").textContent = renderer.triangles.toFixed(0);
      document.getElementById("statParts").textContent = renderer.parts.toFixed(0);
      document.getElementById("statSteer").textContent = (demo.steer * 180 / Math.PI).toFixed(1) + "°";
      document.getElementById("statSpeed").textContent = demo.running ? (1.9 * demo.speed).toFixed(1) + " m/s" : "0.0 m/s";
      document.getElementById("statMode").textContent = panel.state.mode.toUpperCase();
      const fill = document.getElementById("timelineFill");
      const tl = document.getElementById("timelineLabel");
      if (fill) fill.style.width = (demo.progress() * 100).toFixed(1) + "%";
      if (tl) tl.textContent = "CHASE / 00:" + String(Math.floor(demo.progress() * C.config.demo.chaseSeconds)).padStart(2, "0");
    }

    function frame(now) {
      requestAnimationFrame(frame);
      const dt = Math.min(0.05, (now - last) / 1000 || 0.016);
      last = now;
      fpsTime += dt;
      fpsFrames += 1;
      if (fpsTime > 0.45) {
        fps = fpsFrames / fpsTime;
        fpsFrames = 0;
        fpsTime = 0;
      }

      resize();
      camera.setFov(panel.state.fov);
      camera.update(dt);

      demo.speed = panel.state.speed;
      demo.wheels = panel.state.wheels;
      demo.gimbal = panel.state.gimbal;
      demo.targetVisible = panel.state.target;
      demo.explode = panel.state.explode;
      demo.setPaused(panel.state.paused);
      demo.update(dt);

      const aspect = canvas.width / Math.max(1, canvas.height);
      const cam = camera.viewProjection(aspect);
      const groups = demo.groups();

      postfx.bindScene();
      const gl = ctx.gl;
      gl.clearColor(0.018, 0.025, 0.031, 1);
      gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);
      gl.disable(gl.DEPTH_TEST);
      buffers.setEye(cam.eye);
      buffers.drawBg(aspect);
      gl.enable(gl.DEPTH_TEST);
      gl.depthFunc(gl.LEQUAL);
      gl.depthMask(true);
      gl.enable(gl.CULL_FACE);
      gl.cullFace(gl.BACK);
      if (panel.state.grid) buffers.drawGrid(cam.vp);

      renderer.vp = cam.vp;
      if (panel.state.shadow) {
        gl.enable(gl.BLEND);
        gl.blendFunc(gl.SRC_ALPHA, gl.ONE_MINUS_SRC_ALPHA);
        gl.depthMask(false);
        model.shadows.forEach(function (s) {
          renderer.drawContactShadow(s.x, s.z, s.sx, s.sz, s.a);
        });
        gl.depthMask(true);
        gl.disable(gl.BLEND);
      }

      renderer.setFrame(cam.vp, cam.eye, {
        mode: panel.state.mode === "normals" || panel.state.mode === "depth" ? panel.state.mode : "solid",
        fog: panel.state.fog,
        fogDensity: panel.state.fogDensity,
        time: demo.time,
        xray: panel.state.xray
      });
      renderer.drawParts(model.parts, groups, {
        mode: panel.state.mode,
        xray: panel.state.xray,
        lights: panel.state.lights,
        target: panel.state.target
      });
      if (panel.state.wire) {
        renderer.drawWire(model.parts, groups, 0.26, {
          lights: panel.state.lights,
          target: panel.state.target
        });
      }
      if (panel.state.dimensions) annotations.draw(cam.vp, { wire: panel.state.wire });

      postfx.present({
        bloom: panel.state.bloom,
        bloomStrength: panel.state.bloomStrength,
        vignette: panel.state.mode === "solid" ? 0.16 : 0.08,
        time: demo.time,
        exposure: 1.04
      });

      labels.update(cam.vp, canvas.clientWidth, canvas.clientHeight, {
        interfaces: panel.state.labels,
        dimensions: panel.state.dimensions,
        target: panel.state.target,
        targetPoint: [demo.targetX, C.config.demo.targetY + 0.036, demo.targetZ]
      });
      updateHud();
    }

    resize();
    const params = new URLSearchParams(location.search);
    const initialView = params.get("view") || (location.hash || "").replace(/^#/, "");
    if (initialView) {
      camera.setView(initialView);
      setViewActive(initialView);
    } else {
      setViewActive("hero");
    }
    const initialMode = params.get("mode");
    if (initialMode) {
      panel.state.mode = initialMode;
      const modeEl = document.getElementById("optRenderMode");
      if (modeEl) modeEl.value = initialMode;
    }
    requestAnimationFrame(frame);
  }

  if (document.readyState === "loading") {
    document.addEventListener("DOMContentLoaded", boot);
  } else {
    boot();
  }
})(window.AEVUM.CAD);
