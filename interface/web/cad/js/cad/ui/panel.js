/* Panel binds DOM controls to a plain state object; it never touches WebGL. */
(function (C) {
  "use strict";

  function Panel(model, cfg) {
    this.model = model;
    this.cfg = cfg;
    this.state = {
      autoRotate: false,
      fov: 42,
      mode: "solid",
      shadow: true,
      bloom: true,
      bloomStrength: 0.55,
      fog: true,
      fogDensity: 0.18,
      grid: true,
      labels: true,
      dimensions: true,
      wire: false,
      xray: false,
      explode: 0,
      speed: 1,
      wheels: true,
      gimbal: true,
      target: true,
      lights: true,
      paused: false
    };
    this.selectedId = null;
    this.onView = null;
    this.onDemo = null;
    this.onShot = null;
    this.onFull = null;
    this.onSelect = null;
    this.toastTimer = 0;
    this.bind();
    this.buildInterfaces();
  }

  Panel.prototype.bind = function () {
    const self = this;
    function check(id, key) {
      const el = document.getElementById(id);
      if (!el) return;
      el.checked = self.state[key];
      el.addEventListener("change", function () {
        self.state[key] = el.checked;
      });
    }
    function range(id, key, labelId, format) {
      const el = document.getElementById(id);
      const out = document.getElementById(labelId);
      if (!el) return;
      el.value = self.state[key];
      const sync = function () {
        self.state[key] = Number(el.value);
        if (out) out.textContent = format(self.state[key]);
      };
      el.addEventListener("input", sync);
      sync();
    }
    function select(id, key) {
      const el = document.getElementById(id);
      if (!el) return;
      el.value = self.state[key];
      el.addEventListener("change", function () { self.state[key] = el.value; });
    }

    check("optAutoRotate", "autoRotate");
    check("optShadow", "shadow");
    check("optBloom", "bloom");
    check("optFog", "fog");
    check("optGrid", "grid");
    check("optLabels", "labels");
    check("optDimensions", "dimensions");
    check("optWire", "wire");
    check("optXray", "xray");
    check("optWheels", "wheels");
    check("optGimbal", "gimbal");
    check("optTarget", "target");
    check("optLights", "lights");

    range("optFov", "fov", "fovValue", function (v) { return Math.round(v) + "°"; });
    range("optBloomStrength", "bloomStrength", "bloomValue", function (v) { return v.toFixed(2); });
    range("optFogDensity", "fogDensity", "fogValue", function (v) { return v.toFixed(2); });
    range("optExplode", "explode", "explodeValue", function (v) { return Math.round(v * 100) + "%"; });
    range("optSpeed", "speed", "speedValue", function (v) { return v.toFixed(1) + "×"; });
    select("optRenderMode", "mode");

    const viewButtons = document.querySelectorAll("[data-view]");
    viewButtons.forEach(function (btn) {
      btn.addEventListener("click", function () {
        viewButtons.forEach(function (b) { b.classList.remove("active"); });
        btn.classList.add("active");
        if (self.onView) self.onView(btn.dataset.view);
      });
    });

    const btnDemo = document.getElementById("btnDemo");
    if (btnDemo) btnDemo.addEventListener("click", function () { if (self.onDemo) self.onDemo(); });
    const btnPause = document.getElementById("btnPause");
    if (btnPause) btnPause.addEventListener("click", function () { self.togglePause(); });
    const btnPlay = document.getElementById("btnPlay");
    if (btnPlay) btnPlay.addEventListener("click", function () { self.togglePause(); });
    const btnShot = document.getElementById("btnShot");
    if (btnShot) btnShot.addEventListener("click", function () { if (self.onShot) self.onShot(); });
    const btnFull = document.getElementById("btnFull");
    if (btnFull) btnFull.addEventListener("click", function () { if (self.onFull) self.onFull(); });
  };

  Panel.prototype.buildInterfaces = function () {
    const self = this;
    const host = document.getElementById("interfaceList");
    if (!host) return;
    this.interfaceEls = {};
    this.model.interfaces.forEach(function (it) {
      const el = document.createElement("div");
      el.className = "iface";
      const id = document.createElement("span");
      id.className = "id";
      id.textContent = it.id;
      const body = document.createElement("div");
      const name = document.createElement("div");
      name.className = "name";
      name.textContent = it.name;
      const note = document.createElement("div");
      note.className = "note";
      note.textContent = it.note;
      body.appendChild(name);
      body.appendChild(note);
      el.appendChild(id);
      el.appendChild(body);
      el.addEventListener("click", function () {
        self.select(it.id);
        if (self.onSelect) self.onSelect(it.id);
      });
      host.appendChild(el);
      self.interfaceEls[it.id] = el;
    });
  };

  Panel.prototype.select = function (id) {
    this.selectedId = id;
    Object.keys(this.interfaceEls || {}).forEach(function (key) {
      this.interfaceEls[key].classList.toggle("selected", key === id);
    }, this);
  };

  Panel.prototype.togglePause = function () {
    this.state.paused = !this.state.paused;
    const label = this.state.paused ? "继续" : "暂停";
    const b1 = document.getElementById("btnPause");
    const b2 = document.getElementById("btnPlay");
    if (b1) b1.textContent = label;
    if (b2) b2.textContent = this.state.paused ? "▶" : "❚❚";
  };

  Panel.prototype.toast = function (text) {
    const el = document.getElementById("toast");
    if (!el) return;
    el.textContent = text;
    el.classList.add("show");
    clearTimeout(this.toastTimer);
    this.toastTimer = setTimeout(function () { el.classList.remove("show"); }, 1800);
  };

  C.Panel = Panel;
})(window.AEVUM.CAD);
