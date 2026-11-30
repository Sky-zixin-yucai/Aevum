/* Auto cat chaser v1: wooden chassis, rear drive, front steer, 2-axis vision gimbal. */
(function (C) {
  "use strict";

  const M = window.AEVUM.FORGE.math;
  const P = C.palette;
  const cfg = C.config;

  function build() {
    const p = new C.PartList();
    const w = cfg.wheel;
    const d = cfg.body;

    // ---- wooden chassis -------------------------------------------------
    p.addBox("body", 0, d.deckY, 0, d.deckLength, d.deckThickness, d.deckWidth, P.wood);
    p.addBox("body", 0, 0.086, -0.084, 0.326, 0.018, 0.010, P.woodDark);
    p.addBox("body", 0, 0.086, 0.084, 0.326, 0.018, 0.010, P.woodDark);
    p.addBox("body", -0.142, 0.086, 0, 0.018, 0.018, 0.178, P.woodDark);
    p.addBox("body", 0.142, 0.086, 0, 0.018, 0.018, 0.178, P.woodDark);
    p.addBox("body", 0, 0.061, 0, 0.250, 0.006, 0.150, P.woodDark);
    p.addBox("body", 0.162, 0.104, 0, 0.036, 0.014, 0.170, P.woodLight);
    p.addBox("body", -0.162, 0.104, 0, 0.024, 0.014, 0.170, P.woodDark);
    p.addBox("body", 0, 0.113, 0, 0.300, 0.004, 0.150, P.woodLight);

    // battery tray
    p.addBox("body", -0.040, 0.114, 0, 0.150, 0.006, 0.046, P.metalDark);
    p.addBox("body", -0.040, 0.110, -0.020, 0.150, 0.008, 0.004, P.metalDark);
    p.addBox("body", -0.040, 0.110, 0.020, 0.150, 0.008, 0.004, P.metalDark);

    // bumpers
    p.addBox("bumpers", 0.190, 0.080, 0, 0.018, 0.050, 0.236, P.woodDark);
    p.addBox("bumpers", -0.190, 0.080, 0, 0.018, 0.050, 0.236, P.woodDark);
    p.addBox("bumpers", 0.199, 0.078, 0, 0.006, 0.040, 0.220, P.metalDark);
    p.addBox("bumpers", -0.199, 0.078, 0, 0.006, 0.040, 0.220, P.metalDark);

    // front light housings
    p.addBox("lights", 0.181, 0.108, 0.068, 0.012, 0.020, 0.026, P.amber);
    p.addBox("lights", 0.181, 0.108, -0.068, 0.012, 0.020, 0.026, P.amber);
    p.addBox("lights", -0.181, 0.098, 0.070, 0.006, 0.012, 0.020, P.red);
    p.addBox("lights", -0.181, 0.098, -0.070, 0.006, 0.012, 0.020, P.red);

    // ---- battery + electronics -----------------------------------------
    p.addBox("electronics", -0.040, 0.132, 0, 0.137, 0.030, 0.037, P.battery);
    p.addBox("electronics", -0.040, 0.149, 0, 0.142, 0.004, 0.042, P.metalDark);
    p.addBox("electronics", -0.040, 0.116, 0, 0.146, 0.004, 0.044, P.batteryWrap);

    p.addBox("electronics", 0.064, 0.142, 0, 0.080, 0.030, 0.055, P.green);
    p.addBox("electronics", 0.064, 0.158, 0, 0.070, 0.004, 0.045, P.metalDark);
    p.addBox("electronics", 0.064, 0.128, 0, 0.070, 0.006, 0.045, P.woodDark);
    p.addBox("electronics", 0.100, 0.110, 0.042, 0.042, 0.012, 0.028, P.green);
    p.addBox("electronics", 0.100, 0.110, -0.042, 0.042, 0.012, 0.028, P.green);

    // power switch, fuse, status LEDs
    p.addBox("electronics", -0.096, 0.145, 0.048, 0.014, 0.010, 0.010, P.metalDark);
    p.addBox("electronics", -0.096, 0.152, 0.048, 0.009, 0.006, 0.009, P.red);
    p.addBox("electronics", -0.110, 0.158, -0.030, 0.008, 0.006, 0.008, P.greenBright);
    p.addBox("electronics", -0.095, 0.158, -0.030, 0.008, 0.006, 0.008, P.amber);

    // e-stop
    p.addCylY("electronics", -0.172, 0.126, 0, 0.011, 0.010, P.metalDark);
    p.addCylY("electronics", -0.172, 0.141, 0, 0.009, 0.022, P.red);
    p.addCylY("electronics", -0.172, 0.153, 0, 0.012, 0.004, P.amberSoft);

    // antenna
    p.addCylY("electronics", -0.154, 0.180, 0.070, 0.0022, 0.090, P.metal);
    p.addCylY("electronics", -0.154, 0.228, 0.070, 0.004, 0.006, P.red);

    // wires from battery to controller and mast
    p.addBox("electronics", 0.014, 0.118, -0.038, 0.096, 0.004, 0.004, P.cable);
    p.addBox("electronics", 0.014, 0.118, 0.038, 0.096, 0.004, 0.004, P.cable);
    p.addBox("electronics", 0.120, 0.128, 0.026, 0.004, 0.004, 0.050, P.cable);

    // ---- rear drive ------------------------------------------------------
    p.addCylZ("drive", -0.125, 0.052, 0, 0.004, 0.205, P.metal);
    p.addBox("drive", -0.125, 0.077, 0, 0.052, 0.010, 0.160, P.metalDark);

    for (let s = -1; s <= 1; s += 2) {
      const z = s * 0.072;
      p.addCylX("drive", -0.128, 0.052, z, 0.0125, 0.052, P.metal);
      p.addBox("drive", -0.132, 0.052, s * 0.095, 0.030, 0.030, 0.020, P.metalDark);
      p.addBox("drive", -0.098, 0.078, s * 0.058, 0.062, 0.010, 0.040, P.metalDark);
      p.addBox("drive", -0.128, 0.070, z, 0.052, 0.006, 0.018, P.metal);
    }

    // ---- front steering -------------------------------------------------
    p.addBox("servo", 0.108, 0.090, 0, 0.040, 0.020, 0.043, P.green);
    p.addBox("servo", 0.108, 0.074, 0, 0.046, 0.008, 0.050, P.metalDark);
    p.addCylY("servo", 0.108, 0.112, 0, 0.010, 0.008, P.metal);
    p.addBox("servo", 0.108, 0.074, 0, 0.004, 0.004, 0.120, P.metal);
    p.addBox("servo", 0.125, 0.052, 0.095, 0.012, 0.012, 0.016, P.metal);
    p.addBox("servo", 0.125, 0.052, -0.095, 0.012, 0.012, 0.016, P.metal);

    // ---- vision mast + gimbal -------------------------------------------
    p.addBox("mast", 0.155, 0.112, 0, 0.032, 0.010, 0.032, P.metalDark);
    p.addCylY("mast", 0.155, 0.151, 0, 0.007, 0.080, P.metal);
    p.addBox("mast", 0.155, 0.190, 0, 0.024, 0.006, 0.024, P.metalDark);
    p.addBox("mast", 0.155, 0.125, 0.020, 0.010, 0.030, 0.010, P.cable);

    // local coordinates around the gimbal pivot
    p.addCylY("gimbal", 0, 0, 0, 0.013, 0.010, P.metalDark);
    p.addCylY("gimbal", 0, 0.006, 0, 0.010, 0.008, P.metal);
    p.addBox("gimbal", 0.000, 0.026, 0, 0.040, 0.025, 0.032, P.green);
    p.addBox("gimbal", 0.000, 0.014, 0, 0.030, 0.010, 0.038, P.metalDark);
    p.addCylX("gimbal", 0.022, 0.027, 0, 0.010, 0.012, P.lens);
    p.addCylX("gimbal", 0.029, 0.027, 0, 0.008, 0.002, P.glass);
    p.addBox("gimbal", 0.021, 0.017, 0.013, 0.006, 0.004, 0.006, P.amber);
    p.addBox("gimbal", 0.021, 0.017, -0.013, 0.006, 0.004, 0.006, P.amber);
    p.addBox("gimbal", 0.000, 0.040, 0, 0.022, 0.004, 0.028, P.metalDark);

    // ---- target beacon (no terrain) -------------------------------------
    const tr = cfg.demo.targetRadius;
    p.addRingZ("target", 0, 0.010, 0, tr, P.target, true);
    p.addRingZ("target", 0, 0.011, 0, tr * 0.70, P.targetSoft, true);
    p.addRingZ("target", 0, 0.012, 0, tr * 0.40, P.target, true);
    p.addBox("target", 0, 0.030, 0, 0.010, 0.010, 0.010, P.amber);
    p.addBox("target", 0, 0.030, 0, 0.018, 0.004, 0.004, P.target);
    p.addBox("target", 0, 0.030, 0, 0.004, 0.004, 0.018, P.target);
    p.addCylY("target", 0, 0.062, 0, 0.0016, 0.056, P.targetSoft);
    p.addBox("target", 0, 0.093, 0, 0.005, 0.005, 0.005, P.target);

    // ---- wheels (local coordinates, group carries placement/spin) -------
    p.addWheel("wheel-rl", w.radius, w.width);
    p.addWheel("wheel-rr", w.radius, w.width);
    p.addWheel("wheel-fl", w.radius, w.width);
    p.addWheel("wheel-fr", w.radius, w.width);

    return {
      parts: p.parts,
      interfaces: cfg.interfaces,
      wheelCenters: {
        rl: [w.rearX, w.radius, -w.z],
        rr: [w.rearX, w.radius, w.z],
        fl: [w.frontX, w.radius, -w.z],
        fr: [w.frontX, w.radius, w.z]
      },
      gimbalPivot: [0.155, 0.195, 0],
      target: [cfg.demo.targetX, cfg.demo.targetY, cfg.demo.targetZ],
      shadows: [
        { x: 0, z: 0, sx: 0.245, sz: 0.140, a: 0.42 },
        { x: w.rearX, z: -w.z, sx: 0.060, sz: 0.050, a: 0.34 },
        { x: w.rearX, z: w.z, sx: 0.060, sz: 0.050, a: 0.34 },
        { x: w.frontX, z: -w.z, sx: 0.060, sz: 0.050, a: 0.30 },
        { x: w.frontX, z: w.z, sx: 0.060, sz: 0.050, a: 0.30 }
      ]
    };
  }

  C.ToyCar = { build: build };
})(window.AEVUM.CAD);
