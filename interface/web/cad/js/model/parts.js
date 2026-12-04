/* Primitive part list. Geometry is data; rendering is studio-renderer.js. */
(function (C) {
  "use strict";

  function PartList() {
    this.parts = [];
  }

  PartList.prototype.addBox = function (group, x, y, z, w, h, d, material, rot, flat) {
    this.parts.push({
      kind: flat ? "flatBox" : "box",
      group: group,
      pos: [x, y, z],
      size: [w, h, d],
      rot: rot || null,
      material: material
    });
  };

  PartList.prototype.addBoxRot = function (group, x, y, z, w, h, d, material, rot) {
    this.addBox(group, x, y, z, w, h, d, material, rot, false);
  };

  PartList.prototype.addCylZ = function (group, x, y, z, r, len, material) {
    this.parts.push({
      kind: "cylZ",
      group: group,
      pos: [x, y, z],
      size: [r * 2, r * 2, len],
      material: material
    });
  };

  PartList.prototype.addCylX = function (group, x, y, z, r, len, material) {
    const M = window.AEVUM.FORGE.math;
    this.parts.push({
      kind: "cylX",
      group: group,
      pos: [x, y, z],
      size: [r * 2, r * 2, len],
      baseRot: M.axisAngle([0, 1, 0], Math.PI / 2),
      material: material
    });
  };

  PartList.prototype.addCylY = function (group, x, y, z, r, len, material) {
    const M = window.AEVUM.FORGE.math;
    this.parts.push({
      kind: "cylY",
      group: group,
      pos: [x, y, z],
      size: [r * 2, r * 2, len],
      baseRot: M.axisAngle([1, 0, 0], Math.PI / 2),
      material: material
    });
  };

  PartList.prototype.addRingZ = function (group, x, y, z, r, material, flat) {
    const M = window.AEVUM.FORGE.math;
    this.parts.push({
      kind: "ring",
      group: group,
      pos: [x, y, z],
      size: [r, r, r],
      baseRot: flat ? M.axisAngle([1, 0, 0], Math.PI / 2) : null,
      material: material
    });
  };

  PartList.prototype.addWheel = function (group, r, width) {
    const M = window.AEVUM.FORGE.math;
    const P = C.palette;

    this.addCylZ(group, 0, 0, 0, r, width, P.rubber);

    // sidewall rings and hub
    this.addRingZ(group, 0, 0, width * 0.48, r * 0.72, P.rubberSoft);
    this.addRingZ(group, 0, 0, -width * 0.48, r * 0.72, P.rubberSoft);
    this.addCylZ(group, 0, 0, width * 0.47, r * 0.24, 0.004, P.metal);
    this.addCylZ(group, 0, 0, -width * 0.47, r * 0.24, 0.004, P.metal);

    // six spokes
    for (let i = 0; i < 6; i++) {
      const a = i * Math.PI / 3;
      const rr = r * 0.58;
      const rot = M.axisAngle([0, 0, 1], a);
      this.addBox(group, Math.cos(a) * rr, Math.sin(a) * rr, 0, r * 0.56, r * 0.10, 0.006,
        P.metalDark, rot);
    }

    // tread blocks
    for (let i = 0; i < 14; i++) {
      const a = i * Math.PI * 2 / 14;
      const rot = M.axisAngle([0, 0, 1], a);
      this.addBox(group, Math.cos(a) * (r + 0.001), Math.sin(a) * (r + 0.001), 0,
        0.006, 0.004, width * 0.94, P.rubber, rot);
    }
  };

  C.PartList = PartList;
})(window.AEVUM.CAD);
