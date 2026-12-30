<div align="center">
  <img src="image/aevum-mark.png" width="150" alt="Aevum">
  <h1>Aevum</h1>
  <p><b>3D 角色与世界运行时</b></p>
  <p><sub>MPL-2.0 · WebGL2 引擎 · 32 位 x86 内核 · RV32 Fortuna 内核 · 自造 RISC-V 机器</sub></p>
  <p><a href="README.md">English</a> · <b>简体中文</b></p>
  <p><a href="https://origintech.live/products/aevum?o=00dc650"><img src="https://origintech.live/badge.svg" width="200" height="44" alt="Featured on Origin Tech"></a></p>
  <p><a href="https://gitcode.com/AevumArk/Aevum"><img src="https://gitcode.com/AevumArk/Aevum/star/new_badge.svg" height="44" alt="Aevum on AtomGit"></a></p>
  <p>
    <a href="https://github.com/Sky-zixin-yucai/Aevum/actions/workflows/ci.yml"><img src="https://github.com/Sky-zixin-yucai/Aevum/actions/workflows/ci.yml/badge.svg" alt="CI"></a>
    <a href="LICENSE"><img src="https://img.shields.io/badge/license-MPL--2.0-blue" alt="License: MPL-2.0"></a>
    <img src="https://img.shields.io/badge/toolchain-gcc%20%C2%B7%20MSVC-informational" alt="Toolchain">
  </p>
  <p><sub>国内托管在 <a href="https://gitcode.com/AevumArk/Aevum">AtomGit</a>，与 GitHub 同一份提交，国内访问更快。</sub></p>
</div>

<br>

<p align="center"><img src="docs/assets/readme/world-clear-day.png" width="880" alt="当前世界的晴天草地与湖"></p>

<p align="center"><sub>地形、草地、树木、湖水和天空由引擎实时渲染。</sub></p>

Aevum 是一个开源 3D 角色与世界运行时。仓库里有两条线，它们在中间接上：

- **渲染引擎**：WebGL2 角色渲染、PMX/MMD、VRM/glTF、Live2D，以及地形、天气、水体、植被和 LOD。
- **内核**：可运行的 32 位 x86 裸机内核，和从零实现的 Fortuna 新内核（目标 RISC-V）。

代码使用 MPL-2.0。模型、动作和贴图保留各自授权，不因为放进仓库就自动变成 MPL-2.0。

## 项目结构

| 部分 | 路径 | 当前状态 |
| --- | --- | --- |
| 渲染引擎 | `engine/` | 可运行；`validate.html` 是主要验证入口 |
| 裸机内核 x86 | `machine/x86/` | Fortuna 的行为和测试对照，同时是 AEVUM 启动台：列出整盘与分区表，`Enter` 把选中盘交还给 BIOS 引导；显示是 80×25 字符栅格（VGA 文本模式，720×400），读盘走 8 槽 virtio-blk 环加片池。进程/调度部分仍然冻结 |
| Forge | `interface/web/forge/` | 3R 机械臂结构树、视口、Inspector、身体描述下发、手动目标、GRAB/SWEEP 演示；车辆作为 3R avatar，带四轮关节反馈和四态车相机 |
| Fortuna | `src/kernel/fortuna/` | 从零实现，目标 RISC-V。S-mode 内核、U-mode shell、每进程 Sv32 地址空间、信号、管道、virtio-blk 上的 FortunaFS、虚拟内存与分片机，以及常驻的定点网络 |
| RV32 机器 | `tools/machine/` | 自造的 RV32 机器，直接加载 Fortuna 的 ELF：Win32 窗口版、Linux 控制台版、Windows 批处理验证器 |
| 串口桥 | `src/kernel/host/bridge/` | 把内核 COM1 差量帧转为 WebSocket，并下发 `B/J/R` 命令 |
| 呈现层 | `interface/` | world、desktop、console；不属于引擎核心 |
| 桌面网关 | `interface/web/mrhua/`、`src/architecture/libertas/` | MrHua 窗口壳与 FastAPI 本地网关：启动器、对话与净室对话、开发者工具（哈希还原、候选遍历、只读层与瞄准镜）；`python mrhua.py serve` 起在 `33652` |
| Fortuna 板级 | `src/kernel/fortuna/arch/riscv/esp32s31/` | 同一份内核的板级启动路径：TIMG0 中断驱动的 100 Hz 周期、串口收外部意图、行为核上板 |
| 控制平面 | `control/` | 运行时登记、进程启停、状态汇总、纯内存中继 |
| 归档 | `ops/scripts/attic/` | 不参与构建；保留 USB 设备排查脚本与玩具车纸板外壳草图 |

## 当前状态

| 线 | 现在能跑 | 还没有 |
| --- | --- | --- |
| 引擎 | WebGL2 世界：地形、天气、水体、植被、LOD；PMX、VRM、Live2D 角色 | PBR/MToon、SpringBone、VRM 表情 Morph、Live2D physics3 |
| x86 内核 | QEMU 里 720×400 文本模式启动、3R 机械臂控制、ring3 任务、COW fork、信号、管道、console fd、池压测；读盘走 8 槽 virtio-blk 环加 64 片预取池（USB SSD 上约 35 MB/s），启动台 `Enter` 把整盘交回它自己的引导程序（Kali 实测进到图形登录界面） | 文件系统（只读 ramdisk 之外）、ELF 加载、SMP；进程/调度功能已冻结 |
| Fortuna | QEMU RV32 `virt` 与 RV32 机器上都能启动，U-mode shell、fork/wait、信号、管道、FortunaFS、按需兑现的分片机、pid 2 的 memoria | swap、COW、`mmap`、嵌套目录、完整作业控制 |
| RV32 机器 | 把 Fortuna 的 ELF 装进 Win32 窗口，每帧四万条指令；控制台版跑同一批镜像 | virtio-blk/net 设备、窗口缩放 |
| 桌面网关 | 本地窗口壳可跑：对话、净室对话（整段上下文、不落盘）、哈希字典比对、候选遍历（单次 25 万条、并发到 256、请求头模板）、只读层与瞄准镜（白名单、路径普查、NVD 版本区间指纹、候选排序队列） | 遍历只有单机出口；图谱类窗口仍多是空壳，协作台已能跑（列目录、读带行号源码、编辑保存、再打开回到上次目录） |
| Fortuna 板级 | ESP32-S31 开发板上 100 Hz 周期跑通（TIMG0 中断驱动，时基按实测 80 MHz 计）；行为核上板、控制环在中断里；串口收外部意图；车的形状与碰撞放在外部层，内核只收发关节目标 | 无线链路、传感器任务、板级 VFS |
| 行为智能 | 词级 1200 万参数语言模型，50257 词表，59 片语料，留出 9.89 nat（最好 9.8927）；整步在卡上跑、与主机逐位一致 | 留出已不动；架构尚未调整 |

