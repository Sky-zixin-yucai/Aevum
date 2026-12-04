# 机器人硬件与内核路线 v2：单车单板与 Fortuna Tiny

日期：2026-12-02

> 目标：把一辆巴掌大的车做成 100 元级、硬件可替换、内核直接驱动的真实作品。
>
> 结论：不再采用“x86 宿主 + ESP32 执行器桥”的双板方案。当前分成两条 profile：Fortuna App 继续在 QEMU 维护；Fortuna Tiny 用 ESP32-C3（当前 LuatOS Core 板，SuperMini 可替换）单车单板落地。

## 0. 一句话结论

**先让内核在真实板子上直接管住 PWM、GPIO、编码器和急停，再谈轨迹和智能。**

100 元以内跑不了当前 Fortuna。当前 Fortuna 是 S-mode + Sv32 + OpenSBI，静态 RAM 超过 600 KB；ESP32-C3 只有 400 KB SRAM、没有 MMU、没有 S-mode。100 元级方案改用 Fortuna Tiny：M-mode 内核 + U-mode 任务 + PMP 隔离，不需要 MMU。

## 1. 当前事实

- Fortuna App：`src/kernel/fortuna/`，RV32IMAC、S-mode、Sv32、U-mode、OpenSBI，当前只在 QEMU `virt` 验证；已接入共享 Q16.16 `LINE`/`ARC`、RT/fair/idle 双队列、100 Hz 抢占定时器、1000 周期硬实时夹具与 `common/proc` 进程层；0/4/8/12 后台全部零 miss。App 控制入口已从串口 `P` 切到 UDP goal：`common/control_proto` 编解码、`common/motion` 目标跟踪、`virtio-net` + 最小 ARP/IPv4/UDP，QEMU 实测 MOVE/替换/TURN/DRIVE/STOP 跑通；Tiny 暂不承诺网络能力。
- Fortuna Tiny：P0-1 至 P0-3 已落地（C3 M-mode 启动、UART0、SYSTIMER 100 Hz 比较器中断、抢占式上下文切换、每任务栈），并有 12 槽进程层（fork/wait/exec/信号/fd），其进程描述符、信号与进程表与 App 共用 `common/proc` 同一份实现；已接入同一套几何层与 RT 夹具；目标板为 ESP32-C3（当前 LuatOS/AirM2M Core Board，USB-UART 版），400 KB SRAM、4 MB Flash、Wi-Fi/BLE、USB-C；尚未上板验证。
- x86 参考实现（`src/kernel/host/console/robot/`）已封存为只读基线，不再新增进程/调度/几何功能；新语义只进 `src/kernel/common/`，见该目录 `FROZEN.md`。
- C3 的 Wi-Fi/BLE 是闭源二进制，裸机内核不直接驱动；用 ESP-01S 做 UART 无线协处理器。
- 旧 v1 双板方案的 3S + AT8236 + MG995 + x86 宿主 BOM 已废弃，不能作为采购依据。
- `docs/hardware/wiring-check.md` 和 `interface/hardware/aevum-actuator-node/README.md` 是旧执行器桥资料，只作历史参考。

## 2. 两条 profile

| 项目 | Fortuna App | Fortuna Tiny |
|---|---|---|
| 特权级 | S-mode 内核 + U-mode 用户 | M-mode 内核 + U-mode 任务 |
| 地址空间 | Sv32 页表、每进程地址空间 | 无 MMU，物理地址 + PMP 区域隔离 |
| 启动 | OpenSBI → S-mode | 板级启动链 → M-mode |
| 内存 | 600 KB 以上 | 64–128 KB 内核预算；C3 400 KB 够用 |
| 进程模型 | 进程、fork/exec、VFS、pipe、信号；`common/proc` 共享 | 静态进程表、fork/wait/exec、信号、fd、每进程栈；同一份 `common/proc` |
| 目标 | QEMU、后续 RV64 S-mode 板 | 100 元级单车控制 |

同一套代码库，多个板级构建；不承诺一个二进制跨板、跨 profile。

