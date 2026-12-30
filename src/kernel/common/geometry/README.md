# 共享几何动作层

## 负责什么

- Q16.16 定点数：`fx_mul`、`fx_div`、`isqrt64`、`fx_sqrt`。
- 三角查表：`fx_sin`、`fx_cos`、`fx_rad`，角度单位是 Q16.16 弧度。
- 1D 几何族：`LINE` 线段和 `ARC` 圆弧；`t` 是归一化弧长，不是时间。
- 100 Hz 路径执行器：`path_line_start` / `path_arc_start` / `path_step` /
  `path_status_get`。每周期只推进弧长 `s += v*dt`，再从几何族求点、切向和曲率。

## 不负责什么

- 不存油门、转向、轮速或关节角，不做固定动作表。
- 不做车辆运动学、轮距/轴距换算、PWM 或编码器闭环；这些属于身体层。
- 不做页面本地积分，不把 `t` 当时间用。

## 为什么放在 `src/kernel/common/geometry`

x86 宿主内核已经有一份等价实现；Fortuna App 和 Fortuna Tiny 都需要同一套
几何契约。先在两个 RISC-V 内核实际复用，避免各写一份后分叉。等 x86 也切过来，
这份就是三内核唯一的几何实现。

## 数据类型

模块只依赖 `geom_types.h`，不包含 libc。`geom_i32` / `geom_i64` 分别是
32/64 位有符号整数；调用方传 `int32_t` 或内核自己的 `i32` 都可以，因为底层
类型相同。

## 验证

```sh
cd src/kernel/common/geometry
clang -std=c11 -O2 -Wall -Wextra -Werror -I. \
  fixed.c trig.c line.c arc.c path.c ../tests/geometry/test_geometry.c \
  -o /tmp/test_geometry
/tmp/test_geometry
```

覆盖：线段长度/插值/投影/退化、圆弧长度/点/切向/曲率/顺逆时针、路径开始/
推进/完成/超时/超速/退化，以及通用 `path_start` 入口。

## 边界

- 目前一次只能执行一个路径实例；多动作队列由上层调度，不在几何层做。
- `PATH_DT=655` 是 100 Hz 的 Q16.16 秒；换控制周期必须同时改这个常量。
- 没有硬件 FPU 依赖；C3 上不需要软浮点 ABI。
- 还没有接 UART `P` 命令和 `0x05` 状态帧；协议适配放在各内核的通信层。