## 渲染引擎

`engine/` 是独立的 WebGL2 角色渲染引擎。它不依赖桌面壳，也不把 UI 业务混进引擎目录。模型格式各自保留解析器和 GPU 管线，不把 PMX、VRM、Live2D 强行转换成同一种内部格式。

| 能力 | 实现 |
| --- | --- |
| PMX / MMD | PMX 网格、材质、骨骼、Morph 解析；VMD 采样与播放；WebGL2 蒙皮、卡通着色、球面贴图、描边 |
| VRM / glTF | GLB/VRM 解析、Humanoid 骨骼、glTF accessor、蒙皮渲染 |
| Live2D | Cubism Core、moc3、纹理、参数、drawable、motion3、表情与动作 |
| 动作 | 动作状态机、动作捕捉、动作串联、动作匹配、关节 IK、程序化动作、Mixamo 到 VRM 重定向 |
| 世界 | 地形、天气、水体、植被、LOD、世界渲染管线 |
| 图形基础设施 | WebGL2 上下文、shader、buffer、FBO、后处理、transform feedback 风场 |

图形模块在 `engine/graphics/`，是 world 和 desktop 的唯一图形 owner。草摆动使用 `ComputeSimulator` 每帧生成风场，草顶点着色器读取 `GrassWind` UBO；world 源码不再保留等价的 inline 正弦摆动。

```text
engine/
├─ validate.html              # 渲染验证入口
├─ models.yaml                # 对外演示清单
├─ math/                      # 向量、矩阵、四元数
├─ core/                      # ECS、渲染循环、资源管线、调度、性能统计
├─ graphics/                  # WebGL2、shader、buffer/FBO、后处理、compute
├─ formats/                   # glTF/GLB、VRM、PMX、VMD、TGA、motion3 解析
├─ loaders/                   # 格式适配、重定向缓存与 LOD
├─ animation/                 # 状态机、捕捉、串联、匹配、IK、程序化动作
├─ render/                    # VRM / PMX / Live2D / VMD / Morph / 视线 / 融合
├─ character/                 # Live2D 桥接、皮肤材质、延迟渲染扩展
├─ world/                     # 地形、天气、水体、植被、LOD、世界管线
├─ legacy/orb/                # 旧 Orb 实现，按需加载
└─ vendor/                    # Live2D Cubism Core 官方运行时
```

在仓库根目录启动静态 HTTP 服务：

```powershell
python -m http.server 8766 --directory .
```

- 渲染验证页：`http://127.0.0.1:8766/engine/validate.html`
- 世界页：`http://127.0.0.1:8766/interface/web/world.html`

模型路径只写在 `engine/models.yaml` 或本地 `engine/assets/models.local.yaml` 中。模型、动作和贴图资产不进 Git；换成自己的模型时只改清单，不把路径写进 JS。

| 世界天气 | 世界与角色 |
| --- | --- |
| ![雨天世界](docs/assets/readme/world-rain.png) | ![白天世界与角色](docs/assets/readme/desktop/desktop-noon.png) |

**当前边界**：未接 PBR / MToon。VRM 未接 SpringBone、表情 Morph。PMX 脚踝使用髋部补偿，不是逐骨骼足部 IK。动作融合按骨骼分区，没有接触状态权重。Live2D 未接 physics3、PartOpacity 和完整 Cubism Framework 控制器。world 的近景草、树、水和角色仍是测试级资产与材质。

## 内核

仓库里的“内核”分两条线，不能混为一谈：

1. **x86 裸机内核**：`machine/x86/`，NASM + C，32 位，当前在 QEMU 中启动。
2. **Fortuna 新内核**：`src/kernel/fortuna/`，从零实现，目标 RISC-V。

Fortuna 是主力线。x86 内核作为行为和测试对照保留，不再增加进程/调度功能；解冻的只有启动台这一条窄路径——读整盘、把其中一块交还给 BIOS，让盘上已经装好的系统在同一个 QEMU 窗口里启动。

### x86 裸机内核（参考实现 + 启动台）

这个内核不依赖 libc，也不跑在桌面操作系统里。BIOS 引导扇区把 128 个扇区读到 `0x80000`、再 112 个读到 `0x90000`，进入保护模式、建立 GDT、IDT、TSS 和 0–4 MB 恒等分页，再把这 240 个扇区整块搬到 `0x100000`，从那里开始运行内核任务。当前 `kernel.bin = 110,760 B`（240 扇区，余量 12,120 B），`chain16.bin = 648 B`，`disk.img = 1,474,560 B`。抬到 1 MiB 是因为 BSS 已经长过 EBDA（`0x9FC00`）并压进 VGA（`0xA0000`），loader 清零 BSS 时会把两边一起擦掉。

冻结的功能集之上只加了一件事：读盘走 8 槽 virtio-blk 请求环（`VIRTIO_BLK_DEPTH=8`），前面挂 64 片 × 64 KiB、映射在 `0x800000` 的片池，取一窗时直接从已经在飞的片里拿，不再按扇区死等。显示仍是 BIOS 留下的 80×25 VGA 文本栅格（720×400），`0xB8000` 就是唯一的显示通路，串口帧桥也读这块物理显存；曾经加过一层 VBE 1280×800 图形栅格，实测交棒后 guest 不继承这个模式、对 Kali 的窗口尺寸也没有影响，已整体撤掉。

内核在 QEMU 中最多驱动一台 3R 平面臂。Forge 通过 `B` 下发杆长 `0.62 / 0.52 / 0.24 m`、工具 `0.20 m`、基座高 `0.24 m`。手动模式接收 `J` 关节目标；`0x03` 状态帧回传 `q/dq/q_target`、末端误差、`sigma`、可操作度和限幅余量。GRAB 由 Forge 做本地 3R IK、等关节误差收敛后把方块标记为 `held`——内核只收关节目标，没有夹爪命令，也没有任务级 GRAB 语义。

