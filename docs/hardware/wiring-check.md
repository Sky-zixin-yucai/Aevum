# 外部执行器节点 3D 接线检查

日期：2026-11-30（历史记录）

> **历史文档。** 本页记录的是 3S + AT8236 + ESP32 执行器桥的旧台架，不是当前采购或接线依据。当前方案已改为 **Fortuna Tiny 单车单板**：ESP32-C3 SuperMini 主控 + ESP-01S 无线协处理器，1S 电池 + TB6612 + N20。以 `docs/kernel/fortuna-tiny.md` 和 `docs/kernel/roadmap.md` 为准。

这是 `interface/web/circuit` 的验收记录，配套外部硬件节点 `interface/hardware/aevum-actuator-node`。目的是在台架阶段用可旋转的 3D 接线图检查“哪个网络连到哪些引脚”，而不是替代万用表或 PCB 设计。

## 结果

- 3D 场景已实际渲染：`RENDER TRIS 34492 · PARTS 126 · NETS 14`（VBAT_SW 选中，只显示该网络）。
- 5V 网络顶视图：`RENDER TRIS 47260 · PARTS 259 · NETS 14`。
- 左侧 14 个网络可点击；选中后自动只显示该网络，端点标签按屏幕位置错行，避免完全叠在一起。
- 视角 `HERO / POWER / SIGNAL / TOP / REAR`、接口标签、地面网格、导线开关、截图和全屏可用。
- 页面完全在内核之外；内核不包含任何 ESP32 引脚、AT8236 或 MG995 代码。

## 证据

VBAT 急停后网络，HERO：

![VBAT_SW HERO](wiring-vbat-sw.png)

5V 网络，TOP：

![5V TOP](wiring-top-5v.png)

电源区域，POWER：

![VBAT_SW POWER](wiring-power.png)

电机控制网络，SIGNAL：

![MOTOR_CTRL SIGNAL](wiring-signal.png)

未选中网络时的整体台架：

![wiring hero](wiring-hero.png)

## 网络与关键检查

| 网络 | 端点 | 检查点 |
|---|---|---|
| `VBAT_RAW` | `BAT+` → `ESTOP IN` | 电池正极只到急停输入端 |
| `VBAT_SW` | `ESTOP OUT`、`AT8236 VM`、`BEC IN+`、分压 `30k` | 急停断开后 VM 与 BEC 都失电 |
| `GND` | 电池 `BAT-`、BEC、ESP32、AT8236、舵机、两路编码器、分压、宿主 | 所有地必须共地；上电前查 VM/GND、5V/GND、3V3/GND 不短路 |
| `5V` | `BEC OUT+`、`ESP32 5V`、`MG995 +` | BEC 5V 3A 对舵机堵转余量偏小；并 1000µF + 0.1µF |
| `3V3` | `ESP32 3V3`、`AT8236 VCC`、`PWMA`、`PWMB`、两路编码器 VCC | PWMA/PWMB 接 3V3，由 AIN/BIN 做 PWM，不能两套同时驱动 |
| `VBAT_SENSE` | 分压中点 → `GPIO4` | 12.6V 约 3.15V；不能把电池直接接 IO4 |
| `MOTOR_A_OUT` | `AO1/AO2` ↔ 电机 A `M+/M-` | 先断电机测 AO1/AO2 不短路；转向反了交换一组 |
| `MOTOR_B_OUT` | `BO1/BO2` ↔ 电机 B `M+/M-` | 同上 |
| `MOTOR_CTRL` | `IO0/IO1` → `AIN1/AIN2`，`IO5/IO6` → `BIN1/BIN2` | 四根是独立信号，不是一根总线 |
| `STBY` | `IO7` → `AT8236 STBY` | 超时/拒绝/急停先拉低 STBY，再停 PWM |
| `SERVO` | `IO10` → `MG995 PWM` | 50Hz / 500–2500µs；3.3V 边沿可能不够，必要时加 5V 缓冲 |
| `ENC_A` | `IO2/IO3` ↔ 编码器 A `A/B` | IO2 是 strapping，10k 上拉；上电时必须为高 |
| `ENC_B` | `IO8/IO9` ↔ 编码器 B `A/B` | IO8/IO9 是 strapping，10k 上拉；IO9 拉低会进下载模式 |
| `UART` | 宿主 `TX` → `IO20`，宿主 `RX` ← `IO21`，共地 | 3.3V 电平，TX/RX 交叉 |

## 硬件节点验收

宿主测试在 WSL 中通过：

```bash
cd /mnt/d/Aevum/interface/hardware/aevum-actuator-node
make test
# ae_node host tests: OK
```

覆盖坏 CRC、RUN 路径电机/舵机/STBY、FAULT 停车、250ms 超时停车、`0x07` 拒绝停车、急停锁存、差速左右轮速差。

ESP-IDF 端口仍未编译验收：本机没有 `idf.py`，ESP32 工具链未安装。`ports/esp32c3/` 是按 ESP-IDF 5.x API 写的参考 port，接实物前必须 `idf.py build` 验证 LEDC/PCNT/ADC 枚举。

## 边界

- 3D 接线页是概念检查图，不是制造图、线束图或 PCB 布局。
- 引脚表仍是参考方案，GPIO2/8/9 上电电平、MG995 3.3V 信号、AT8236 模块具体版本都没有实测确认。
- 急停当前是单极常闭，切 VM 与 BEC 输入；逻辑也会断电。若要保留 x86/ESP32 记录，需要单独 5V 逻辑供电或双极急停。
