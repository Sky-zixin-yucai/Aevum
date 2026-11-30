/* Demo timeline: wheel spin, steering, gimbal tracking, target beacon, explode offsets. */
(function (C) {
  "use strict";

  const M = window.AEVUM.FORGE.math;
  const cfg = C.config;

  function Demo(model) {
    this.model = model;
    this.time = 0;
    this.elapsed = 0;
    this.speed = 1;
    this.running = true;
    this.wheels = true;
    this.gimbal = true;
    this.targetVisible = true;
    this.explode = 0;
    this.wheelSpin = 0;
    this.steer = 0;
    this.gimbalYaw = 0;
    this.gimbalPitch = 0;
    this.targetX = cfg.demo.targetX;
    this.targetZ = cfg.demo.targetZ;
    this.lock = false;
    this.confidence = 0;
    this.range = 0;
    this.bearing = 0;
    this.cycle = 0;
  }

  Demo.prototype.setPaused = function (v) {
    this.running = !v;
  };

  Demo.prototype.update = function (dt) {
    if (this.running) {
      const s = dt * this.speed;
      this.time += s;
      this.elapsed += s;
      if (this.elapsed > cfg.demo.chaseSeconds) {
        this.elapsed = 0;
        this.cycle += 1;
      }
      if (this.wheels) this.wheelSpin += s * 11.0;
      this.steer = Math.sin(this.time * 1.55) * 0.22;
    }

    const tx = cfg.demo.targetX + Math.sin(this.time * 0.62) * 0.018;
    const tz = cfg.demo.targetZ + Math.sin(this.time * 0.95) * 0.052;
    this.targetX = tx;
    this.targetZ = tz;
    const rawBearing = Math.atan2(tz, tx - 0.155);
    this.gimbalYaw = this.gimbal ? rawBearing * 0.95 : 0.0;
    this.gimbalPitch = this.gimbal ? Math.sin(this.time * 2.0) * 0.10 - 0.02 : 0.0;
    this.steer = this.gimbal ? Math.max(-0.30, Math.min(0.30, rawBearing)) : 0.0;

    const dx = tx - 0.155;
    const dz = tz;
    this.range = Math.hypot(dx, dz);
    this.bearing = rawBearing * 180 / Math.PI;
    this.lock = this.time > 1.2;
    this.confidence = this.lock ? 0.86 + 0.08 * Math.sin(this.time * 1.3) : 0.0;
  };

  Demo.prototype.progress = function () {
    return Math.min(1, this.elapsed / cfg.demo.chaseSeconds);
  };

  Demo.prototype.groups = function () {
    const bob = Math.sin(this.time * 4.8) * 0.0016;
    const ex = this.explode;
    const exCfg = cfg.explode;
    const g = {};

    g.body = M.trans(0, bob + exCfg.body[1] * ex, 0);
    g.drive = M.trans(0, bob, 0);
    g.electronics = M.trans(0, bob + exCfg.electronics[1] * ex, 0);
    g.bumpers = M.trans(exCfg.bumpers[0] * ex, bob + exCfg.bumpers[1] * ex, 0);
    g.lights = g.body;
    g.servo = M.trans(exCfg.servo[0] * ex, bob + exCfg.servo[1] * ex, 0);
    g.mast = M.trans(0, bob, 0);

    const pivot = this.model.gimbalPivot;
    g.gimbal = M.mul(
      M.mul(
        M.trans(pivot[0] + exCfg.gimbal[0] * ex, pivot[1] + bob + exCfg.gimbal[1] * ex, pivot[2]),
        M.axisAngle([0, 1, 0], this.gimbalYaw)
      ),
      M.axisAngle([0, 0, 1], this.gimbalPitch)
    );

    const c = this.model.wheelCenters;
    const spin = M.axisAngle([0, 0, 1], this.wheelSpin);
    const steer = M.axisAngle([0, 1, 0], this.steer);
    const zOut = exCfg.wheels[2] * ex;

    g["wheel-rl"] = M.mul(M.trans(c.rl[0], c.rl[1], c.rl[2] - zOut), spin);
    g["wheel-rr"] = M.mul(M.trans(c.rr[0], c.rr[1], c.rr[2] + zOut), spin);
    g["wheel-fl"] = M.mul(M.mul(M.trans(c.fl[0], c.fl[1], c.fl[2] - zOut), steer), spin);
    g["wheel-fr"] = M.mul(M.mul(M.trans(c.fr[0], c.fr[1], c.fr[2] + zOut), steer), spin);

    const pulse = 1.0 + 0.06 * Math.sin(this.time * 3.4);
    g.target = M.mul(
      M.mul(M.trans(this.targetX, cfg.demo.targetY + bob, this.targetZ), M.axisAngle([0, 1, 0], this.time * 0.7)),
      M.scale(pulse, pulse, pulse)
    );

    return g;
  };

  C.Demo = Demo;
})(window.AEVUM.CAD);
