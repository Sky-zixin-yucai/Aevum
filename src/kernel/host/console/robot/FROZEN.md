# x86 参考实现：已封存

状态：自 2026-12-03 起，`src/kernel/host/console/robot/` 只作为**只读参考实现**保留。

## 为什么封存

三内核对比已经定稿：x86 宿主是历史基线，两条 RISC-V 内核（`fortuna/`、`fortuna-tiny/`）
才是交付目标。继续在 x86 上加进程/调度功能，只会让同一职责出现第三份实现，
和“职责唯一、可共享就进 `src/kernel/common/`”的约束冲突。

## 规则

- 不再向本目录新增进程、调度、几何或 RT 夹具功能。
- 新语义只进 `src/kernel/common/`，再由 `fortuna/` 与 `fortuna-tiny/` 接入。
- 只有为了让基线保持可构建、可跑分（例如工具链或脚本失效）才改本目录，
  且必须单独提交，说明“这是基线维护，不是新功能”。
- 本目录仍是三内核矩阵的历史基线，已发布的 x86 数字不重算。

## 当前用途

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
