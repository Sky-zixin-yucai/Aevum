/* DOM labels projected from 3D anchors. No GL calls here. */
(function (C) {
  "use strict";

  function Labels(container, model, cfg) {
    this.el = container;
    this.model = model;
    this.cfg = cfg;
    this.items = [];
    this.selectedId = null;
    this.build();
  }

  Labels.prototype.build = function () {
    const self = this;
    this.model.interfaces.forEach(function (it) {
      self.add(it.id, "H" + it.id.replace("H", "") + " " + it.name, "iface", it.p, it.id);
    });
    this.add("dim-length", "总长 400 mm", "dim", [0, 0.020, 0.160]);
    this.add("dim-width", "总宽 260 mm", "dim", [0.205, 0.020, 0]);
    this.add("dim-height", "总高 200 mm", "dim", [-0.176, 0.215, -0.132]);
    this.add("dim-wheel", "Ø100 轮", "dim", [0.125, 0.062, 0.130]);
    this.add("wood", "12 mm 桦木胶合板", "wood", [0, 0.132, 0]);
    this.add("cat-target", "CAT TARGET", "target", this.model.target);
  };

  Labels.prototype.add = function (key, text, cls, p, id) {
    const el = document.createElement("div");
    el.className = "label " + cls;
    el.textContent = text;
    this.el.appendChild(el);
    this.items.push({ key: key, el: el, p: p, cls: cls, id: id || null });
  };

  Labels.prototype.project = function (p, vp, w, h) {
    const cx = vp[0] * p[0] + vp[4] * p[1] + vp[8] * p[2] + vp[12];
    const cy = vp[1] * p[0] + vp[5] * p[1] + vp[9] * p[2] + vp[13];
    const cw = vp[3] * p[0] + vp[7] * p[1] + vp[11] * p[2] + vp[15];
    if (cw <= 0.001) return null;
    return { x: (cx / cw * 0.5 + 0.5) * w, y: (1 - (cy / cw * 0.5 + 0.5)) * h };
  };

  Labels.prototype.update = function (vp, w, h, options) {
    for (let i = 0; i < this.items.length; i++) {
      const item = this.items[i];
      let visible = true;
      if (item.cls === "iface") visible = options.interfaces;
      if (item.cls === "dim") visible = options.dimensions;
      if (item.cls === "target") visible = options.target !== false;
      if (item.cls === "wood") visible = options.interfaces || options.dimensions;
      if (!visible) {
        item.el.classList.remove("show");
        continue;
      }
      const p = item.cls === "target" && options.targetPoint ? options.targetPoint : item.p;
      const s = this.project(p, vp, w, h);
      if (!s || s.x < -80 || s.x > w + 80 || s.y < -40 || s.y > h + 40) {
        item.el.classList.remove("show");
        continue;
      }
      item.el.style.left = s.x + "px";
      item.el.style.top = s.y + "px";
      item.el.classList.add("show");
      item.el.classList.toggle("selected", !!item.id && item.id === this.selectedId);
    }
  };

  Labels.prototype.select = function (id) {
    this.selectedId = id;
  };

  C.Labels = Labels;
})(window.AEVUM.CAD);
