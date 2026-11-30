# 内核能力接口 v1（P14.2）

> 状态：P14.2 已实现并本地验收。这是“能力通用、硬件不通用”的边界：内核只描述几何、机体、命令回执和状态；PWM、引脚、编码器、急停接线由适配器负责。

## 帧格式

所有上行帧统一为：

```
A5 5A TYPE COUNT [COUNT * i32 little-endian] XOR
```

`XOR` 是从 `A5` 到最后一个 payload 字节的逐字节异或；`COUNT` 是 4 字节字段数，不是字节数。

## 0x06 CAPS

请求：空闲态发送 ASCII `?`。回复 `0x06`，8 个字段：

| 字段 | 含义 |
|---|---|
| `version` | 能力接口版本，当前 1 |
| `geometry` | 位 0 `LINE`，位 1 `ARC` |
| `channels` | 已注册通用执行器通道数，当前 0 |
| `flags` | 位 0 `PATH`，位 1 `BODY`，位 2 `RT`，位 3 `ACK` |
| `tick` | 当前 PIT tick |
| `path_kind` | 0 无，1 LINE，2 ARC |
| `path_state` | 0 IDLE，1 RUN，2 DONE，3 FAULT |
| `path_fault` | 0 无，1 GEOM，2 SPEED，3 TIMEOUT |

`channels=0` 是事实，不是省略：当前内核没有 GPIO/PWM/编码器驱动，执行器通道由外部适配器实现。

## 0x07 ACK

所有会改变状态的命令在解析并执行后立即回一帧 `0x07`，字段：

| 字段 | 含义 |
|---|---|
| `cmd` | 1 J，2 B，3 R，4 F，5 P；6 是 CAPS，不回 ACK |
| `result` | 0 OK，1 REJECTED，2 UNSUPPORTED |
| `state` | 路径命令填当前 `path_state`，其它填 0 |
| `fault` | 路径命令填当前 `path_fault`，其它填 0 |

`?` 只回 CAPS，不再回 ACK，避免一次查询两帧。

## 命令

| 命令 | 载荷 | 语义 |
|---|---|---|
| `?` | 无 | 能力查询 |
| `P` | `u8 kind` + 8 × `i32` | 几何路径；kind=1 LINE，kind=2 ARC |
| `B` | `u8 n` + n × 4 × `i32` | 平面机体描述 length/min/max/home |
| `J` | `u8 n` + n × `i16` | 关节目标，单位 0.001 rad |
| `R` | 无 | 释放手动，回自动 |
| `F` | 无 | 请求全量 VGA 帧 |

`P` 的 8 个字段：

```
LINE: x0 z0 x1 z1 speed tol timeout reserved
ARC :  cx cz r a0 sweep speed tol timeout
```

单位是 Q16.16；`speed` 为 m/s，`tol` 为 m，`timeout` 为控制周期数，`<=0` 用默认值。`reserved` 当前忽略。

## 实测

普通镜像 `kernel.bin=100,488B`，QEMU TCP 串口：

- `?` → `0x06 [1,3,0,15,tick,0,0,0]`，`channels=0`、`flags=15`。
- 退化 `P`（全 0 LINE）→ `0x07 [5,1,3,1]`，拒绝且路径进入 `FAULT/GEOM`。
- 合法 `P`（0.4 m LINE，0.3 m/s）→ `0x07 [5,0,1,0]`，接受且路径进入 `RUN`。
- `B` 长度全 0 → `0x07 [2,1,0,0]`，拒绝。
- `F` → `0x07 [4,0,0,0]`，接受。
- 所有帧 XOR CRC 均通过。

## 边界

- 目前只有 `LINE/ARC`，没有 `POLYGON`、平面/多面体、轨迹队列、闭环反馈。
- `channels=0`；通用 channel 命令尚未实现，等硬件适配器接入时再定 `channel_set(id,value)`，不能把 PWM 频率/引脚塞进内核。
- ACK 只覆盖已解析的合法帧；UART 层因载荷长度/关节数越界而丢弃的帧不会回 ACK。
- 这是单控制上下文，不是多机编排；没有心跳/急停帧，急停必须由硬件串在驱动使能或电源路径上。