| 模块 | 实现 |
| --- | --- |
| 启动 | `robot/boot.asm` 一次 LBA 读 128 个扇区到 `0x80000`；`loader.asm` 清 BSS、加载 6 项 GDT、启用 FPU/SSE |
| 中断 | 256 项 IDT；PIT 100 Hz IRQ0；8259A PIC 重映射；`int 0x40` 软件调度门；`int 0x80` DPL3 系统调用门；同步异常门 |
| 任务 | 16 个固定任务槽；12 个 4 KB 动态内核栈槽由位图池分配；统一中断帧；`task_yield/block/wake/exit`；优先级加权 `vruntime` 调度 |
| 动态内核线程 | `kthread_create/exit/join/stats`：运行时申请任务槽、TID 和 4 KB 栈；`exit` 只进入 ZOMBIE，`join` 读取退出码后释放栈、PID 和任务槽，并用 `task_block_until()` 唤醒等待者 |
| 上下文 | 统一中断帧保存 GPR 与 `eip/cs/eflags/user_esp/ss`；每任务 `fxsave/fxrstor`；切换时更新 TSS `esp0` |
| 内存 | 内核页目录/页表固定在 `0x10000/0x11000`；用户 PD/PT 与页从 255 页位图池分配；每页有引用计数 |
| 进程模型 | `process.c` 唯一维护 PCB、PID、父子关系、退出码、信号 pending/SIGCHLD、handler 表和 `wait/reap`；`process` 是资源组（TGID），`task` 是调度实体（TID）；线程共享 AS/fd/信号表，各自持有内核栈、用户栈和 FPU 现场 |
| ring3 | 12 个用户地址空间槽；两个固定链接镜像复用同一 VA `0x400000`；V 页跑 A/B/C/D/F，X 页跑 console，Y 页跑池压力，S 页跑 100 轮 fork/wait |
| 用户 exec | `eax=13 exec(image_id, argv, envp)`：保留 PID/PPID/任务槽，新建并切换 AS；`argv/envp` 最多 4 项、每串最多 31 字符，复制到新用户栈 |
| fd 与 pipe | 每进程 8 槽 fd 表；fd 0/1 接 console，pipe 从 2 起；端点引用计数；4 个 64 B 环形缓冲；`read_block`/`write_block` 可 -2 超时、-3 EINTR |
| COW fork | 可写用户页清 RW、置共享位；第二次 fork 保留 COW 位；写时复制，引用计数归零才归还物理页 |
| 信号 | pending 位图 + `sigactions[32]`；`kill(pid,sig)` 只允许自己或直接子进程；SIGSTOP 冻结、SIGCONT 恢复、SIGKILL 先解冻；返回用户态前投递；用户栈 64 B signal frame 与 `sigreturn` |
| 故障隔离 | `#PF` 记录 `CR2/ERR/EIP/CS/PID`；heap 零填重试、COW 复制重试、guard/RO/非法地址以 `SIGSEGV` 终止当前进程 |
| 内核态故障页 | `K` 让 kernel task 写 `0x00400000`；panic 页打印现场；`R` 临时建立 PDE 1，执行完出错指令后 `iret` 返回 |
| PCI | 配置空间机制 #1（`0xCF8/0xCFC`）、`pci_find`、`pci_io_bar`；只为了让 virtio-blk 找到自己的 I/O BAR |
| 磁盘探测 | `kernel/disk/ata.c` 用 IDE PIO（LBA28/LBA48）读扇区，走 MBR/EBR 链和 GPT 分区项，再按分区首扇区猜文件系统；`disk.h` 的 `blk_read()` 按 `disk_info.src` 分派 ATA/virtio |
| virtio-blk | virtio-pci legacy（`1af4:1001`、subsystem `0x0002`、I/O BAR0 `0xC000`）；8 个请求槽 × 3 个描述符，队列在 `0x16000`，按设备自己的 `QueueNum` 摆环——legacy 规范里这个寄存器只读 |
| 片池读盘 | `kernel/disk/flow.c`：64 片 × 64 KiB 在 `0x800000`（PDE 2，页表 `0x1A000`），每次取 128 B 一窗（64 个字），只有该片还没落地才阻塞；同时在飞最多 8 条，与 virtio 环对齐 |
| 显示 | 80×25 VGA 文本模式（720×400），`0xB8000` 唯一通路，CP437 字模由 BIOS 提供；面板与机械臂页都是字符画，`vga_flush()` 只把影子显存整块刷到物理显存 |
| 启动台 | `D` 打开 `AEVUM - STARTUP PANEL`：盘列表、选中盘详情（sectors、active/ESP/ISO 标记、每个分区的大小/文件系统/类型）和一行 verdict；键位是方向键、`R` 重扫、`B` 跑片池 bench、`D` 返回 |
| 交棒 | `Enter` 把选中盘 MBR 拷到 `0x6000`，16 位跳板回实模式，在 `0x80..0x8F` 里按 512 字节内容认出 BIOS 盘号，`int13` 读扇区后 `retf` 进 BIOS 引导链；交棒前先 `virtio_blk_handback()` 把 virtqueue 还给 SeaBIOS，否则它的 `int13` 会一直等我们换掉的环 |

**P8 验收数据（历史）。**

