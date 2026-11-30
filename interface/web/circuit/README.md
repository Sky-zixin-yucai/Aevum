# AEVUM 3D 接线检查

这是内核之外的接线检查页，用 Forge WebGL + CAD StudioRenderer 显示外部执行器节点的台架接线。它不是内核代码，也不是制造图；内核只提供通用路径/能力帧，引脚和功率接线全部在 `interface/hardware/aevum-actuator-node` 的 port/vehicle 配置里。

## 打开

```bash
cd interface/web
python -m http.server 8777 --bind 127.0.0.1
```

浏览器访问：

```text
http://127.0.0.1:8777/circuit/wiring.html
```

URL 参数：

- `view=hero|power|signal|top|rear`
- `net=<网络ID>`，例如 `?view=top&net=5V`

## 操作

- 左侧 `NETS` 点击任一网络：只显示该网络，导线、端点和端点标签一起高亮；再点一次取消。
- `只显示选中` 可以手动切换隔离显示。
- `HERO / POWER / SIGNAL / TOP / REAR` 切换检查视角。
- `接口标签 / 地面网格 / 导线` 控制显示。
- `截图` 下载当前 WebGL canvas；DOM 标签不会进入下载图，页面 HUD 也不会。
- `全屏` 进入浏览器全屏。

## 网络

`VBAT_RAW`、`VBAT_SW`、`GND`、`5V`、`3V3`、`VBAT_SENSE`、`MOTOR_A_OUT`、`MOTOR_B_OUT`、`MOTOR_CTRL`、`STBY`、`SERVO`、`ENC_A`、`ENC_B`、`UART`，共 14 个。

网络在 3D 中以“总线 + 分支”画法显示：同一电气节点（`VBAT_SW`、`GND`、`5V`、`3V3`）有一个可见的汇流点，分支落到每个端点；成对信号（电机功率、电机控制、编码器、UART）保持两条独立导线，避免把 AO1/AO2 或 TX/RX 画成短路。

## 依赖

- `../forge/js/core/namespace.js`、`math.js`
- `../forge/js/render/gl/shaders.js`、`meshes.js`、`context.js`、`buffers.js`
- `../cad/js/cad/namespace.js`、`palette.js`、`render/studio-shaders.js`、`model/parts.js`、`render/studio-renderer.js`

## 验收

headless Edge 截图命令（本机可用）：

```powershell
msedge --headless --disable-gpu --enable-webgl --use-angle=swiftshader `
  --ignore-gpu-blocklist --window-size=1600,1000 --virtual-time-budget=9000 `
  --user-data-dir=<temp> --screenshot=<png> `
  "http://127.0.0.1:8777/circuit/wiring.html?view=top&net=5V"
```

`RENDER` 行应出现 `TRIS ... PARTS ... NETS 14`，`BADGE` 显示当前网络和端点数。当前证据图在 `docs/hardware/`。

## 边界

- 台架参考，不是 PCB、线束加工图或整机装配图。
- ESP32-C3 引脚、AT8236 模块版本、MG995 3.3V 信号兼容性仍需实测；以 `interface/hardware/aevum-actuator-node/README.md` 的检查项为准。
- 页面只读 3D 数据，不连接内核、串口或 GPIO。
