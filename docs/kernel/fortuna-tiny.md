# Fortuna Tiny：100 元级单车单板内核方案

日期：2026-12-03

状态：目标与经验总结。当前 100 元级小车、硬件采购和内核边界以本文为准；旧的“x86 宿主 + ESP32 执行器桥”不再作为现行方案。

## 一、结论

**100 元以内跑不了当前 Fortuna，能跑的是 Fortuna Tiny。**

当前 Fortuna 是 S-mode、Sv32、U-mode、OpenSBI 的应用级内核，静态 RAM 已超过 600 KB。ESP32-C3 只有 400 KB SRAM，没有 MMU，也没有 S-mode，硬塞不进去。这不是“配置低一点”，是平台类别不同。

100 元级方案改用同一套内核代码库的第二个 profile：

- **Fortuna Tiny**：M-mode 内核 + U-mode 任务 + PMP 隔离，无 MMU、无虚拟内存、静态任务、优先级抢占、IPC、设备注册、看门狗、黑盒日志。
- **Fortuna App**：现有 S-mode + Sv32 + MMU + VFS 版本，继续在 QEMU `virt` 维护；以后上 RV64 S-mode 板再做移植。

不是“一个二进制通吃”，是**一个代码库、多个板级构建**。这样 100 元挑战成立，以后也不用推翻重来。

## 二、两条 profile 的边界

| 项目 | Fortuna App | Fortuna Tiny |
|---|---|---|
| 目标 | 应用级机器人内核 | 100 元级单车控制内核 |
| 特权级 | S-mode 内核 + U-mode 用户 | M-mode 内核 + U-mode 任务 |
| 地址空间 | Sv32 页表、每进程地址空间 | 无 MMU，物理地址 + PMP 区域隔离 |
| 启动 | OpenSBI → S-mode | 板级启动链 → M-mode |
| 内存 | 600 KB 以上 | 64–128 KB 内核预算；C3 400 KB 够用 |
| 进程模型 | 进程、fork/exec、VFS、pipe、信号 | 静态进程表、fork/wait、信号、fd、每进程栈 |
| 适用 | QEMU、后续 RV64 S-mode 板 | ESP32-C3 / CH32V307 级 MCU |

Tiny 第一版不做 VFS、按需分页和完整 POSIX 信号语义；进程层用静态描述符与静态栈，fork 只克隆当前任务栈，exec 只切换到新的静态入口函数。它不是“缩水版 Linux”，是更小的实时微内核。

## 三、硬件基线

主控选 **ESP32-C3**，当前实物是 LuatOS / AirM2M ESP32-C3 Core Board（21×51 mm、4 MB Flash、板载 USB-UART），约 ¥15；SuperMini 仍可作为更便宜的替代板，不要买 ¥49 的 Beetle。C3 有 400 KB SRAM、4 MB Flash、USB-C、Wi-Fi/BLE。

C3 的 Wi-Fi/BLE 是闭源二进制，裸机内核直接驱动不现实。因此加 **ESP-01S**（约 ¥7）做无线协处理器：内核只把它当 UART 设备，手机连 ESP-01S，控制指令走串口。ESP-01S 不是第二块主控板，不改变“单车单板直驱”的架构。

ESP32-C3 的 U-mode/PMP 细节要以技术参考手册和最小验证为准；如果 PMP 区域不够，Tiny 的隔离先退化为软件边界，或换 CH32V307 这类引脚/外设更多的 MCU。

### 基础 BOM

参考价来自 2026-12-02 的常见零售价，实际随渠道浮动；外壳、工具、螺丝不计，车身由操作者自行解决。

| 项目 | 数量 | 参考价 |
|---|---:|---:|
| ESP32-C3 核心板（SuperMini 按 ¥13 计） | 1 | ¥13 |
| ESP-01S Wi-Fi 模块 | 1 | ¥7 |
| TB6612FNG 双路电机驱动 | 1 | ¥5 |
| N20 6V 减速电机 | 2 | ¥14 |
| N20 支架 | 2 | ¥3 |
| 车轮 + 万向轮 | 1 套 | ¥7 |
| 1S 1000mAh 保护锂电 | 1 | ¥13 |
| 5V 2A 升压模块 | 1 | ¥4 |
| 1S USB 充电模块 | 1 | ¥5 |
| 开关、保险丝、电容、线材、端子 | 1 批 | ¥6 |
| 3.3V LDO + 滤波电容（ESP-01S 供电） | 1 套 | ¥2 |
| **合计** | | **¥79** |

