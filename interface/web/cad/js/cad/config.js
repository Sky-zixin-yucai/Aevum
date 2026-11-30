/* Single source of truth for v1 dimensions, interface anchors and explode groups. */
(function (C) {
  "use strict";

  C.config = {
    name: "AUTO CAT CHASER v1",
    dimensions: {
      length: 0.400,
      width: 0.260,
      height: 0.200,
      wheelbase: 0.250,
      track: 0.190,
      wheelDiameter: 0.100,
      wheelWidth: 0.040
    },
    wheel: {
      radius: 0.050,
      width: 0.040,
      rearX: -0.125,
      frontX: 0.125,
      z: 0.095
    },
    body: {
      deckY: 0.105,
      deckLength: 0.330,
      deckWidth: 0.178,
      deckThickness: 0.010
    },
    interfaces: [
      { id: "H1", name: "后轴双电机", note: "2× 25GA370 · 12V 370 rpm · 编码器", p: [-0.125, 0.070, 0.000] },
      { id: "H2", name: "电池托盘", note: "3S 5200mAh · 137×37×30 mm", p: [-0.040, 0.132, 0.000] },
      { id: "H3", name: "控制器舱", note: "AT8236 + ESP32-C3 + 5V BEC", p: [0.072, 0.142, 0.000] },
      { id: "H4", name: "视觉云台", note: "K210 / 2 轴舵机 · 高 200 mm", p: [0.150, 0.192, 0.000] },
      { id: "H5", name: "急停", note: "Ø16 mm · 车尾可触及", p: [-0.172, 0.145, 0.000] },
      { id: "H6", name: "侧边线槽", note: "15×15 mm · 左右各一", p: [0.000, 0.125, 0.096] },
      { id: "H7", name: "前转向舵机", note: "MG995 · 40.7×19.7×42.9 mm", p: [0.108, 0.095, 0.000] },
      { id: "H8", name: "前后保险杠", note: "高 50 mm · 防撞条", p: [0.190, 0.085, 0.000] }
    ],
    explode: {
      wheels: [0.00, 0.00, 0.13],
      body: [0.00, 0.09, 0.00],
      electronics: [0.00, 0.13, 0.00],
      gimbal: [0.10, 0.12, 0.00],
      bumpers: [0.12, 0.03, 0.00],
      servo: [0.05, 0.09, 0.00]
    },
    demo: {
      chaseSeconds: 18,
      targetRadius: 0.026,
      targetX: 0.335,
      targetY: 0.060,
      targetZ: 0.050
    }
  };
})(window.AEVUM.CAD);
