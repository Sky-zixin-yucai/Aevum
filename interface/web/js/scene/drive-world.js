/* 旷野驱动页。
   这一页不决定车往哪开：位姿从 /stream 进来，页面只负责俯视机位、读数、
   以及把同一个位姿交给世界渲染器。世界里没有第二套物理、规划和状态机。 */
(function (global) {
  "use strict";

  var canvas = document.getElementById('worldCanvas');
  var MOOD_CN = ['休息', '空闲', '环视', '趋近', '专注', '退避'];
  var MOOD_EN = ['rest', 'idle', 'scan', 'seek', 'work', 'avoid'];
  var MOOD_COLOR = ['#8b98a8', '#7b8899', '#5fc8c0', '#6fd6a8', '#5b9ee8', '#e8834f'];

  var moodEl = document.getElementById('mood');
  var verbEl = document.getElementById('verb');
  var spdEl = document.getElementById('spd');
  var odoEl = document.getElementById('odo');
  var hitsEl = document.getElementById('hits');
  var dot = document.getElementById('dot');
  var linkText = document.getElementById('linkText');

  /* 天上机位：绕焦点转，不跟车头转。 */
  var view = { yaw: -0.62, pitch: 0.88, dist: 30 };
  var focus = [0, 0];
  var pose = null;
  var pendingWorld = null;
  var odometer = 0;
  var lastX = 0;
  var lastZ = 0;
  var hasLast = false;

  global.AEVUM_WORLD_CAMERA = function () {
    var horiz = Math.cos(view.pitch) * view.dist;
    var lift = Math.sin(view.pitch) * view.dist;
    var lx = focus[0];
    var lz = focus[1];
    var eyeY = (pose ? pose.y : 0) + lift;
    return {
      position: [lx + Math.sin(view.yaw) * horiz, eyeY, lz + Math.cos(view.yaw) * horiz],
      target: [lx, (pose ? pose.y : 0) + 0.9, lz],
      fov: 52 * Math.PI / 180,
      width: canvas.width,
      height: canvas.height
    };
  };

  function sizeCanvas() {
    /* 按设备像素比出图，否则高分屏上整幅画被放大，看着一直是虚的。 */
    var dpr = Math.min(global.devicePixelRatio || 1, 1.5);
    var w = Math.max(1, Math.round(global.innerWidth * dpr));
    var h = Math.max(1, Math.round(global.innerHeight * dpr));
    if (canvas.width === w && canvas.height === h) return;
    canvas.width = w;
    canvas.height = h;
    if (global.AEVUM_WORLD_RENDERER) global.AEVUM_WORLD_RENDERER.resize(w, h);
  }
  sizeCanvas();
  global.addEventListener('resize', sizeCanvas);

  /* ---------- 机位拖拽 ---------- */
  var dragging = false, px = 0, py = 0;
  canvas.addEventListener('pointerdown', function (e) { dragging = true; px = e.clientX; py = e.clientY; });
  global.addEventListener('pointerup', function () { dragging = false; });
  global.addEventListener('pointermove', function (e) {
    if (!dragging) return;
    view.yaw -= (e.clientX - px) * 0.005;
    view.pitch = Math.max(0.34, Math.min(1.42, view.pitch - (e.clientY - py) * 0.004));
    px = e.clientX; py = e.clientY;
  });
  global.addEventListener('wheel', function (e) {
    view.dist = Math.max(7, Math.min(52, view.dist + e.deltaY * 0.014));
  }, { passive: true });

  /* ---------- 连接 ---------- */
  function connect() {
    var proto = global.location.protocol === 'https:' ? 'wss:' : 'ws:';
    var ws;
    try {
      ws = new WebSocket(proto + '//' + global.location.host + '/stream');
    } catch (err) {
      setTimeout(connect, 900);
      return;
    }
    ws.onopen = function () {
      dot.classList.add('on');
      linkText.textContent = 'wait · core';
    };
    ws.onclose = function () {
      coreDown(global.AEVUM_WORLD_RENDERER, 'lost · retry');
      setTimeout(connect, 900);
    };
    ws.onmessage = function (ev) {
      var msg;
      try { msg = JSON.parse(ev.data); } catch (err) { return; }
      var renderer = global.AEVUM_WORLD_RENDERER;
      if (msg.type === 'core') {
        if (msg.state === 'running') {
          coreLive = true;
          dot.classList.add('on');
          linkText.textContent = 'live';
        } else {
          coreDown(renderer, msg.state === 'exited' ? 'core gone' : 'no core');
        }
        return;
      }
      if (msg.type === 'world') {
        pendingWorld = msg.obs || [];
        if (renderer && renderer.setObstacles) { renderer.setObstacles(pendingWorld); pendingWorld = null; }
        return;
      }
      if (msg.type !== 'pose') return;
      apply(renderer, msg);
    };
  }

  /* 核不在跑的时候，画面上不该有车。core 状态说了算：
     running 才接受位姿，其它一律把车撤掉。 */
  var coreLive = false;

  function coreDown(renderer, text) {
    coreLive = false;
    pose = null;
    global.__pose = null;
    hasLast = false;
    dot.classList.remove('on');
    linkText.textContent = text;
    if (renderer && renderer.hideVehicle) renderer.hideVehicle();
    moodEl.textContent = '无核';
    verbEl.textContent = 'no core';
    moodEl.style.color = '#7a7f88';
    spdEl.textContent = '—';
    odoEl.textContent = '—';
    hitsEl.textContent = '—';
    odometer = 0;
  }

  function apply(renderer, msg) {
    if (!coreLive) return;
    var mood = MOOD_EN.indexOf(msg.mood);
    if (mood >= 0) {
      moodEl.textContent = MOOD_CN[mood];
      verbEl.textContent = msg.mood;
      moodEl.style.color = MOOD_COLOR[mood];
    }
    spdEl.textContent = Number(msg.v || 0).toFixed(2);
    hitsEl.textContent = msg.hits == null ? 0 : msg.hits;

    if (hasLast) {
      var dx = msg.x - lastX;
      var dz = msg.z - lastZ;
      odometer += Math.sqrt(dx * dx + dz * dz);
      odoEl.textContent = odometer.toFixed(1);
    }
    lastX = msg.x; lastZ = msg.z; hasLast = true;

    var ground = renderer && renderer.heightAt ? renderer.heightAt(msg.x, msg.z) : 0;
    /* 核的 head 从 +x 轴起算，模型车头朝 +z，差一个四分之一圈。 */
    var yaw = Math.PI / 2 - msg.h;
    pose = { x: msg.x, z: msg.z, y: ground, yaw: yaw };
    global.__pose = pose;
    if (renderer && renderer.setVehicle) {
      renderer.setVehicle(msg.x, msg.z, yaw, msg.v);
    }
  }

  /* ---------- 跟随 ---------- */
  var focusReady = false;
  function follow() {
    global.requestAnimationFrame(follow);
    if (!pose) return;
    if (!focusReady) { focus[0] = pose.x; focus[1] = pose.z; focusReady = true; }
    focus[0] += (pose.x - focus[0]) * 0.09;
    focus[1] += (pose.z - focus[1]) * 0.09;
  }

  sizeCanvas();
  connect();
  global.requestAnimationFrame(follow);

  /* 渲染器就绪后补一次尺寸与石头。 */
  var wait = global.setInterval(function () {
    var renderer = global.AEVUM_WORLD_RENDERER;
    if (!renderer) return;
    global.clearInterval(wait);
    renderer.resize(canvas.width, canvas.height);
    if (pendingWorld) {
      if (renderer.setObstacles) renderer.setObstacles(pendingWorld);
      pendingWorld = null;
    }
    /* 车用仓库里那台 toy_offroad，替身只在它加载失败时留着。 */
    if (global.AEVUM_GLTF && renderer.setVehicleParts) {
      global.AEVUM_GLTF.load('models/vehicle/toy_offroad.gltf').then(function (parts) {
        renderer.setVehicleParts(parts);
      }).catch(function (err) {
        global.console.warn('[drive] 车辆模型没读进来，先用替身', err);
      });
    }
  }, 80);
})(window);
