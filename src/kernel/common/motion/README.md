# common/motion

目标跟踪层，位于 `common/geometry` 之上。它把外部 goal 变成一条有界路径，
并在执行中接受新目标。

## 策略

| 项 | 值 |
|---|---:|
| 速度 | 0.30 m/s |
| 转向半径 | 0.50 m |
| 到位容差 | 0.01 m |
| 队列 | 4 |
| `DRIVE` 长度 | 1000 m |
| `DRIVE` 超时 | 1,000,000 tick |
| 普通目标超时上限 | 6000 tick |

这些是 motion 的策略，不是协议字段；换车/换场地时可以改这里。

## 行为

- `MOVE`：从当前位姿沿当前切向生成 `LINE`，长度取 `DISTANCE`。1.0 m 与 0.5 m
  是同一原语的不同参数。
- `TURN`/`ORBIT`：从当前位姿生成 `ARC`；正角左转、负角右转，圆心由当前切向
  和半径计算，`a0 = yaw ∓ π/2`。
- `DRIVE`：沿当前切向生成 1000 m 长 `LINE`，直到新目标或 `STOP`。
- `STOP`/`HOLD`：调用 `path_hold()`，速度置 0，保留当前 `s` 和位姿。
- 新目标以 `path_status_get()` 的当前 `x/z/dx/dz` 和内部 `yaw` 为起点重规划，
  不回起点；圆弧执行中用 `yaw = start_yaw + sweep*t` 跟踪。
- `goal_id` 单调递增；旧包/重复包返回 stale。默认 latest-wins，
  `GOAL_FLAG_APPEND` 才入队。
- `GOTO` 目前返回 `UNSUPPORTED`。

## 边界

- 没有编码器/IMU 反馈；QEMU 里位姿来自路径积分，真车重规划是开环。
- `ttl_ms` 未按时间过期；`DRIVE` 的 deadman 未实现。
- 只做平面 `(x,z)`，没有坡度和悬挂。

## 测试

```bash
make test
```

host 测试在 `../tests/motion/test_motion.c`（相对本目录），覆盖 MOVE 1 m、左右 90°、执行中替换、
`APPEND`、`DRIVE/STOP`。
