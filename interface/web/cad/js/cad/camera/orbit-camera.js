/* Damped orbit camera with preset views, pan, zoom and auto-orbit. */
(function (C) {
  "use strict";

  const M = window.AEVUM.FORGE.math;

  function OrbitCamera() {
    this.home = { yaw: 0.62, pitch: 0.28, dist: 0.78, target: [0, 0.095, 0.045] };
    this.cur = { yaw: this.home.yaw, pitch: this.home.pitch, dist: this.home.dist, target: this.home.target.slice() };
    this.goal = { yaw: this.home.yaw, pitch: this.home.pitch, dist: this.home.dist, target: this.home.target.slice() };
    this.fov = 42 * Math.PI / 180;
    this.autoRotate = false;
    this.lastInput = 0;
  }

  OrbitCamera.prototype.setFov = function (degrees) {
    this.fov = Math.max(20, Math.min(70, degrees)) * Math.PI / 180;
  };

  OrbitCamera.prototype.setView = function (name) {
    const presets = {
      hero: { yaw: 0.62, pitch: 0.28, dist: 0.78, target: [0, 0.095, 0.045] },
      front: { yaw: Math.PI / 2, pitch: 0.10, dist: 0.62, target: [0.02, 0.105, 0] },
      top: { yaw: 0.00, pitch: 1.16, dist: 0.74, target: [0, 0.070, 0] },
      side: { yaw: 0.00, pitch: 0.12, dist: 0.68, target: [0, 0.095, 0] },
      chase: { yaw: 1.18, pitch: 0.18, dist: 0.58, target: [0.06, 0.100, -0.020] }
    };
    const p = presets[name] || presets.hero;
    this.goal.yaw = p.yaw;
    this.goal.pitch = p.pitch;
    this.goal.dist = p.dist;
    this.goal.target = p.target.slice();
    this.autoRotate = false;
    this.lastInput = performance.now();
  };

  OrbitCamera.prototype.orbit = function (dx, dy) {
    this.goal.yaw -= dx * 0.007;
    this.goal.pitch = Math.max(-0.10, Math.min(1.25, this.goal.pitch + dy * 0.006));
    this.autoRotate = false;
    this.lastInput = performance.now();
  };

  OrbitCamera.prototype.pan = function (dx, dy) {
    const scale = this.goal.dist * 0.0012;
    const cy = Math.cos(this.goal.yaw);
    const sy = Math.sin(this.goal.yaw);
    this.goal.target[0] += cy * dx * scale;
    this.goal.target[2] -= sy * dx * scale;
    this.goal.target[1] -= dy * scale;
    this.autoRotate = false;
    this.lastInput = performance.now();
  };

  OrbitCamera.prototype.zoom = function (delta) {
    this.goal.dist = Math.max(0.40, Math.min(2.2, this.goal.dist + delta * 0.00045));
    this.autoRotate = false;
    this.lastInput = performance.now();
  };

  OrbitCamera.prototype.update = function (dt) {
    if (this.autoRotate && performance.now() - this.lastInput > 2500) {
      this.goal.yaw += dt * 0.18;
    }
    const k = 1 - Math.exp(-dt * 8.5);
    this.cur.yaw += (this.goal.yaw - this.cur.yaw) * k;
    this.cur.pitch += (this.goal.pitch - this.cur.pitch) * k;
    this.cur.dist += (this.goal.dist - this.cur.dist) * k;
    for (let i = 0; i < 3; i++) {
      this.cur.target[i] += (this.goal.target[i] - this.cur.target[i]) * k;
    }
  };

  OrbitCamera.prototype.eye = function () {
    const cp = Math.cos(this.cur.pitch);
    const sp = Math.sin(this.cur.pitch);
    return [
      this.cur.target[0] + this.cur.dist * cp * Math.sin(this.cur.yaw),
      this.cur.target[1] + this.cur.dist * sp,
      this.cur.target[2] + this.cur.dist * cp * Math.cos(this.cur.yaw)
    ];
  };

  OrbitCamera.prototype.viewProjection = function (aspect) {
    const eye = this.eye();
    const view = M.lookAt(eye, this.cur.target, [0, 1, 0]);
    const proj = M.perspective(this.fov, aspect, 0.015, 30);
    return { eye: eye, view: view, proj: proj, vp: M.mul(proj, view) };
  };

  C.OrbitCamera = OrbitCamera;
})(window.AEVUM.CAD);