当前手持 LuatOS Core 板按 ¥15 计，基础 BOM 约 ¥81，仍 ≤ ¥100。

### 进阶选装

| 项目 | 参考价 | 作用 |
|---|---:|---|
| MPU6050 | ¥5 | 姿态/加速度，演示传感器任务 |
| 带编码器 N20 升级 | +¥6 | 轮速闭环、堵转检测 |
| 急停按钮 | ¥3 | 硬件切断 TB6612 使能/电机电源 |
| 0.96 OLED | ¥8 | 状态显示、故障码 |
| INA219/电流检测 | ¥4 | 堵转和功耗观测 |

全加约 ¥105；严格 100 元内选 IMU + 编码器升级 + 急停（约 ¥93），或去掉电流检测保留 OLED（约 ¥101，略超）。基础套件已经是完整可跑的车，进阶件按需加。

## 四、硬件接口

- **电机**：TB6612 双路，2 路 PWM + 2 路方向 + STBY；电机电源直接从电池取，不从 5V 升压取。
- **编码器**：2 组 AB 相，接 GPIO 中断或定时器计数；第一版先做边沿计数和方向判断。
- **IMU**：MPU6050 走 I2C；用于姿态、碰撞和坡度演示，不进入 100 Hz 硬实时环的必经路径。
- **电池**：1S 分压到 ADC；低压降额、严重低压切断。
- **无线**：ESP-01S 走 UART，AT 指令；内核只负责帧解析、超时和失联停车。
- **急停**：硬件串在 TB6612 STBY 或电机电源路径上；软件只负责锁存和上报，不能只靠 UART 读按钮。
- **显示**：OLED 走 I2C，显示状态、故障码、控制周期；不参与控制。

电源约束：

- 1S 电池 → 5V 2A 升压给 C3、ESP-01S、OLED、IMU；电机 VM 直接接电池。
- 所有地共地；电机和逻辑分开走线，电机端加 1000 µF 电解 + 0.1 µF 陶瓷。
- 电池加保险丝和防反接；急停必须能硬件切断驱动使能或电机电源。
- 1S 方案速度慢但安全；想要更快用 2S + 5V 降压，成本和重量都会上升。

## 五、内核要做什么

Tiny 的第一版能力边界：

1. 板级启动：时钟、串口、Flash 启动、进入 M-mode。
2. trap/定时器：10 ms tick，后续可切 1 ms；中断嵌套和临界区。
3. 调度：固定优先级、抢占、静态任务表、每任务栈。
4. 隔离：U-mode 任务 + PMP 区域；任务越界触发 trap，不拖死控制任务。
5. IPC：事件、消息队列、共享只读状态；第一版不做复杂管道。
6. 设备模型：`channel/command/state/fault`，设备注册和启动探测。
7. HAL：GPIO、PWM、ADC、UART、I2C、定时器、看门狗。
8. 安全：命令超时、心跳丢失、堵转、低压、急停锁存、安全态输出。
9. 黑盒日志：RAM 环形缓冲 + 故障时写 Flash；能回放最后 10 秒。
10. 调试：串口日志、状态帧、故障码；不依赖 Linux。

控制环按 100 Hz 起步，不先承诺 1 kHz。1 kHz 必须用真实硬件测最坏抖动后再升级。

## 六、可升级、可替换

- **换板**：当前 `board/c3_luatos_core` 与后续 `board/ch32v307` 共用 Tiny 内核；pin map 和时钟只在 board 层。
- **换模块**：I2C 设备带 ID，启动时探测；识别不到进入安全模式，不直接跑。
- **换车型**：控制通道和限位来自配置，不写死在控制任务里。
- **不做热插拔**：可替换指断电/重启后识别，不是运行中带电插拔。
- **不承诺一个二进制跨板**：同一套源码，按 board 编译；这比运行期猜引脚安全。

升级路径：

```text
ESP32-C3（LuatOS Core / SuperMini，Tiny，100 元）
  -> CH32V307（Tiny，更多 PWM/ADC，仍需 ESP-01S 或其它无线）
  -> RV64 S-mode 板（App，需要 RV64/Sv39 移植，不在 100 元约束内）
```

