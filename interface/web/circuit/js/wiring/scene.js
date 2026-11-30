/* Wiring scene data. Geometry is meters; all pins live here, not in the kernel.
   This is a bench-style wiring diagram, not a scale model of the vehicle:
   modules are spread out so every net can be traced without hiding a pin. */
(function (C) {
  "use strict";

  const M = {
    base:      { color: [0.062, 0.075, 0.082], roughness: 0.84, metalness: 0.10, emissive: 0.0, alpha: 1 },
    baseEdge:  { color: [0.16, 0.20, 0.22], roughness: 0.58, metalness: 0.35, emissive: 0.0, alpha: 1 },
    pcbGreen:  { color: [0.045, 0.215, 0.140], roughness: 0.56, metalness: 0.12, emissive: 0.05, alpha: 1 },
    pcbRed:    { color: [0.52, 0.095, 0.070], roughness: 0.52, metalness: 0.10, emissive: 0.04, alpha: 1 },
    pcbBlue:   { color: [0.070, 0.200, 0.400], roughness: 0.52, metalness: 0.10, emissive: 0.03, alpha: 1 },
    chip:      { color: [0.050, 0.052, 0.055], roughness: 0.70, metalness: 0.35, emissive: 0.0, alpha: 1 },
    metal:     { color: [0.72, 0.76, 0.78], roughness: 0.28, metalness: 0.82, emissive: 0.03, alpha: 1 },
    metalDark: { color: [0.26, 0.29, 0.31], roughness: 0.40, metalness: 0.65, emissive: 0.0, alpha: 1 },
    gold:      { color: [0.98, 0.76, 0.32], roughness: 0.26, metalness: 0.85, emissive: 0.10, alpha: 1 },
    red:       { color: [0.82, 0.10, 0.07], roughness: 0.46, metalness: 0.18, emissive: 0.08, alpha: 1 },
    battery:   { color: [0.12, 0.28, 0.55], roughness: 0.46, metalness: 0.22, emissive: 0.03, alpha: 1 },
    servo:     { color: [0.12, 0.32, 0.44], roughness: 0.50, metalness: 0.22, emissive: 0.03, alpha: 1 },
    white:     { color: [0.84, 0.88, 0.86], roughness: 0.58, metalness: 0.05, emissive: 0.0, alpha: 1 },
    black:     { color: [0.025, 0.030, 0.036], roughness: 0.80, metalness: 0.10, emissive: 0.0, alpha: 1 },
    header:    { color: [0.060, 0.065, 0.070], roughness: 0.70, metalness: 0.30, emissive: 0.0, alpha: 1 }
  };

  const pins = {};
  const components = [];
  const parts = [];
  const list = new window.AEVUM.CAD.PartList();

  function pin(name, comp, x, y, z, label) {
    pins[name] = { name: name, comp: comp, p: [x, y, z], label: label };
  }

  function component(name, label, p, kind) {
    components.push({ name: name, label: label, p: p, kind: kind || "module" });
  }

  function marker(name) {
    const p = pins[name].p;
    list.addBox("base", p[0], p[1], p[2], 0.0042, 0.0016, 0.0042, M.gold, null, true);
  }

  // ---- bench plate: a dark insulated carrier with a raised edge ----
  list.addBox("base", 0, 0.004, 0, 0.84, 0.008, 0.64, M.base);
  list.addBox("base", 0, 0.010, -0.318, 0.84, 0.004, 0.008, M.baseEdge);
  list.addBox("base", 0, 0.010, 0.318, 0.84, 0.004, 0.008, M.baseEdge);
  list.addBox("base", -0.418, 0.010, 0, 0.008, 0.004, 0.64, M.baseEdge);
  list.addBox("base", 0.418, 0.010, 0, 0.008, 0.004, 0.64, M.baseEdge);
  // four corner pads, useful for camera orientation
  list.addBox("base", -0.390, 0.014, -0.290, 0.020, 0.002, 0.020, M.metalDark);
  list.addBox("base", 0.390, 0.014, -0.290, 0.020, 0.002, 0.020, M.metalDark);
  list.addBox("base", -0.390, 0.014, 0.290, 0.020, 0.002, 0.020, M.metalDark);
  list.addBox("base", 0.390, 0.014, 0.290, 0.020, 0.002, 0.020, M.metalDark);

  // ---- ESP32-C3 SuperMini: left bank, two 8-pin rows ----
  list.addBox("base", -0.250, 0.016, -0.020, 0.120, 0.008, 0.080, M.pcbGreen);
  list.addBox("base", -0.250, 0.022, -0.015, 0.038, 0.004, 0.030, M.metal);
  list.addBox("base", -0.306, 0.018, -0.028, 0.008, 0.010, 0.062, M.header);
  list.addBox("base", -0.194, 0.018, -0.028, 0.008, 0.010, 0.062, M.header);
  list.addBox("base", -0.312, 0.024, 0.025, 0.014, 0.006, 0.010, M.metal);
  list.addBox("base", -0.250, 0.025, 0.008, 0.012, 0.002, 0.006, M.white);

  const espLeft = ["5V", "GND", "3V3", "IO4", "IO3", "IO2", "IO1", "IO0"];
  const espRight = ["IO5", "IO6", "IO7", "IO8", "IO9", "IO10", "IO20", "IO21"];
  const espNames = ["esp_5v", "esp_gnd1", "esp_3v3", "esp_gpio4", "esp_gpio3", "esp_gpio2",
    "esp_gpio1", "esp_gpio0", "esp_gpio5", "esp_gpio6", "esp_gpio7", "esp_gpio8",
    "esp_gpio9", "esp_gpio10", "esp_gpio20", "esp_gpio21"];
  espLeft.forEach(function (label, i) {
    pin(espNames[i], "esp", -0.312, 0.026, -0.056 + i * 0.008, label);
  });
  espRight.forEach(function (label, i) {
    pin(espNames[8 + i], "esp", -0.188, 0.026, -0.056 + i * 0.008, label);
  });
  component("esp", "ESP32-C3 SuperMini", [-0.250, 0.046, -0.020], "mcu");

  // ---- AT8236 dual H-bridge: center, two 8-pin rows ----
  list.addBox("base", 0.000, 0.016, 0.000, 0.140, 0.008, 0.100, M.pcbRed);
  list.addBox("base", 0.000, 0.022, 0.000, 0.030, 0.004, 0.026, M.chip);
  list.addBox("base", -0.038, 0.022, 0.016, 0.024, 0.004, 0.018, M.chip);
  list.addBox("base", 0.038, 0.022, -0.016, 0.024, 0.004, 0.018, M.chip);
  list.addCylZ("base", -0.040, 0.028, -0.036, 0.008, 0.006, M.metalDark);
  list.addCylZ("base", 0.042, 0.028, 0.036, 0.008, 0.006, M.metalDark);
  list.addBox("base", -0.074, 0.018, 0.000, 0.008, 0.010, 0.084, M.header);
  list.addBox("base", 0.074, 0.018, 0.000, 0.008, 0.010, 0.084, M.header);

  const atLeft = ["PWMA", "AIN2", "AIN1", "STBY", "BIN1", "BIN2", "PWMB", "GND"];
  const atRight = ["VM", "VCC", "GND", "AO1", "AO2", "BO2", "BO1", "GND"];
  const atLeftNames = ["at_pwma", "at_ain2", "at_ain1", "at_stby", "at_bin1", "at_bin2", "at_pwmb", "at_gnd_l"];
  const atRightNames = ["at_vm", "at_vcc", "at_gnd_r", "at_ao1", "at_ao2", "at_bo2", "at_bo1", "at_gnd_r2"];
  atLeft.forEach(function (label, i) {
    pin(atLeftNames[i], "at8236", -0.082, 0.026, 0.036 - i * 0.010, label);
  });
  atRight.forEach(function (label, i) {
    pin(atRightNames[i], "at8236", 0.082, 0.026, 0.036 - i * 0.010, label);
  });
  component("at8236", "AT8236 双路驱动", [0.000, 0.048, 0.000], "driver");

  // ---- 5V 3A BEC: top-left ----
  list.addBox("base", -0.250, 0.017, -0.180, 0.080, 0.010, 0.045, M.pcbBlue);
  list.addBox("base", -0.250, 0.023, -0.180, 0.026, 0.004, 0.022, M.chip);
  list.addCylZ("base", -0.276, 0.026, -0.164, 0.009, 0.008, M.metalDark);
  pin("bec_in_plus", "bec", -0.290, 0.028, -0.208, "IN+");
  pin("bec_in_minus", "bec", -0.270, 0.028, -0.208, "IN-");
  pin("bec_out_plus", "bec", -0.230, 0.028, -0.208, "OUT+");
  pin("bec_out_minus", "bec", -0.210, 0.028, -0.208, "OUT-");
  component("bec", "5V 3A BEC", [-0.250, 0.040, -0.180], "bec");

  // ---- 3S battery: top-right ----
  list.addBox("base", 0.170, 0.024, -0.200, 0.180, 0.028, 0.060, M.battery);
  list.addBox("base", 0.170, 0.039, -0.200, 0.120, 0.003, 0.040, M.black);
  list.addBox("base", 0.094, 0.036, -0.200, 0.014, 0.008, 0.050, M.metalDark);
  pin("bat_plus", "battery", 0.072, 0.034, -0.214, "BAT+");
  pin("bat_minus", "battery", 0.072, 0.034, -0.186, "BAT-");
  component("battery", "3S 5200mAh", [0.170, 0.050, -0.200], "battery");

  // ---- 25GA370 A + encoder: bottom-left ----
  list.addCylX("base", -0.300, 0.036, 0.160, 0.020, 0.075, M.metal);
  list.addBox("base", -0.252, 0.036, 0.160, 0.030, 0.036, 0.036, M.metalDark);
  list.addBox("base", -0.300, 0.062, 0.160, 0.060, 0.006, 0.040, M.pcbGreen);
  list.addBox("base", -0.300, 0.066, 0.150, 0.020, 0.004, 0.012, M.chip);
  pin("motor_a_p", "motor_a", -0.365, 0.030, 0.150, "M+");
  pin("motor_a_n", "motor_a", -0.365, 0.030, 0.174, "M-");
  pin("enc_a_vcc", "enc_a", -0.337, 0.066, 0.145, "VCC");
  pin("enc_a_gnd", "enc_a", -0.337, 0.066, 0.155, "GND");
  pin("enc_a_a", "enc_a", -0.337, 0.066, 0.165, "A");
  pin("enc_a_b", "enc_a", -0.337, 0.066, 0.175, "B");
  component("motor_a", "25GA370 A", [-0.300, 0.074, 0.160], "motor");

  // ---- 25GA370 B + encoder: bottom-right ----
  list.addCylX("base", 0.300, 0.036, 0.160, 0.020, 0.075, M.metal);
  list.addBox("base", 0.252, 0.036, 0.160, 0.030, 0.036, 0.036, M.metalDark);
  list.addBox("base", 0.300, 0.062, 0.160, 0.060, 0.006, 0.040, M.pcbGreen);
  list.addBox("base", 0.300, 0.066, 0.150, 0.020, 0.004, 0.012, M.chip);
  pin("motor_b_p", "motor_b", 0.365, 0.030, 0.150, "M+");
  pin("motor_b_n", "motor_b", 0.365, 0.030, 0.174, "M-");
  pin("enc_b_vcc", "enc_b", 0.337, 0.066, 0.145, "VCC");
  pin("enc_b_gnd", "enc_b", 0.337, 0.066, 0.155, "GND");
  pin("enc_b_a", "enc_b", 0.337, 0.066, 0.165, "A");
  pin("enc_b_b", "enc_b", 0.337, 0.066, 0.175, "B");
  component("motor_b", "25GA370 B", [0.300, 0.074, 0.160], "motor");

  // ---- MG995 steering servo: bottom-center ----
  list.addBox("base", 0.000, 0.035, 0.215, 0.080, 0.050, 0.042, M.servo);
  list.addBox("base", 0.000, 0.060, 0.215, 0.018, 0.006, 0.030, M.metal);
  list.addCylY("base", 0.000, 0.070, 0.215, 0.008, 0.010, M.metalDark);
  pin("servo_pwm", "servo", -0.048, 0.040, 0.205, "PWM");
  pin("servo_plus", "servo", -0.048, 0.040, 0.215, "+5V");
  pin("servo_minus", "servo", -0.048, 0.040, 0.225, "GND");
  component("servo", "MG995 舵机", [0.000, 0.078, 0.215], "servo");

  // ---- E-stop: right side, normally closed ----
  list.addCylY("base", 0.330, 0.022, -0.010, 0.024, 0.020, M.metalDark);
  list.addCylY("base", 0.330, 0.038, -0.010, 0.026, 0.016, M.red);
  pin("estop_in", "estop", 0.300, 0.044, -0.025, "IN");
  pin("estop_out", "estop", 0.300, 0.044, 0.005, "OUT");
  component("estop", "E-STOP 常闭", [0.330, 0.056, -0.010], "estop");

  // ---- host / x86 console: top edge ----
  list.addBox("base", 0.000, 0.016, -0.300, 0.160, 0.012, 0.060, M.black);
  list.addBox("base", 0.000, 0.023, -0.300, 0.100, 0.002, 0.036, M.pcbBlue);
  list.addBox("base", 0.000, 0.028, -0.300, 0.030, 0.004, 0.012, M.metalDark);
  pin("host_tx", "host", -0.050, 0.026, -0.272, "TX");
  pin("host_rx", "host", 0.000, 0.026, -0.272, "RX");
  pin("host_gnd", "host", 0.050, 0.026, -0.272, "GND");
  component("host", "x86 / 宿主", [0.000, 0.040, -0.300], "host");

  // ---- VBAT divider: 30k top / 10k bottom ----
  list.addBox("base", -0.130, 0.016, -0.150, 0.050, 0.006, 0.040, M.pcbBlue);
  list.addBox("base", -0.142, 0.021, -0.150, 0.012, 0.004, 0.018, M.metalDark);
  list.addBox("base", -0.118, 0.021, -0.150, 0.012, 0.004, 0.018, M.metalDark);
  pin("div_top", "div", -0.103, 0.022, -0.165, "30k");
  pin("div_mid", "div", -0.103, 0.022, -0.150, "ADC");
  pin("div_gnd", "div", -0.103, 0.022, -0.135, "10k");
  component("div", "VBAT 分压 30k/10k", [-0.130, 0.034, -0.150], "divider");

  Object.keys(pins).forEach(marker);

  function wire(a, b, height) {
    const p = pins[a].p;
    const q = pins[b].p;
    return [p, [p[0], height, p[2]], [q[0], height, p[2]], [q[0], height, q[2]], q];
  }

  function lane(i) {
    return 0.055 + i * 0.0018;
  }

  // A real electrical node with more than two endpoints is drawn as one hub
  // with branches, not as an arbitrary daisy chain. This keeps a selected net
  // readable instead of turning every endpoint pair into a long diagonal cable.
  function star(hub, endpoints, height) {
    return endpoints.map(function (name) {
      const q = pins[name].p;
      return [[hub[0], height, hub[2]], [q[0], height, hub[2]],
        [q[0], height, q[2]], q];
    });
  }

  function n(id, name, color, desc, wires, endpoints, hub) {
    return { id: id, name: name, color: color, desc: desc, wires: wires, endpoints: endpoints, hub: hub || null };
  }

  const nets = [
    n("VBAT_RAW", "VBAT 原始", [0.96, 0.24, 0.18],
      "电池正极 → 急停常闭。急停断开后，VM 与 BEC 输入都失电。",
      [wire("bat_plus", "estop_in", lane(0))], ["bat_plus", "estop_in"]),
    n("VBAT_SW", "VBAT 急停后", [1.00, 0.46, 0.12],
      "急停输出 → AT8236 VM / BEC IN+ / 分压上端。检查 VM 与 GND 不短路。",
      star([0.100, lane(1), -0.095], ["estop_out", "at_vm", "bec_in_plus", "div_top"], lane(1)),
      ["estop_out", "at_vm", "bec_in_plus", "div_top"], [0.100, lane(1), -0.095]),
    n("GND", "公共 GND", [0.48, 0.54, 0.58],
      "电池负极、BEC、ESP32、AT8236、舵机、编码器、宿主全部共地。",
      star([-0.220, lane(2), -0.085], ["bat_minus", "bec_in_minus", "bec_out_minus", "esp_gnd1",
        "at_gnd_l", "at_gnd_r", "servo_minus", "enc_a_gnd", "enc_b_gnd", "div_gnd", "host_gnd"], lane(2)),
      ["bat_minus", "bec_in_minus", "bec_out_minus", "esp_gnd1", "at_gnd_l", "at_gnd_r",
       "servo_minus", "enc_a_gnd", "enc_b_gnd", "div_gnd", "host_gnd"], [-0.220, lane(2), -0.085]),
    n("5V", "5V 舵机/逻辑", [1.00, 0.66, 0.18],
      "BEC 5V → ESP32 5V / MG995 +。舵机堵转电流大，BEC 前并 1000µF。",
      star([-0.200, lane(3), -0.190], ["bec_out_plus", "esp_5v", "servo_plus"], lane(3)),
      ["bec_out_plus", "esp_5v", "servo_plus"], [-0.200, lane(3), -0.190]),
    n("3V3", "3V3 逻辑", [0.95, 0.84, 0.22],
      "ESP32 3V3 → AT8236 VCC / PWMA / PWMB / 编码器 VCC。PWMA/B 接高，AIN/BIN 做 PWM。",
      star([-0.230, lane(4), -0.085], ["esp_3v3", "at_vcc", "at_pwma", "at_pwmb",
        "enc_a_vcc", "enc_b_vcc"], lane(4)),
      ["esp_3v3", "at_vcc", "at_pwma", "at_pwmb", "enc_a_vcc", "enc_b_vcc"], [-0.230, lane(4), -0.085]),
    n("VBAT_SENSE", "VBAT 采样", [0.66, 0.42, 1.00],
      "分压中点 → GPIO4。12.6V 时约 3.15V；不能把电池直接接 IO4。",
      [wire("div_mid", "esp_gpio4", lane(5))], ["div_mid", "esp_gpio4"]),
    n("MOTOR_A_OUT", "电机 A 功率", [0.20, 0.56, 1.00],
      "AT8236 AO1/AO2 → 电机 A。先断开电机，测 AO1/AO2 不短路。",
      [wire("at_ao1", "motor_a_p", lane(6)), wire("at_ao2", "motor_a_n", lane(6))],
      ["at_ao1", "at_ao2", "motor_a_p", "motor_a_n"]),
    n("MOTOR_B_OUT", "电机 B 功率", [0.16, 0.80, 0.92],
      "AT8236 BO1/BO2 → 电机 B。A/B 电机转向相反时，交换任一组 M+/M-。",
      [wire("at_bo1", "motor_b_p", lane(7)), wire("at_bo2", "motor_b_n", lane(7))],
      ["at_bo1", "at_bo2", "motor_b_p", "motor_b_n"]),
    n("MOTOR_CTRL", "电机控制", [0.24, 0.90, 0.46],
      "IO0/1 → AIN1/2，IO5/6 → BIN1/2。PWMA/PWMB 已接 3V3，只由 AIN/BIN 出 PWM。",
      [wire("esp_gpio0", "at_ain1", lane(8)), wire("esp_gpio1", "at_ain2", lane(8)),
       wire("esp_gpio5", "at_bin1", lane(8)), wire("esp_gpio6", "at_bin2", lane(8))],
      ["esp_gpio0", "esp_gpio1", "esp_gpio5", "esp_gpio6", "at_ain1", "at_ain2", "at_bin1", "at_bin2"]),
    n("STBY", "STBY 使能", [1.00, 0.32, 0.62],
      "IO7 → AT8236 STBY。超时/拒绝/急停时固件先拉低 STBY，再停 PWM。",
      [wire("esp_gpio7", "at_stby", lane(9))], ["esp_gpio7", "at_stby"]),
    n("SERVO", "舵机 PWM", [1.00, 0.72, 0.26],
      "IO10 → MG995 信号。50Hz / 500–2500µs；3.3V 信号边沿可能不够，必要时加 5V 缓冲。",
      [wire("esp_gpio10", "servo_pwm", lane(10))], ["esp_gpio10", "servo_pwm"]),
    n("ENC_A", "编码器 A", [0.58, 0.82, 0.34],
      "IO2/IO3 ← 编码器 A 的 A/B。IO2 是 strapping，必须 10k 上拉。",
      [wire("esp_gpio2", "enc_a_a", lane(11)), wire("esp_gpio3", "enc_a_b", lane(11))],
      ["esp_gpio2", "esp_gpio3", "enc_a_a", "enc_a_b"]),
    n("ENC_B", "编码器 B", [0.32, 0.60, 0.96],
      "IO8/IO9 ← 编码器 B 的 A/B。IO8/9 是 strapping，复位时必须为高，否则可能进下载模式。",
      [wire("esp_gpio8", "enc_b_a", lane(12)), wire("esp_gpio9", "enc_b_b", lane(12))],
      ["esp_gpio8", "esp_gpio9", "enc_b_a", "enc_b_b"]),
    n("UART", "UART 链路", [0.38, 0.94, 0.80],
      "宿主 TX → IO20，宿主 RX ← IO21，共地；3.3V 电平，交叉接。",
      [wire("host_tx", "esp_gpio20", lane(13)), wire("host_rx", "esp_gpio21", lane(13))],
      ["host_tx", "host_rx", "esp_gpio20", "esp_gpio21"])
  ];

  // Cables are thin cylinders, one segment per route leg. The line renderer is
  // kept as a crisp highlight on top of the selected net.
  function tube(net, a, b) {
    const dx = b[0] - a[0];
    const dy = b[1] - a[1];
    const dz = b[2] - a[2];
    const len = Math.hypot(dx, dy, dz);
    if (len < 1e-5) return;
    const mid = [(a[0] + b[0]) / 2, (a[1] + b[1]) / 2, (a[2] + b[2]) / 2];
    const axis = [-dy, dx, 0];
    let rot;
    if (Math.hypot(axis[0], axis[1]) < 1e-6) rot = window.AEVUM.FORGE.math.axisAngle([1, 0, 0], Math.PI);
    else rot = window.AEVUM.FORGE.math.axisAngle(axis, Math.acos(Math.max(-1, Math.min(1, dz / len))));
    net.tubes.push({
      kind: "cylZ", group: "wire", pos: mid, size: [0.0044, 0.0044, len], rot: rot,
      material: net.material
    });
  }

  nets.forEach(function (net) {
    net.material = {
      color: net.color, roughness: 0.44, metalness: 0.28, emissive: 0.10, alpha: 1
    };
    net.dimMaterial = {
      color: net.color, roughness: 0.50, metalness: 0.20, emissive: 0.02, alpha: 0.04
    };
    net.tubes = [];
    net.wires.forEach(function (pts) {
      for (let i = 0; i < pts.length - 1; i++) tube(net, pts[i], pts[i + 1]);
    });
    net.marks = net.endpoints.map(function (name) {
      const p = pins[name].p;
      return {
        kind: "cylY", group: "wire", pos: [p[0], p[1] + 0.003, p[2]],
        size: [0.010, 0.010, 0.003], material: net.material
      };
    });
    if (net.hub) {
      net.tubes.push({
        kind: "cylY", group: "wire",
        pos: [net.hub[0], net.hub[1], net.hub[2]],
        size: [0.018, 0.018, 0.005], material: net.material
      });
    }
  });

  C.scene = {
    material: M,
    parts: list.parts,
    pins: pins,
    components: components,
    nets: nets
  };

  C.checks = [
    "上电前：VM 对 GND、5V 对 GND、3V3 对 GND 均不短路",
    "急停常闭：按下后 VM 与 BEC 输入都失电",
    "PWMA/PWMB 接 3V3，AIN/BIN 才做 PWM；不要同时驱动两套",
    "IO2/IO8/IO9 10k 上拉到 3V3，复位时编码器输出为高",
    "MG995 5V 供电，信号 3.3V 可能边缘；不响应加 5V 缓冲",
    "编码器若 5V 输出，必须分压/缓冲后才能进 ESP32-C3"
  ];
})(window.AEVUM.CIRCUIT);
