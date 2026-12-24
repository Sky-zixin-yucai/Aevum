# x86 参考实现：已解除封存，转岗为启动台

状态：2026-12-03 起封存为只读参考；**2026-12-25 解除封存**。现在这个目录有两个身份，
一个仍然冻结，一个重新开始长。

## 两个身份

1. **Fortuna 的行为与测试参考（仍然冻结）**：进程语义、wait 状态编码、SIGCHLD、孤儿回收、
   线程组、退出环以本目录实现为准，但不再新增进程/调度/几何/RT 功能。
2. **AEVUM 启动台（解冻部分）**：`D` 页的磁盘识别面板 + `Enter` 交棒。
   它解决的是"整盘安装过的操作系统（例如移动硬盘上的 Kali）怎么在 Windows 里用起来"：
   QEMU 出硬件，我们的内核只做**识别一盘 + 显示一页 + 把引导交还给 BIOS**，
   盘上的系统自己带内核和引导程序，我们不接管它的 CPU，也不给它画界面。

## 为什么当初封存

三内核对比已经定稿：x86 宿主是历史基线，两条 RISC-V 内核（`fortuna/`、`fortuna-tiny/`）
才是交付目标。继续在 x86 上加进程/调度功能，只会让同一职责出现第三份实现，
和"职责唯一、可共享就进 `src/kernel/common/`"的约束冲突。

## 为什么解冻

启动台不是第四份进程实现：它不碰 `task.c`、不碰 `proc/`，只新增一条
"读盘 → 认盘 → 交棒"的窄路径（`kernel/disk/`、`kernel/pci/`、`app/panel/`、
`arch/x86/cpu/boot/chain16.asm`）。盘上的系统一旦接管，控制权就不再回来。

## 现在的规则

- **进程、调度、几何、RT 夹具仍然不再新增**。新语义进 `src/kernel/common/`，再由
  `fortuna/` 与 `fortuna-tiny/` 接入。
- **盘与交棒路径可以继续做**：只读探测（ATA PIO、virtio-blk）、分区表解析、页面显示、
  交棒跳板。写盘、改盘上引导程序、替盘上系统出界面，都不在本目录范围内。
- 改 `kernel/disk/`、`app/panel/`、`arch/x86/cpu/boot/chain16.asm` 之后必须真机/真镜像验一遍：
  面板要能列出盘并给出正确 verdict，`Enter` 要能让盘上的引导程序接手。
- 只有为了让基线保持可构建、可跑分（例如工具链或脚本失效）才改冻结部分，
  且必须单独提交，说明"这是基线维护，不是新功能"。
- 已发布的 x86 跑分数字仍然不重算。

## 当前用途

- `D` 页启动台：列出 IDE 与 virtio-blk 整盘、分区表、可引导判定，`Enter` 交棒。
- `tests/kernel/rt/run-rt.sh` 的 x86 确定性/墙钟跑分基线。
- 进程语义的参考：wait 状态编码、SIGCHLD 通知、孤儿回收、线程组、退出环。
  这些语义在迁入 `common/proc` 前，以本目录的实现为准。

## 待迁出的重复职责

| x86 位置 | 与共享层的关系 | 处理 |
| --- | --- | --- |
| `lib/fixed`、`lib/math/trig`、`lib/geom/line|arc` | 与 `common/geometry` 同职责，内容 DIFF | 未迁，需单独回归 |
| `app/rtbench/rtbench.c` | 自带计时/统计，未接 `common/rt` | 未迁，需拆分测量与 workload |
| `kernel/task/task.c` | 3 级轮转，和 `common/sched` 的 RT32+fair 不同策略 | 不硬并，需策略参数化 |
| `kernel/proc/process.c` | 线程组、退出环、快照等进程语义 | 通用部分已开始下沉到 `common/proc` |
