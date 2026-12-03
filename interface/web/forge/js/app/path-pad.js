/* 路径控制按钮：只把动作参数交给内核，不在页面积分或改位姿。 */
(function () {
  "use strict";

  const api = window.AEVUM_FORGE;
  const pad = document.getElementById("pathPad");
  if (!api || !pad) return;

  const SPEED = 0.30;
  const TOL = 0.01;
  const R = 0.50;

  function toast(msg) {
    const F = window.AEVUM && window.AEVUM.FORGE;
    if (F && F.ui && F.ui.toast) F.ui.toast.show(msg);
  }

  function currentPose() {
    const doc = api.getState().document || {};
    const pose = doc.pose || {};
    return {
      x: Number(pose.x) || 0,
      z: Number(pose.z) || 0,
      yaw: Number(pose.yaw) || 0
    };
  }

  function base(kind) {
    return { kind: kind, speed: SPEED, tol: TOL, timeout: 0 };
  }

  function line() {
    const p = currentPose();
    const dx = Math.cos(p.yaw);
    const dz = -Math.sin(p.yaw);
    return Object.assign(base(1), {
      x0: p.x, z0: p.z,
      x1: p.x + dx, z1: p.z + dz
    });
  }

  function arc(direction, sweep) {
    const p = currentPose();
    const dx = Math.cos(p.yaw);
    const dz = -Math.sin(p.yaw);
    const cx = p.x + direction * -dz * R;
    const cz = p.z + direction * dx * R;
    const a0 = Math.atan2(p.z - cz, p.x - cx);
    return Object.assign(base(2), {
      cx: cx, cz: cz, r: R, a0: a0,
      sweep: direction * sweep
    });
  }

  function run(params) {
    if (!api.getState().bridge.online) {
      toast("桥接未连接：先点 KERNEL 连接");
      return;
    }
    try {
      if (params.kind === 1) api.runLine(params);
      else api.runArc(params);
    } catch (e) {
      toast(e.message || "路径命令失败");
    }
  }

  pad.addEventListener("click", function (event) {
    const button = event.target.closest("[data-path]");
    if (!button) return;
    const action = button.getAttribute("data-path");
    if (action === "line") run(line());
    else if (action === "left") run(arc(1, Math.PI / 2));
    else if (action === "right") run(arc(-1, Math.PI / 2));
    else if (action === "circle") run(arc(1, Math.PI * 2));
    button.blur();
  });
})();
