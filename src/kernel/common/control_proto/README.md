# common/control_proto

外部控制面的共享协议层。它只描述“去哪里”，不描述“怎么动”。

## goal

目标帧：

```text
G(0x47) | version(1) | flags | kind
goal_id u32 LE | ttl_ms u16 LE | count u8 | reserved
count × (type u8 | len u8 | value len bytes LE)
```

- 固定头 12 字节，整帧上限 64 字节，最多 8 个参数。
- `len` 只接受 1/2/4，值按小端有符号扩展。
- 未知参数原样保留，由 motion 层决定是否使用；未知 `kind` 由 motion 层拒绝。
- `GOAL_FLAG_APPEND` 表示排到队尾，否则默认 latest-wins。

原语与参数：

| kind | 值 | 必需参数 |
|---|---:|---|
| `MOVE` | 1 | `DISTANCE` |
| `TURN` | 2 | `ANGLE` |
| `ORBIT` | 3 | `ANGLE`，可选 `RADIUS` |
| `DRIVE` | 4 | 无 |
| `STOP` | 5 | 无 |
| `HOLD` | 6 | 无 |
| `GOTO` | 7 | `X`、`Z`，可选 `YAW`（尚未实现） |

参数类型：`DISTANCE=1`、`ANGLE=2`、`X=3`、`Z=4`、`YAW=5`、`RADIUS=6`。

## status

`0x05` 路径状态帧由 `status.c` 编码，UART 调试输出和 UDP 回传共用同一份实现。
格式保持 `A5 5A 05 0D + 13×i32 LE + XOR`。

`0x53` goal status 是 16 字节定长帧：

```text
S(0x53) | version(1) | state | kind
goal_id u32 | fault | reserved | tick u32 | reserved2
```

状态：`IDLE/ACCEPTED/RUN/DONE/SUPERSEDED/REJECTED/HOLD`。
故障：`NONE/BAD_FRAME/UNSUPPORTED/BAD_PARAM/STALE/GEOM/TIMEOUT`。

## intent

WAN 的唯一外部意图入口。它不替代 goal，而是把“外部应用 → 内核”的入口
收成一个帧。

```text
I(0x49) | version(1) | op | flags
intent_id u32 LE | ttl_ms u16 LE | argc u8 | reserved
argc × (type u8 | len u16 LE | value len bytes)
```

- 固定头 12 字节，整帧上限 512 字节，最多 8 个参数。
- `len` 是 u16，单参数最大 256 字节。
- op：`BIND=1`、`JOINT=2`、`MOVE=3`、`TURN=4`、`STOP=5`、`HOLD=6`、`PING=7`。
- arg：`JOINTS=1`、`TARGETS=2`、`DISTANCE=3`、`ANGLE=4`。
- 结果：`ACCEPTED=1`、`REJECTED=2`、`STALE=3`、`UNSUPPORTED=4`、`BAD_FRAME=5`。

`MOVE` / `TURN` 只有在已 `BIND` 关节时走关节映射，否则退回旧 goal 的
motion 路径。

## joint

最小可编程关节接口。外部应用声明“有几个关节、每个关节的位置/限位/增益”，
内核不识别机械形状，也不自动推导关节数。

绑定 blob：

```text
count u8 | reserved u8
count × 24 字节：
  id u8 | axis u8 | flags u8 | reserved u8
  home i32 | min i32 | max i32
  forward i32 | turn i32
```

- 所有位置量都是 Q16.16。
- `forward`：每米对应的关节增量；`turn`：每弧度对应的关节增量。
- `MOVE d`：`target[i] += forward[i] * d`，再按 `min/max` 钳位。
- `TURN a`：`target[i] += turn[i] * a`。
- `JOINT`：直接给绝对目标，长度必须等于 `count * 4`。
- `joint_tick()` 每个控制周期向目标缓动，`joint_hw_write(id, q)` 是 weak
  BSP 钩子，默认空实现；真实板级驱动覆盖它即可写硬件。
- 最多 `JOINT_MAX=8` 个关节。

### 板子上的形状（S31 串口）

这台机器只有串口这一个面，所以最小接口在这里就是一行：

```text
joint <q0> <q1>      两个都是 Q16.16 的十六进制，和位姿行 s31: p 同一口径
```

桥/页面把世界点换成半径、方位，再换成关节目标发下来；内核按绑定表钳位后写入，
并记住“外部现在攥着关节”（动作层不再出目标），`free` 交回给行为层。内核里没有
极坐标、没有量程常数、没有正反手——换一台机器只换绑定表，这一行不用改。

## 边界

- 不解析执行量（PWM、舵角、速度、加速度），这些由 motion/驱动决定。
- 不做鉴权、加密、重放保护；这些属于网络传输层，当前未实现。
- `ttl_ms` 已进帧和结构体，但还没有按时间过期。
- `joint` 是外部声明的增益映射，不做逆运动学、不做碰撞检测。

## 测试

```bash
make test
```

host 测试在 `../tests/control/test_goal.c` 和 `../tests/control/test_intent.c`（相对本目录，
目录名按被测模块记作 `control`），覆盖编解码、
TLV、关节绑定、位移/转向映射、钳位和错误帧。
