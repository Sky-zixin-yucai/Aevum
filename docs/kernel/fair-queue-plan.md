# Fair 队列：静态最小堆方案（P14.1 已实现）

> 状态：P14.1 已实现并本地验收。fair READY 任务不再 16 槽线性扫描，改为静态最小堆；RT 优先和 idle 兜底不变。

## 目标

把 fair 类“选最小 `vruntime`”从每次扫描 16 个任务槽，改成取堆顶；插入、删除仍为 O(log 16)，不引入动态分配。

## 数据结构

```c
u8 fair_heap[TASK_MAX];   /* 堆里存任务槽号 */
u8 fair_pos[TASK_MAX];    /* 槽号在堆里的位置，0xFF 表示不在堆里 */
u8 fair_n;                /* 当前堆大小 */
```

约 33 字节 BSS；当前 P13.14 后 BSS 只剩 868B，放得下，但实现前要复测。

## 规则

- 只收 READY 的 fair 任务；RT、idle、RUNNING 不进堆。
- 比较键 `(vruntime, 槽号)`；`vruntime` 相等时槽号小的在上，保证可复现。
- `task_make_ready()`：fair 任务入堆。
- `task_make_running()`：fair 任务出堆。
- 阻塞、退出、被 RT 抢占：出堆。
- `task_pick_next_impl()`：先看 RT；没有 RT 取 `fair_heap[0]`；堆空才选 idle。

## 验收

- A1 四任务份额仍为 52.8 / 26.4 / 13.6 / 7.2。
- CPU-bound duel 的 `PREEMPTIONS` / `EXP` 不变。
- 长睡眠任务唤醒后不抢回历史 CPU。
- 相同 `vruntime` 按槽号稳定排序。
- P13.14 三层锁回归不退化。
- 先量 `pick_cycles`：16 槽线性扫描可能比堆更快；没有收益就不合。

## P14.1 实测

- `kernel.bin=100,296B`、`text=100,047`、`data=232`、`bss=18,460`、`__bss_end=0x9CFFC`。
- 旧窗口 `0x9D000` 只剩 4B；boot 第二段 104→112 扇区，总 232→240，`AEVUM_KERNEL_END=0x9E000`，余量 4,100B。
- A1 四任务一次通过：`52.80/26.40/13.60/7.20`，2 任务 `88.80/11.20`，与 P11.9/P13.14 基线逐位一致。
- 普通镜像启动后连续 4 次 `?` 均返回 `A5 5A 06 08`，CAPS 未被调度改动破坏。
- 本轮没有留 `pick_cycles` 的前后对照，因此只说“选出堆顶 + 入/出堆 O(log16)”，不宣称比线性扫描更快。P13.14 三层锁和全量 RT 矩阵未重跑。

## 边界

这不是完整 CFS/EEVDF：没有红黑树、没有 nice 精度、没有 per-CPU 队列。它只是把固定 16 槽的“取最小 `vruntime`”改成静态堆。
