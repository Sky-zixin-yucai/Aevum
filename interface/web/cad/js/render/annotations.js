/* Dimension and axis lines. Line geometry only; labels are handled by ui/labels.js. */
(function (C) {
  "use strict";

  function Annotations(buffers) {
    this.buffers = buffers;
  }

  Annotations.prototype.draw = function (vp, options) {
    const y = 0.004;
    const c = [0.42, 0.84, 0.72];
    const dims = [];
    const ticks = [];

    // Overall length.
    dims.push(-0.200, y, 0.135, 0.200, y, 0.135);
    ticks.push(-0.200, y - 0.005, 0.125, -0.200, y + 0.005, 0.145);
    ticks.push(0.200, y - 0.005, 0.125, 0.200, y + 0.005, 0.145);

    // Overall width.
    dims.push(0.205, y, -0.130, 0.205, y, 0.130);
    ticks.push(0.195, y, -0.130, 0.215, y, -0.130);
    ticks.push(0.195, y, 0.130, 0.215, y, 0.130);

    // Overall height.
    dims.push(-0.185, 0, -0.132, -0.185, 0.200, -0.132);
    ticks.push(-0.195, 0, -0.132, -0.175, 0, -0.132);
    ticks.push(-0.195, 0.200, -0.132, -0.175, 0.200, -0.132);

    // Wheel diameter marker.
    dims.push(0.105, 0.004, 0.118, 0.105, 0.104, 0.118);

    if (options.wire) {
      dims.push(-0.200, y, -0.135, 0.200, y, -0.135);
      dims.push(-0.200, y, 0.135, -0.200, y, -0.135);
      dims.push(0.200, y, 0.135, 0.200, y, -0.135);
    }

    this.buffers.drawSegments(dims, vp, c, 0.62);
    this.buffers.drawSegments(ticks, vp, c, 0.86);
  };

  C.Annotations = Annotations;
})(window.AEVUM.CAD);
