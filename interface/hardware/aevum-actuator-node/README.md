# AEVUM 执行器节点 v1（ESP32-C3，历史参考）

> **历史参考（2026-12-02）。** 本目录是“内核 + ESP32 执行器桥”的旧方案，不再作为当前采购、接线或架构依据。当前改为 **Fortuna Tiny 单车单板**：ESP32-C3 SuperMini 主控 + ESP-01S 无线协处理器，内核直接驱动 TB6612/N20。新方案见 `docs/kernel/fortuna-tiny.md` 和 `docs/kernel/roadmap.md`。

这是内核之外的硬件适配器，不是内核驱动。它只做三件事：

1. 用 UART 解析 Aevum 的 `0x05/0x06/0x07` 帧；
2. 把 `0x05` 路径状态映射成舵机 + 后驱电机；
3. 在超时、拒绝、急停时切断 STBY / 电机输出。

内核仍然只提供通用 `LINE/ARC`、`0x05` 字段、`0x07` ACK 和限幅/超时语义；引脚、PWM 频率、舵机脉宽、编码器刻度只在本目录的 port/vehicle 配置里。

## 结构

```
include/ae_hal.h       板级函数表，唯一允许出现“引脚/频率”的抽象入口
include/ae_link.h      A5 5A 帧解析与 CRC
include/ae_vehicle.h   路径 -> 舵机/电机；前轮转向与差速两种可替换 profile
include/ae_devices.h   电机、舵机、编码器组件
include/ae_node.h      组合、超时、急停、ACK 拒绝处理
src/                   与板子无关的实现
ports/esp32c3/         参考板：ESP32-C3 SuperMini + AT8236 + MG995
ports/host/            宿主仿真，不碰真实 GPIO
tests/test_node.c      协议、转向、超时、拒绝、急停、差速测试
```

替换顺序：换车 → 只换 `ae_vehicle_config.kind` 或新写一个 vehicle profile；换板 → 只换 `ports/<board>`；换电机/舵机 → 只换 `ae_devices` 的端口函数。协议和内核字段不变。

## 参考引脚（ESP32-C3 SuperMini）

| GPIO | 方向 | 连接 | 说明 |
|---|---|---|---|
| 0 | 出 | AT8236 AIN1 | 电机 A 方向/PWM |
| 1 | 出 | AT8236 AIN2 | 电机 A 方向/PWM |
| 2 | 入 | 编码器 A 的 A 相 | strapping，10k 上拉到 3V3 |
| 3 | 入 | 编码器 A 的 B 相 | 10k 上拉可选 |
| 4 | 入 | 电池分压中点 | ADC1_CH4，30k/10k 分压 |
| 5 | 出 | AT8236 BIN1 | 电机 B 方向/PWM |
| 6 | 出 | AT8236 BIN2 | 电机 B 方向/PWM |
| 7 | 出 | AT8236 STBY | 低电平待机；急停同时拉低 |
| 8 | 入 | 编码器 B 的 A 相 | strapping，10k 上拉到 3V3；板载蓝灯 |
| 9 | 入 | 编码器 B 的 B 相 | strapping，10k 上拉到 3V3；BOOT |
| 10 | 出 | MG995 信号 | 50 Hz，500–2500 µs |
| 20 | 入 | x86/宿主 UART TX | 3.3V，交叉接 |
| 21 | 出 | x86/宿主 UART RX | 3.3V，交叉接 |

电源与功率：

- 3S 电池 `+` → 急停常闭 → AT8236 `VM` 和 BEC `IN+`；电池 `-` 为公共 GND。
- BEC `5V` → ESP32 `5V`、MG995 `+`；BEC GND → 公共 GND。
- ESP32 `3V3` → AT8236 `VCC`、编码器 VCC、分压上端；AT8236 `PWMA/PWMB` 接 `3V3`，由 AIN/BIN 做 PWM。
- AT8236 `AO1/AO2` → 电机 A，`BO1/BO2` → 电机 B；电机与编码器共地。
- 电池分压：`VBAT_SW` → 30k → GPIO4 → 10k → GND；12.6V 时约 3.15V。只能接分压中点，不能把电池直接接 GPIO4。
- 急停是单极常闭，切断 VM 与 BEC 输入；逻辑也会断电。若要保持 x86 记录，给 ESP32 单独 5V，不把 BEC 输入串进急停。

## 必须检查的边界

- GPIO2/8/9 是 strapping。上电/复位时编码器输出必须为高；GPIO9 被拉低会进下载模式。调试时先拔编码器或加 10k 上拉。
- MG995 在 5V 供电时，3.3V 信号可能处于阈值边缘；不响应时加 74AHCT1G125 之类 5V 缓冲，不能把 5V 信号直接灌进 GPIO。
- AT8236 标准模块的 `PWMA/PWMB` 不是“悬空就好”，本方案把它们接 3V3，用 AIN/BIN 做 PWM；如果模块是 Lite 版，按模块丝印把 PWM 脚接到对应 GPIO，不能两套同时驱动。
- 5V 3A BEC 对 MG995 堵转余量偏小；并 1000 µF 电解 + 0.1 µF 陶瓷，舵机和逻辑分开走线。
- 编码器若为 5V 输出，不能直接进 ESP32-C3；要么编码器用 3.3V 供电，要么加电平分压/缓冲。
- 这是台架参考接线，不是制造图；上电前用万用表查 VM/GND 短路、5V/3V3 对地短路、舵机极性。

## 构建与测试

宿主测试不依赖 ESP-IDF：

```bash
cd interface/hardware/aevum-actuator-node
make test
```

当前结果：`ae_node host tests: OK`。覆盖：

- 分帧与 CRC 坏帧计数；
- `0x05` RUN → 500‰ 左右电机、舵机约 1579 µs、STBY 高；
- `FAULT` → 电机 0、舵机回中、STBY 低；
- 250 ms 无路径状态 → 停车；
- `0x07` 路径拒绝 → 停车；
- 急停锁存后即使路径恢复也不动；
- 差速 profile 左右轮速差。

ESP-IDF 端口没有在本机编译验收：当前 Windows 没有 `idf.py`，ESP32 工具链未安装。`ports/esp32c3/` 是按 ESP-IDF 5.x API 写的参考实现，接入前需要在本机或 CI 里 `idf.py build` 验证 LEDC/PCNT/ADC 的具体枚举。