## 七、验收标准

1. 冷启动串口出日志，不依赖 Linux/ESP-IDF 应用层。
2. 100 Hz 控制环，PWM 不抖；最坏抖动可测量。
3. 遥测/显示任务崩溃或阻塞，控制任务仍能按时输出并停车。
4. 急停 50 ms 内切断 TB6612 使能或电机电源，且故障锁存。
5. 断链、堵转、低压、编码器异常都能进入安全态。
6. 黑盒日志能回放最后 10 秒，能看出“哪一拍晚了/为什么停”。
7. 换 MPU6050/OLED，内核能探测识别；识别失败不运动。
8. 基础 BOM ≤ ¥100，外壳和工具不计。

## 八、经验与坑

- **不要再按“x86 宿主 + ESP32 执行器桥”做**。那是旧方案；当前是单车单板，内核直接管 PWM/GPIO/编码器/急停。
- **不要在当前 Fortuna 上硬塞 C3**。400 KB SRAM、无 MMU、无 S-mode，和 600 KB+ 的 S-mode 内核不是一类。
- **不要在 C3 上跑 Linux**。玩具车要的是确定性和安全停车，不是桌面生态。
- **不要用 ESP-IDF 的 FreeRTOS 冒充 Tiny 内核**。可以用 ESP-IDF 做无线协处理器固件，但主控内核要自己掌握调度和硬件。
- **C3 的 Wi-Fi/BLE 不要直接塞进裸机内核**。闭源二进制，调试成本高；ESP-01S 做 UART 外设更干净。
- **C3 的 GPIO2/8/9 是 strapping**。上电电平不对会进下载模式；编码器和上拉要按手册核对。
- **TB6612 比旧 AT8236 更适合 1S 小车**。旧 3S + AT8236 + MG995 的 BOM 是历史方案，不要直接采购。
- **电机不要从板子 5V 取电**。升压模块带不动堵转电流；电机 VM 直接接电池，逻辑单独 5V。
- **1S 方案先求安全**。速度慢是正常的；要速度再上 2S，不要一开始就堆功率。
- **木头适合做壳，不适合做承重底盘**。电机座、轴座用 3D 打印件、铝板或厚塑料；电池要通风、快拆、加保险丝。
- **继续 32 位是合理的**。Sv32 的 4 GiB 虚拟地址对玩具车足够；以后 32→64 是一次有准备的移植，不是改个编译参数。现在先把 `vaddr_t/paddr_t/size_t/sysarg_t` 和 `arch/board` 抽象做好。

## 九、代码落地状态

代码目录已创建为 `src/kernel/fortuna-tiny/`，和 `src/kernel/fortuna/` 平级。当前完成 P0-1、P0-2、P0-3 的 100 Hz 抢占切换与静态进程层：

