/* Materials are plain data; renderer owns GL uniforms. */
(function (C) {
  "use strict";

  function material(color, roughness, metalness, emissive, alpha) {
    return {
      color: color,
      roughness: roughness === undefined ? 0.55 : roughness,
      metalness: metalness === undefined ? 0.0 : metalness,
      emissive: emissive === undefined ? 0.0 : emissive,
      alpha: alpha === undefined ? 1.0 : alpha
    };
  }

  C.palette = {
    wood: material([0.62, 0.42, 0.24], 0.68, 0.0, 0.0, 1),
    woodLight: material([0.76, 0.56, 0.34], 0.62, 0.0, 0.0, 1),
    woodDark: material([0.39, 0.25, 0.14], 0.72, 0.0, 0.0, 1),
    metal: material([0.34, 0.37, 0.40], 0.33, 0.72, 0.0, 1),
    metalDark: material([0.15, 0.17, 0.19], 0.42, 0.55, 0.0, 1),
    rubber: material([0.09, 0.10, 0.11], 0.86, 0.0, 0.0, 1),
    rubberSoft: material([0.13, 0.14, 0.15], 0.92, 0.0, 0.0, 1),
    green: material([0.18, 0.36, 0.30], 0.45, 0.15, 0.0, 1),
    greenBright: material([0.30, 0.75, 0.58], 0.35, 0.10, 0.65, 1),
    battery: material([0.14, 0.19, 0.26], 0.40, 0.35, 0.0, 1),
    batteryWrap: material([0.09, 0.12, 0.17], 0.55, 0.15, 0.0, 1),
    amber: material([0.95, 0.58, 0.18], 0.30, 0.10, 1.0, 1),
    amberSoft: material([0.75, 0.42, 0.12], 0.45, 0.0, 0.55, 1),
    red: material([0.82, 0.16, 0.12], 0.38, 0.05, 0.55, 1),
    glass: material([0.22, 0.50, 0.62], 0.08, 0.32, 0.20, 0.34),
    lens: material([0.06, 0.12, 0.16], 0.16, 0.55, 0.35, 1),
    white: material([0.82, 0.86, 0.88], 0.45, 0.0, 0.10, 1),
    cable: material([0.10, 0.11, 0.12], 0.74, 0.0, 0.0, 1),
    target: material([0.28, 0.92, 0.72], 0.20, 0.05, 0.85, 1),
    targetSoft: material([0.18, 0.60, 0.50], 0.35, 0.0, 0.32, 0.55),
    wire: material([0.55, 0.90, 1.00], 0.25, 0.0, 0.8, 0.36),
    shadow: material([0.00, 0.00, 0.00], 0.95, 0.0, 0.0, 0.45)
  };
})(window.AEVUM.CAD);