| 项 | P8 值 |
| --- | --- |
| `kernel.bin` | 75,336 字节，小于 192 扇区上限 98,304 字节（余量 22,968） |
| 加载基址 | `0x80000`；boot 读取窗口 `0x80000..0x98000` |
| BSS | `0x92660..0x9669C`，由 loader 清零；`AEVUM_KERNEL_END=0x97000` |
| 常驻任务 | `control` / `render` / `idle` |
| 用户任务 | `userA/B/C/D/F`；早期 fork 子进程复用 PID 8；D 的 joined worker TID 6、主线程 TID 7；detached worker 的 join 返回 `-1`，槽由调度器回收；P7.4 整组由 `process_reap()` 释放；P8 `kping` 拿到 TID 4、栈槽 1，退出码 5 |
| COW 证据 | D `forks 4 shared 16 live 2 breaks 7`，`last AS4 old 0011C000 -> 0011B000`；子写 `CHLD`、父读回 `PAPA`；第二次 fork 保留已有 COW 位 |
| 故障样例 | `#PF count 3`：写 `0xB8000`（`cr2 000B8000 err 00000007`）、写 guard `0x402000`、COW 子页写 |
| 同步异常 | 子进程 `1/0` 触发 `#DE`：`pid 8 eip 004003CE sig 8 SIGFPE hdl 1`；`sigreturn` 按 2 字节 `div ecx` 返回到 `0x4002A8`；父 `wait 8` 得到 `00000009` |
| 进程闭环 | 四轮：子 `exit(7)`、handler 后 `exit(9)`、exec 后 `exit(10)`、pipe 后 `exit(12)`；四次 SIGCHLD 都被 wait 消费，`pend 00000000` |
| exec 证据 | `P4 exec 8 wait 8 st 0000000A img 1 EXEC OK arg 2 env 2`；PID 8 不变，新栈 `esp=0x403FC8` |
| pipe 证据 | `P4.3 pipe 8 wait 8 st 0000000C fd 2>3 r4 PIPE OK`；fd 3 穿过 exec，两端全关后 `pipe obj 0` |
| console fd | `pid 4 child 5 out 14 child EXIT 14 CLOSE OK`；父 `close0 0 close1 0 r0 -1 w1 -1`，子仍持继承端点 |
| 线程组 | `THREAD tid 6 join 0 shared 1 ok THRD det OK main OK arg OK`；`TEST ... thr OK det OK`；`THR 1 TID 7` |
| 槽池 | `task 12/16 proc 9/12 AS 9/12 kstack 9/12 live 9 root 4 children 8/8 POOL OK`；PID 4..12 对应栈顶 `0x201000..0x209000` |
| 压测 | 两轮独立 `S` 都是 `round 100/100 first 5 -> 5 live 1 state STRESS OK`；`PHYS 6/255`、`proc/AS/KSTK 1/12`；ASID 从 1 变为 102 后复用 |
| 物理池 | `PHYS PAGES 20/255`；停止后无 ZOMBIE/PID/页/fd/pipe 泄漏 |
| 内核态故障 | `#PF task 2 render cs 00000008 cpl 0 eip 000B4BB1 cr2 00400000 err 00000002 cr3 00010000`；`P=0 W/R=1 U/S=0`；按 `R` 恢复，image 范围 `0x80000..0x97000`，多轮 V/Y/X 后 `fault count 8` |

P2–P8 的完整施工记录在 [`machine/x86/README.md`](machine/x86/README.md)，模块归属在 `machine/x86/CONSTRUCTION.md`。

**启动台与交棒（2026-12-25 实测）。** 按 `D` 打开面板，列表两行：`0 QEMU HARDDISK 1.4 MB MBR 0 part`（`os.img`）和 `1 VIRTIO BLK 931.4 GB MBR 2 part`——后者是用 `\\.\PhysicalDriveN` 直通的整盘 Kali USB SSD。选中它，详情是 `ext4 923.4 GB *ACTIVE` + `swap 7.9 GB`，通道 `virtio-blk`，verdict `active flag -> boot via Legacy BIOS`。按 `Enter`，MBR 拷到 `0x6000`，16 位跳板在 `0x80..0x8F` 里试读到 512 字节对上为止，再把 virtqueue 还给 SeaBIOS 并跳转：`GRUB loading.` → `Welcome to GRUB!` → Kali 引导菜单 → `Booting Kali GNU/Linux` → `Loading initial ramdisk` → Plymouth → LightDM 登录界面，全程同一个窗口。

面板上的 `B` 跑一次 64 MiB 片池 bench，三次是 `1820ms 35MB/s 288070win/s`、`1930ms 33MB/s 271651win/s`、`1580ms 40MB/s 331827win/s`（`shard1024 miss1011 hit523277 d8`）。数字是面板现场读数，不是估算。

| 面板选中 virtio 盘（ext4 923.4 GB + swap 7.9 GB） | `Enter` 之后同窗口里 Kali 自己的引导程序在跑 |
| --- | --- |
| ![x86 启动台](docs/assets/readme/kernel/x86-panel-virtio.png) | ![交棒进 Kali 引导](docs/assets/readme/kernel/x86-handoff-kali-boot.png) |

![交棒后到达的 Kali 登录界面](docs/assets/readme/kernel/x86-handoff-kali-login.png)

**边界**：单核、平坦段、固定 255 页物理池。没有文件系统、ELF 加载、排队/实时信号、per-thread pending、进程组与会话、用户 `sigprocmask`，也没有 FS/GS/TLS 与 AVX/XSAVE。`SA_RESTART` 只覆盖用户 handler 经 `int 0x80` 返回的最小场景。12 个 4 KB 内核栈是固定池，没有 guard 页。这是教学与验证内核，不是生产内核。

**历史截图。**

*机械臂工作台（P8 时期）。* 左侧结构树，中间 QEMU 内核窗口，右侧 3D 视口和 Inspector。内核给出 `q1 67.9° / q2 -76.8° / q3 -56.5°`，视口把同一组关节角长成可见的臂，显示 `TRACKING ERROR 4.78 mm`。`TASK SCHED P3/31`、`nullsp ON`、`kthr 4 s5 OK` 说明臂在动时调度、零空间投影和动态 kthread 都在跑。

![AEVUM FORGE 机械臂工作台](docs/assets/readme/kernel/forge-arm-workspace.png)

*启动、异常与恢复。*