- `arch/rv32m/start.S`：C3 M-mode 启动、`.data` 搬运、`.bss` 清零。
- `arch/rv32m/trap.S`、`trap.c`：144 B trap 帧，保存 `mstatus` 和原始 `sp`；中断走 `sched_tick_frame()`，`ecall` 按 `a7` 分发 YIELD/FORK/EXIT/SIGRETURN/EXEC/GETPID。
- `arch/rv32m/context.S`：`task_bootstrap` 从 `a0/a1` 进入任务入口，入口返回后落到 `task_return` 并退出当前任务。
- `arch/rv32m/timebase.c`：SYSTIMER UNIT0 轮询时基 + TARGET0 比较器 100 Hz 中断，中断矩阵路由到 CPU 中断 1；`timebase_delay_ms()` 供演示任务使用。
- `board/c3_luatos_core/uart.c`：UART0 115200 8N1，LuatOS C3 核心板板载 USB-UART。
- `board/c3_luatos_core/board.c`：板载 LED GPIO12/13 高电平点亮。
- `core/task.c`：静态任务表、共享 RT/fair/idle 双队列、同优先级 FIFO、按 tick 睡眠/唤醒；中断返回帧统一开 `mstatus.MIE`；host 单测覆盖帧布局、RT 选序与睡眠唤醒。
- `core/process.c`：只保留 Tiny 载荷与 M-mode 现场——静态栈、任务绑定、console fd、fork 的任务栈与 trap 帧克隆、exec 静态入口、退出码与 ZOMBIE 回收；进程身份、父子/组会话、信号位图与进程表都调用 `../common/proc`，本文件不再有第二份实现。
- `../common/proc`：App 与 Tiny 共用的进程核心。`proc_types.h` 定义信号号、`PROC_SIG_BIT(sig)=1u<<(sig-1)`、`0x7ffffffe` 合法掩码、`enum proc_state`、`proc_sig`/`proc_desc`/`proc_table`；`signal.c` 是信号状态机；`table.c` 是槽位分配、PID、父子/组会话与状态迁移。两侧内核各跑同一份 `test_proc_core.c`。
- `main.c`：创建 control/telemetry/idle/rt 四个核心任务，全部经 `process_create` 绑定 PID；按 `RT_BG_TASKS` 追加最多 8 个低优先级 CPU-bound 后台任务，用于和 App/x86 的 0/4/8/12 矩阵对齐；启动时跑共享几何层的 LINE 0.30 m / ARC 90° 自检，再跑 1000 周期 RT 控制环。
- `../common/sched`、`../common/rt`、`../common/proc`：与 App 共用 RT/fair 策略、100 Hz 控制环夹具、进程描述符/信号/进程表。
- `../common/geometry`：Q16.16 定点、`LINE`/`ARC`、100 Hz `path_step()` 的共用实现。
- `Makefile`：`-march=rv32imc -mabi=ilp32` 的 C3 ELF 构建，加入 `process.c`、`context.S` 和共享对象。
- `tools/make-image.ps1`：调用 esptool `elf2image` 生成 C3 烧录映像；`tools/flash.ps1 -Port COMx` 构建、转映像并烧到 `0x0`。

当前 ELF 仍是 RAM 链接（IRAM `0x40380000` / DRAM `0x3FC80000`）。12 任务表 + 12 进程表 + 4 个后台栈后，`RT_BG_TASKS=4` 构建为 `text=18,212`、`data=4`、`bss=50,272`，`build/fortuna-tiny.bin` 18,216 B（共享进程层比本地实现多约 1.3 KB）；尚未重新生成 `build/fortuna-tiny-image.bin`，也没有上板验证，第一次烧录结果就是验收。当前 LuatOS 核心板是板载 USB-UART（CH343/CH340 一类），USB-C 同时用于烧录和控制台；如果是 USB-direct 版本，UART0 需要外接 USB-TTL。

注意：当前切换已是 **SYSTIMER 100 Hz 抢占式**，`task_yield()` 仍保留协作让出；RT 控制环与 App 使用同一套 1000 周期/10 ms 口径，但 Tiny 的定时器与中断矩阵行为仅按 ESP-IDF 头文件静态推断，未上板前不能宣称与 App 同水平。

## 十、文档关系

- `KERNEL_GOAL.md`：已把目标硬件改为“App + Tiny 两条线”，不再写 x86 控制板。
- `docs/kernel/roadmap.md`：已改为 v2 单车单板路线，旧双板 BOM 废弃。
- `docs/kernel/hardware-support-order.md`：已改为 Tiny 的 P0/P1/P2 顺序，100 Hz 起步。
- `docs/design/toy-vehicle.md`：保留 3D 联调门槛，补充当前硬件形态。
- `docs/hardware/wiring-check.md`、`interface/hardware/aevum-actuator-node/README.md`：旧 3S/AT8236/执行器桥资料，标为历史参考，不再作为采购和接线依据。

## 十一、未验证/待定

- ESP32-C3 的 PMP 区域数量和 U-mode 支持细节，需查手册并做最小验证。
- 当前 LuatOS C3 核心板的可用 GPIO、strapping 引脚和 ADC 通道；GPIO2/8/9、GPIO11、GPIO18/19 先避开。
- ESP-01S 的 AT 固件版本、AP/STA 模式、断线重连和功耗。
- 1S 升压 5V 2A 在 C3 + ESP-01S + 电机驱动逻辑下的余量。
- N20 堵转电流、TB6612 散热、轮径和车速。
- 100 Hz 控制环在 C3 上的最坏抖动。
- 载板/PCB 是否值得做；第一版先用洞洞板或转接板。
- 外壳造型由操作者自定；本文只约束电子和机械接口，不规定外观。