## 3. 100 元级 BOM

详见 `docs/kernel/fortuna-tiny.md`。基础套件约 ¥79：

| 项目 | 参考价 |
|---|---:|
| ESP32-C3 SuperMini | ¥13 |
| ESP-01S Wi-Fi 模块 | ¥7 |
| TB6612FNG 双路电机驱动 | ¥5 |
| 2× N20 6V 减速电机 | ¥14 |
| N20 支架 | ¥3 |
| 车轮 + 万向轮 | ¥7 |
| 1S 1000mAh 保护锂电 | ¥13 |
| 5V 2A 升压模块 | ¥4 |
| 1S USB 充电模块 | ¥5 |
| 开关、保险丝、电容、线材、端子 | ¥6 |
| 3.3V LDO + 滤波电容 | ¥2 |
| **合计** | **¥79** |

进阶选装：MPU6050（¥5）、带编码器 N20 升级（+¥6）、急停按钮（¥3）、OLED（¥8）、电流检测（¥4）。全加约 ¥105；严格 100 元内选 IMU + 编码器 + 急停（约 ¥93），或去掉电流检测保留 OLED（约 ¥101，略超）。

外壳、工具、螺丝不计；车身由操作者自行解决。

## 4. 硬件支持顺序

### P0：能停、能出字

1. C3 冷启动、串口日志、10 ms tick。
2. GPIO/PWM 抽象；TB6612 双路电机正反转、停止、使能。
3. 急停硬件旁路 + 软件锁存；命令超时、心跳丢失停车。

### P1：能测

1. 2 组 AB 编码器边沿计数、方向判断、堵转检测。
2. 1S 电池 ADC 分压、低压降额/切断。
3. MPU6050 I2C 姿态读取；OLED 状态显示。
4. ESP-01S UART 链路、断线重连、失联停车。

### P2：能闭环

1. 100 Hz 速度环/转向环；输出限幅、斜率限制。
2. 控制任务与遥测/显示任务隔离；PMP 保护内核。
3. 黑盒日志、故障码、最后 10 秒回放。
4. 台架空转 → 低速落地 → 直线/圆弧/停车。

1 kHz 不先承诺；必须用真实硬件测最坏抖动后再升级。

### P3：以后

- 更多传感器、摄像头/视觉、路径规划。
- RV64 S-mode 板上的 Fortuna App；需要 RV64/Sv39 移植，不在 100 元约束内。

## 5. 可升级、可替换

- **换板**：当前 `board/c3_luatos_core`，以后加 `board/ch32v307`；同一套 Tiny 内核，按 board 编译。
- **换模块**：I2C 设备带 ID，启动探测；识别不到进入安全模式。
- **换车型**：控制通道、限位和几何来自配置，不写死在控制任务里。
- **不做热插拔**：可替换指断电/重启后识别，不是运行中带电插拔。
- **不承诺一个二进制跨板**：pin map、时钟、外设基地址都不同，运行期猜引脚不安全。

## 6. 现在不做的

- 不再做“x86 宿主 + ESP32 执行器桥”的双板方案。
- 不在 C3 上跑当前 Fortuna；不在 C3 上跑 Linux。
- 不用 ESP-IDF 的 FreeRTOS 冒充 Tiny 内核；ESP-IDF 只能做无线协处理器固件。
- 不先上 1 kHz；先 100 Hz 实测。
- 不做完整 CFS/EEVDF、SMP、用户态驱动 ABI。
- 不把旧 3S + AT8236 + MG995 BOM 直接采购。

## 7. 待定

1. ESP32-C3 的 PMP 区域数量、U-mode 支持细节和可用 GPIO。
2. SuperMini 的 strapping 引脚、ADC 通道和 ESP-01S 供电余量。
3. TB6612 散热、N20 堵转电流、轮径和 1S 车速。
4. 100 Hz 控制环在 C3 上的最坏抖动。
5. 载板/PCB 是否值得做；第一版先用洞洞板或转接板。
6. 外壳造型由操作者自定；本文只约束电子和机械接口。
