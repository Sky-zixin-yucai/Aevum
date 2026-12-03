# 三内核 100 Hz 硬实时跑分矩阵

统一口径：周期 `P=10 ms`、截止期 `D=10 ms`、每轮 1000 周期、同一轮内 0/4/8/12 个低优先级 CPU-bound 后台任务。硬实时判据先看 `deadline miss` 和 `overrun`，再看最大延迟/抖动；绝对执行时间只在同一时钟口径内比较。

## 已完成

| 内核 | 运行环境 | 后台 0 max/p99/jitter/exec (us) | 4 | 8 | 12 | miss / overrun |
| --- | --- | --- | --- | --- | --- | --- |
| Fortuna App | QEMU virt，宿主墙钟 | 593 / 136 / 505 / 386 | 609 / 217 / 513 / 382 | 663 / 191 / 612 / 398 | 697 / 192 / 611 / 399 | 全部 0 / 0 |
| x86 宿主 | QEMU i386 `-icount` 确定性 | 7 / 0 / 20 / 350 | 8 / 0 / 185 / 350 | 9 / 0 / 376 / 350 | 9 / 0 / 563 / 350 | 全部 0 / 0 |
| x86 宿主 | QEMU i386 宿主墙钟 | 164 / 40 / 379 / 386 | 194 / 110 / 8184 / 1785 | 340 / 60 / 1204 / 669 | 167 / 70 / 2423 / 1486 | 全部 0 / 0 |
| Fortuna Tiny | ESP32-C3 实机 | 待上板 | 待上板 | 待上板 | 待上板 | 未测 |

表中的 App 与 x86 墙钟列不是同一台宿主、也不是同一工作量：App 的控制工作是共享几何 `path_step()`（约 0.38–0.40 ms），x86 用 `RT_WORK_US=350` 的固定忙等；两者的 `exec` 接近，但 App 的绝对延迟包含 QEMU virt 定时器和 TCG 路径。只能据此判断“是否掉 deadline”，不能据此给 CPU 性能排名。

共享进程层 `common/proc` 接入 App 与 Tiny 后回归：App 0 后台单轮 `max=757 / p50=56 / p99=123 / jitter=662 / exec=426`（us），`miss=0`、`overrun=0`、`span=1000 ticks`；与接入前的 593–702 us 区间同一量级，说明进程身份/信号/进程表下沉没有动到控制环路径。

## 复现

App：

```bash
cd src/kernel/fortuna
make clean && make RT_BG_TASKS=0 all
timeout 45 qemu-system-riscv32 -machine virt -m 128M -nographic \
  -bios default -kernel build/rv32/kernel.elf
```

后台 4/8/12 只改 `RT_BG_TASKS`。App 线程表 16 槽，12 后台正好占满。

x86 确定性：

```bash
RT_ICOUNT=1 RT_BG_TASKS=0 RT_WORK_US=350 REPS=3 TIMEOUT=60 \
  tests/kernel/rt/run-rt.sh /tmp/x86-rt-ico-350-bg0
```

x86 宿主墙钟：去掉 `RT_ICOUNT=1`。后台 4/8/12 只改 `RT_BG_TASKS`。墙钟样本若 `late/wake_miss/sleep_fail` 非 0 或 jitter 出现整 tick 级离群，按 `HOST_INVALID` 处理，不能算进三次。

Tiny 上板后：

```bash
cd src/kernel/fortuna-tiny
make RT_BG_TASKS=0 all
# tools/make-image.ps1 image + tools/flash.ps1 -Port COMx
```

后台 4/8 只改 `RT_BG_TASKS`；Tiny 任务表与进程表均为 12，4 个核心任务加 8 个后台正好占满。

## 判读

- App 四档全部 `miss=0 overrun=0`，最大延迟 697 us，占 10 ms 周期的 7%；12 个后台没有把控制环推过截止期。
- x86 确定性四档最大延迟 9 us、零 miss；宿主墙钟的最大延迟被宿主调度放大到 194–340 us（4/8 后台），并出现一次 8.184 ms 抖动离群，但未掉 deadline。
- Tiny 还没有实机样本，当前只能确认 host 测试、链接和 100 Hz 中断代码路径存在；在三内核排名里必须标记为“未测”，不能按 App 的结果推断。
- 目前没有掉队者：App 与 x86 都零 miss。若 Tiny 上板后出现 miss，优先查 SYSTIMER 比较器重装、CPU 中断 1 的使能/清除和 `mstatus.MIE` 返回路径，而不是先怀疑 RT 队列。