| COW + signal frame + handler + 物理池 | 内核态 `#PF` 受控探针 |
| --- | --- |
| ![COW、signal frame 与物理池](docs/assets/readme/kernel/kernel-ring3-sigframe.png) | ![内核态 #PF 受控探针](docs/assets/readme/kernel/kernel-kernel-pf.png) |

![按 R 恢复后的主画面](docs/assets/readme/kernel/kernel-recover-main.png)

*观测页（P4–P5）。*

| P4.2 exec argv/env（PID 8 不变、arg 2/env 2） | P4.3 pipe / fd 继承（exec 后写端仍有效、`PIPE OK`） |
| --- | --- |
| ![P4.2 exec argv/env](docs/assets/readme/kernel/kernel-p42-exec.png) | ![P4.3 pipe](docs/assets/readme/kernel/kernel-p43-pipe.png) |

**P4.4 console fd 0/1。** `CON:a` / `FD01 OK`；`pid 4 child 5 out 14 EXIT 14`；`close0 0 close1 0 r0 -1 w1 -1`；`out 14 uart 14`。父进程关闭自身 0/1 后，子进程仍持有继承端点。

![P4.4 console](docs/assets/readme/kernel/kernel-p44-console.png)

**P5.1 槽池与动态内核栈。** `task 12/16 proc 9/12 AS 9/12 kstack 9/12`、`live 9`、`root 4`、`children 8/8`、`POOL OK`；PID 4..12 对应 KSTACK TOP `0x201000..0x209000`。

![P5.1 槽池](docs/assets/readme/kernel/kernel-p51-pool.png)

**P5.2 四页观测面。**

| SLOTS（ZOMBIE PID 8，窗口 1-10/12） | TREE（真实 PPID，`CH 1 W 1`） |
| --- | --- |
| ![P5.2 SLOTS](docs/assets/readme/kernel/kernel-p52-slots.png) | ![P5.2 TREE](docs/assets/readme/kernel/kernel-p52-tree.png) |

| ADDRESS（6 条 VMA + PTE R/W） | FD/SIG（fd0/1、SIGFPE、#PF） |
| --- | --- |
| ![P5.2 ADDRESS](docs/assets/readme/kernel/kernel-p52-address.png) | ![P5.2 FD/SIG](docs/assets/readme/kernel/kernel-p52-fd.png) |

**P5.2 滚动窗口。** `PgDn` 后窗口 `3-12/12`，选中 ZOMBIE；四页共享选中槽，空槽显示 `EMPTY` 与池统计。

![P5.2 滚动窗口](docs/assets/readme/kernel/kernel-p52-scroll.png)

**P5.3 压测。**

| 第一轮 100 轮 fork/wait（PID 5 → 5，PHYS 6/255） | 第二轮（ASID 102，PID/页/栈回到基线） |
| --- | --- |
| ![P5.3 第一轮](docs/assets/readme/kernel/kernel-p53-run1.png) | ![P5.3 第二轮](docs/assets/readme/kernel/kernel-p53-run2.png) |

*线程、阻塞等待与只读 ramdisk。*

| P7.1 线程组（`THREAD tid 6 join 0 shared 1`） | P7.2 detach（`det OK`，join 返回 `-1`） |
| --- | --- |
| ![P7.1](docs/assets/readme/kernel/kernel-p71-thread.png) | ![P7.2](docs/assets/readme/kernel/kernel-p72-thread.png) |

| P7.3 主线程先退、worker join 主线程（`main OK arg OK`） | P7.4 最后线程触发整组回收（`grp OK`） |
| --- | --- |
| ![P7.3](docs/assets/readme/kernel/kernel-p73-thread.png) | ![P7.4](docs/assets/readme/kernel/kernel-p74-thread-group.png) |

| P7.5 阻塞 wait/join 与 lost wake 防护（`blk 7 /1`） | P8 动态内核线程（`kthr 4 s5 OK`） |
| --- | --- |
| ![P7.5](docs/assets/readme/kernel/kernel-p75-block-wake.png) | ![P8](docs/assets/readme/kernel/kernel-p8-kthread.png) |

**P12.1 只读 ramdisk 与最小文件 ABI。** rodata 内嵌 120 B ramdisk：16 B 头（`AEVR`、version 1、count 2）、24 B 条目，`hello.txt` 26 B 与 `motd.txt` 30 B。`eax=32 open(path, flags=0)` 从 fd 2 起分配，`read` 在 copyout 成功后才推进 offset，`write` 被拒绝。镜像覆盖 open/read/EOF/写拒绝/close/非法 flags/不存在文件/motd，失败码 40..46。clean `kernel.bin = 89,064 B`，BSS 到 `0x99D9C`，距 `AEVUM_KERNEL_END=0x9A000` 余 612 B。

![P12.1 ramfs](docs/assets/readme/kernel/kernel-p121-ramfs.png)

### Fortuna（RV32）

`src/kernel/fortuna/` 从零实现，目标 RV32。OpenSBI 引导，内核 S-mode 在 `0x80200000`；Sv32 页表，shell 在 U-mode `0x81000000`。它唯一调用的固件接口是 `sbi_set_timer`（`trap.c`）；console 由 `drivers/uart.c` 直接写 `0x10000000` 上的 16550，Renode 路径用 344 字节的 M-mode 垫片替代 OpenSBI。平台假设是四个常量——RAM 起点 `0x80000000`、内核 `0x80200000`、串口 `0x10000000`、PLIC `0x0c000000`。

| 方面 | 已具备 |
| --- | --- |
| 引导 | OpenSBI（只有一条 `sbi_set_timer`），S-mode 内核 `0x80200000`，Sv32，用户镜像 `0x81000000`；Renode 构建改用 344 字节 M-mode 垫片 |
| shell | `help/echo/uptime/ps/pid/fork/spawn/jobs/fg/bg/kill/wait/sig/ppid/orphan/sink/ls/cat/write/cache/touch/append/truncate/exec/clear/exit`；canonical 行规程，方向键、Home/End、Delete/Insert、8 条历史、Ctrl-A/E/B/F/K/U/W/Y/L/P/N/C/D/Z |
| 进程 | 16 个静态进程槽，每进程 fd 表，shell 绑定 PID 1，`fork`/`wait`，每线程 4 KB 内核栈，`ps` 显示 `PID TID PRI TSTATE PSTATE BLK` |
| 信号 | 32 位 pending 位图、每进程屏蔽字与 `SIG_IGN`、用户 handler 与 148 B 信号帧、`sigreturn`、备用栈、`EINTR(-3)` 与逐信号 `SA_RESTART`、`SIGSTOP`/`SIGCONT`、`pgid`/`sid`、组信号、`SIGTSTP/SIGTTIN/SIGTTOU` |
| 管道 | 4 个 64 B 匿名 pipe，读写端引用计数，`dup`/`dup2`，一段管道送入 `sink`，`EPIPE(-32)` 与 `SIGPIPE` |
| 重定向 | `cmd > path`、`cmd >> path`（`FD_APPEND`）、`cmd < path` |
| 虚拟内存 | 每台分片机许诺 15.9 MiB，最多 4 段；U-mode 与内核态缺页都按需兑现 |
| 分片机 | 存储 1024 × 4 KiB（4 MiB），全局位图；首次触碰领片，片只在整台分片机释放时归还 |
| 文件系统 | 只读 ramfs 承载测试程序；virtio-blk 上挂 FortunaFS v1，支持创建、追加、截断、删除、重命名和 inode/根目录回写 |
| 设备 | virtio-blk legacy/modern MMIO 与 8 槽写穿缓存；virtio-net；PCIe/xHCI/USB 主机栈、HCI、L2CAP/RFCOMM、HFP SLC、A2DP 源端 |
| memoria | `memoria` 是 PID 2，10 Hz，462 KB 权重住在自己的分片机里 |
| 行为智能 | 认知核仍是字符级定点 Q20、参数 1,447,936、十六路内核真值输入、10 Hz；旁边的语言模型是词级的，1200 万参数、50257 词表 |
| 机器 | `tools/machine/` 在窗口或控制台里直接启动这些 ELF，不经过 QEMU |

#### 虚拟内存与分片机

两个词指两件事：**虚拟内存**是许给分片机的一片广阔地址空间，只记账不占物理；**分片机**是一片隔出来的实际内存空间，一台一份 Sv32 页表、一份许诺。F003.28 之前两者是同一件事——页表里没有的地址就是错的地址，能用的上限等于静态分给它的几页。

- 分片机的表最多存 4 段（`base/size/prot`）。`vm_space_create_image` 末尾默认许下 `0x81008000`–`0x82000000` 共 15.9 MiB，页表不动。
- 存储是 1024 片 4 KiB 的全局池加位图。`frame_alloc` 清零后交付，`frame_free` 只回收池内地址。
- `vm_fault(space, va, write)` 查段表，命中就取片、写 `PTE_U_RW`、刷 TLB 并返回 0。U-mode 和 S-mode 缺页都走它；内核路径不推进 `sepc`，出错的那条指令重执一次。
- 4 MiB 存储对 15.9 MiB 许诺是四倍 overcommit，没有按分片机的配额。

`/vmtest` 覆盖低端写、跨窗口写、末页、fork 后隔离、存储耗尽（SIGSEGV）和许诺之外（SIGSEGV）六项。

`memoria` 一步是一个想法：输入是内核自己的 16 项真值——uptime 相位、节拍抖动、链路与音频状态、包速率、接收积压、进程与线程负载、磁盘活动、错误压力、链路抖动、偏置，加上它自己上一拍留下的四项；输出是一组驱动量。结构是一个链单元、三个子网（VKQ / QVK / KQV）、每个三个处理器，三个槽当时间层用。可塑性两条：通道级适应（习惯化，约一秒），读出层 Hebbian（分钟尺度，按新奇度开合），再加每 64 步一次向先验回拉。它按 10 Hz 跑，每 10 秒打一行报告。

F003.30 之后它是正经的后台进程，不是内核线程：PID 2、fair 类 priority 8、有自己的分片机，462,124 字节权重放在自己堆首而不是内核 BSS。`mem_init` 的第一次 `memset` 触发 113 次缺页，按需领下 113 片；日志是 `memoria: task 1 pid=2 shard=1`，随后 `vm: shard 1/1024 at 0x81008000 kernel`。

<a href="docs/assets/readme/kernel/fortuna-win-ps.png"><img src="docs/assets/readme/kernel/fortuna-win-ps.png" width="720" alt="RV32 机器窗口里的 Fortuna：storage 1024 x 4 KiB，memoria 是 pid 2"></a>

<p align="center"><sub>RV32 机器窗口里跑的 Fortuna：<code>storage 1024 x 4 KiB</code>、<code>memoria: task 1 pid=2 shard=1</code>、两条内核缺页，以及 <code>ps</code> 里 fair 列的 PID 2。</sub></p>

它仍然跑 S 模式，所以永远不会回 U 模式，也收不到信号：`kill 2` 能把 pending 置上，没有东西会消费它。它不可 `fork`、没有 `argv/envp`、不会 `exit`——常驻是设计，不是缺失。同样地，权重快照、unit 生长、hidden 加宽、NPC 层和语音生成在 `common/memoria/` 里都有实现，内核侧目前没有调用点；这份空缺逐条记在 [`docs/kernel/fortuna-tasks.md`](docs/kernel/fortuna-tasks.md)。

构建与验收：

```bash
cd src/kernel/fortuna
make            # kernel.elf
make test       # host 测试
make run        # QEMU，无盘
make disk
make run-disk   # QEMU，带 FortunaFS
```

clang + `ld.lld`，`--target=riscv32-unknown-elf -march=rv32imac -mabi=ilp32`，开着 `-Werror`。当前 `kernel.elf` 704,576 B：text 188,388、data 434,064、bss 5,380,928——其中 4 MiB 是 1024 帧页池，393 KB 是内嵌的 A2DP 音频。启动输出是 `Fortuna S-mode boot`、`shell ready`、`Fortuna user shell (U-mode)`，然后是 `fortuna> `。`make test` 输出 `fortuna process tests: OK`、`fortuna fd tests: OK` 和 `fortuna vfs tests: OK`。

#### 行为智能

学习对象从“猜出来的数据”换回“身处的世界”：不造数据集，直接对持续到来的下一个词元做预测。这一节第一版只写了方向，现在它下面有一个真模型、有一个可以对账的数字。

形状是词级的：1200 万参数，50257 词表，上下文 64，隐藏 3328，注意力宽 128，VQ 码本 8。语料 59 片、25.1 GB、约 125 亿词元，一段 10000 样本地吃。一块 RTX 5060 Ti 上大约 5300 样本/秒。

数字是：留出交叉熵 9.89 nat，最好 9.8927，同段的训练损失 9.75–9.85。这个落差就是实情——它在记住眼前这一片，比它在没见过的那片上学会语言要快。

步长按格号走，`lock = eta × 302,672`，不直接下发浮点。中点带一条 ±20% 的窄带发下去，带内由引擎自己挑；中点本身一格一格挪，只认留出读数：创新低就免费往下一格，连续三段没效果就挪一格，过了零点步长转负——反学习率，用来吃掉它刚造出来的过冲。这个负步长在十二段里回收了 0.030 nat 的过冲，而还有效的最深位置大约在 lock -700（2.4e-3），再深就不是修正而是崩。

诚实的边界。9.89 nat 大约是 19900 的困惑度；对着 50257 的词表乱猜是 10.82 nat / 50257，也就是说它只比闭眼猜好 2.5 倍，不多。用 `src/kernel/common/skill/lang/chat_talk.py` 生成，出来的是真词（人民币汇率、跆拳道、文化遗址），但拼不成句，贪心解码更是只肯吐逗号。另外，1200 万这个预算过半是嵌入：单是 50257 × 128 那张表就占了 643 万。

介质早就证明不是墙。40 GB 权重摊成 9,765,625 个 4 KiB 页，摆在单块 1 TB NVMe 上，每步按环形切片只碰 1%；机器是 i5-14600K、32 GB 内存、RTX 5060 Ti 加一块消费级固态。

- 建文件 87.7 秒，435 MB/s。
- 训练 60 秒 45 步，触及 45 亿参数次，读写各 17,166 MB，有效 571 MB/s，算力侧 0.75 G 乘加/秒。
- 整个 40 GB 过一遍 102 步、136 秒。

那次跑的是能力测试，不是收敛训练：初值伪随机、没有喂语料。它证明这条路在个人硬件上能走通，不证明它已经学会。

规模不再压在数据上。125 亿词元，比一个 1200 万参数的模型能有效吸收的量多得多；瓶颈回到了模型本身，以及驱动它的步长调度。

介质要分开说。NVMe 顺序写 1,915 MB/s，40 GB 21 秒落完；USB 接的 exFAT 盘 15–35 MB/s，同样 40 GB 要 20–39 分钟。

#### 平台

S-mode 以上的内核与平台无关。换板要提供的只有四项，每项都只用在一处：

| 需要 | QEMU virt | 内核里用在哪 |
| --- | --- | --- |
| RAM 起点 | `0x80000000` | `arch/riscv/linker.ld`、`vm.c` |
| 串口 | 16550 @ `0x10000000`，IRQ 10 | `drivers/uart.c`、`drivers/plic.c` |
| 中断控制器 | PLIC @ `0x0c000000`，S context 1 | `drivers/plic.c` |
| 定时器 | `rdtime` + `sbi_set_timer` | `trap.c` |

移植就是替换这四行——板级常量、串口驱动、定时器源、中断控制器；调度、虚拟内存、VFS 和 syscall 层不动。任何具备 S-mode 与 Sv32 的 RV32 核，只要按目标板的内存图重新链接，就能跑这份内核。

#### 边界

没有 swap、没有 COW、没有 `mmap`。虚拟内存只在创建分片机时由内核许下，U-mode 不能自己许。每台最多 4 段，兑现的页一律 `PTE_U_RW`，没有只读页也没有可执行位。存储不按分片机限额。没有嵌套目录。作业控制做到 `jobs/fg/bg` 和 `tcsetpgrp`，还没有完整的 POSIX 孤儿组规则。没有 ELF 加载——`exec` 从 VFS 取平铺的 `FEXE` 镜像。FortunaFS 没有块位图、没有 fsck，也不回收根目录 inode。

### RV32 机器

`tools/machine/` 是自造的 RV32 机器，不依赖 QEMU。它实现内核用到的 M/A/C 扩展、Sv32 地址翻译、CLINT/PLIC、SBI 定时器调用与 16550 串口，并在启动前把 ELF 装进内存。

| 构建 | 命令 | 产物 |
| --- | --- | --- |
| Win32 窗口 | `x86_64-w64-mingw32-gcc -O2 -std=c11 -Wall -Wextra -I tools/machine tools/machine/rv32.c tools/machine/win32.c -o build/machine.exe -lgdi32 -lcomdlg32 -lshell32 -mwindows` | `build/machine.exe` |
| Linux 控制台 | `gcc -O2 -Wall -Wextra -I tools/machine tools/machine/rv32.c tools/machine/main.c -o build/machine` | `build/machine` |
| 批处理验证器 | `x86_64-w64-mingw32-gcc -O2 -std=c11 -Wall -Wextra -I tools/machine tools/machine/rv32.c tools/machine/mtest.c -o build/mtest.exe` | `build/mtest.exe` |

窗口版是 110 × 30 字符网格，1509 × 1049，16 ms 定时器，每帧执行 40,000 条指令。它不提供 virtio-blk 与 virtio-net，内核驱动会干净地失败，所以跑的是无盘路径。换内核用 `Ctrl+O`、拖拽或命令行参数。

<a href="docs/assets/readme/kernel/fortuna-win-vmtest.png"><img src="docs/assets/readme/kernel/fortuna-win-vmtest.png" width="720" alt="RV32 机器窗口里的 vmtest"></a>

<p align="center"><sub>窗口版里跑 <code>/vmtest</code>：六项全 PASS，包括存储耗尽和许诺之外两条。</sub></p>

### 串口桥

`src/kernel/host/bridge/serial_bridge.py` 读取内核 COM1 输出的差量帧：

```text
A5 5A 01 COUNT [row col ch attr] CRC
```

然后把变化单元格转成 WebSocket 消息，供桌面「内核实况」窗口显示。没有这段桥，内核仍然会写 `0xB8000`，但桌面收不到画面。

## Forge

`interface/web/forge/` 是控制工作台：3R 机械臂结构树、3D 视口、Inspector、手动关节目标和 GRAB/SWEEP 演示。

| 初始场景：方块在 1.30 m | GRAB 后：工具尖端对齐 1.2396 m |
| --- | --- |
| ![Forge 3R 初始场景](docs/assets/readme/kernel/forge-v26-initial.png) | ![Forge 3R GRAB](docs/assets/readme/kernel/forge-v26-grab.png) |

![Forge 3R 与内核 VGA 同屏](docs/assets/readme/kernel/forge-arm-vga.png)

内核 VGA 显示 `±1.45 m` 工作空间、base 十字、`L/R/U/D` 四向标记、关节方向标签、左上小地图、目标/实际轨迹和 `vx/vy` 速度分解。

Forge 的 `TOY OFFROAD` 是 3R 控制链上的车辆 avatar：车身、`FL/FR/RL/RR` 四个轮关节和关节标签一起呈现，控制目标仍以 `q_target` 下发，实际关节角仍由 `0x03` 回传。`W/S` 前进/后退，`A/D` 打左/右前轮；四键互斥，前轮角度保留——先打轮再给油，车按这个角度走弧。四个轮子按车体位移滚转。车相机有 `任意 / 固定跟随 / 跟随 / 第一人称` 四个入口，`固定跟随` 记住选定时的相对机位。

| 打轮后前进：前轮 9°，车体 yaw 0.1027 | 固定跟随：W×10 后仍保持原构图 |
| --- | --- |
| ![Forge 车辆转向](docs/assets/readme/kernel/forge-vehicle-steer.png) | ![Forge 固定跟随](docs/assets/readme/kernel/forge-vehicle-fixed-follow.png) |

车辆模型是 `toy_offroad.gltf`：36 个节点、8 个网格、792 个三角形、6 个车轮关节。

## 桌面网关（MrHua）

`mrhua.py serve` 起一个本地 FastAPI 网关（默认 `33652`），页面入口 `/interface/web/mrhua/`。壳是窗口式的：启动器铺功能、灵体停在一边、对话窗按需打开，窗口位置与尺寸记在本地。这一线不碰引擎核心，业务逻辑在 `src/architecture/libertas/`。

| 窗口 | 现在能做什么 |
| --- | --- |
| 对话 | 一轮一问，回复走 `/api/chat/stream_token` 流式逐字；上下文靠记忆库检索拼，进出都写记忆 |
| 净室对话 | 一次性、整段上下文、不落盘：人格先定，每轮把「人格 + 全部历史」原样发模型，不裁剪；关窗、点 🔥、刷新页面都让后端把会话从内存里删掉，同一个 id 不能复活 |
| 开发者工具 · 哈希 | MD5/SHA1/SHA2 家族；「还原」只做字典比对——贴入、本机文件或运行时下载的公开常用表，命中给明文与条数，字典不入库 |
| 开发者工具 · 候选遍历 | 数字范围、定长字符集、清单、常见路径四类规则；单次最多 25 万条、并发到 256；请求头支持 `{x}`（候选）与 `{ip}`（随机地址）模板；命中即停并回显原文 |
| 只读层 / 瞄准镜 | 先加白名单再动手：按路径普查整站、单步带凭据请求、原始 HTML、HTTP/2、判定同时扫正文与响应头；指纹按 NVD 官方版本区间核对，候选排成队列交给排序层 |

两条边界写清楚。第一，遍历再快也只有一条出口，靶点按真实 IP 限速时该慢还是慢——绕过要换出口，不是加并发。第二，这些能力只对白名单里的自有资产开放，白名单存在 `<数据目录>\ctf_allow.json`，口令与 flag 一律不进仓库。

## 快速验证

渲染引擎：

```powershell
cd aevum
python -m http.server 8766 --directory .
```

```text
http://127.0.0.1:8766/engine/validate.html
http://127.0.0.1:8766/interface/web/world.html
```

x86 内核：

```bash
cd machine/x86
make clean && make all
make run
```

想看启动台读真盘，把整盘作为第二块盘挂进来。默认直接以可写方式打开（Kali 里的改动会真实落盘）；只想试读、不想动盘，就在 `-drive` 上加 `snapshot=on`，写操作会被丢进临时覆盖层、关窗即弃：

```bash
qemu-system-x86_64 -accel tcg -m 2G \
  -drive format=raw,file=os.img,if=ide,index=0 \
  -drive if=none,id=vdisk,file=/dev/sdX,format=raw \
  -device virtio-blk-pci,drive=vdisk -vga std
```

Windows 下 `/dev/sdX` 换成 `\\.\PhysicalDriveN`。启动后按 `D`，选盘，按 `Enter`。交棒后 guest 自己设显示模式：内核那层 80×25 文本栅格不会继承过去，`-vga std` 下 Kali 一般落在 1280×800；要别的分辨率在 Kali 里用 `xrandr`，或给 QEMU 加 `-device VGA,edid=on,xres=…,yres=…` 从外面限一个上限。

Fortuna（RISC-V，QEMU `virt`）：

```bash
cd src/kernel/fortuna
make
make test
make disk
make run-disk
```

`make run-disk` 启动后应看到 `fortunafs: mounted /disk, files 4` 和 `fortuna>`；无盘路径用 `make run`。`make test` 三行 `OK` 都要在。

桌面网关：

```powershell
cd aevum
.\venv\Scripts\python.exe mrhua.py serve
```

```text
http://127.0.0.1:33652/interface/web/mrhua/
```

改了 `app-shell.js` 或 `partials/` 之后要把 `interface/web/mrhua/js/scripts.json` 的版本号推一格，否则浏览器拿的是旧脚本。

## 测试记录

每次内核或 Forge 测试都必须留下记录，统一写在 [`TESTING.md`](TESTING.md)：测试对象、QEMU 启动命令、串口/桥端口、操作步骤、QEMU VGA 与 Forge 两侧证据、结论和发现的问题。

## 许可

代码是 **MPL-2.0**，见 [LICENSE](LICENSE)。行为准则见 [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md)，参与开发见 [CONTRIBUTING.md](CONTRIBUTING.md)。仓库地址：`https://github.com/Sky-zixin-yucai/Aevum`，国内镜像：`https://gitcode.com/AevumArk/Aevum`，维护邮箱：`open@mrhua.cn`。

角色模型、贴图和动作素材各自遵循原授权。代码许可证不覆盖这些资产。

## 相关文档

- 引擎架构：`engine/ARCHITECTURE.md`
- 引擎逐文件清单：`engine/JS-MODULES.md`
- x86 内核说明：`machine/x86/README.md`、`machine/x86/CONSTRUCTION.md`、`machine/x86/INTRO.md`
- Fortuna 目录说明：`src/kernel/fortuna/README.md`
- Fortuna 设计：`docs/fortuna/design.md`
- Fortuna 使用与验收：`docs/fortuna/usage.md`
- Fortuna 任务与空白清单：`docs/kernel/fortuna-tasks.md`
- Aevum 硬件路线：`docs/kernel/fortuna-tiny.md`
- 桌面网关（Libertas）目录说明：`docs/libertas/README.md`
- 网关架构与 API：`docs/architecture/libertas.md`、`docs/api/libertas_api.md`
- 目录边界：`STRUCTURE.md`
