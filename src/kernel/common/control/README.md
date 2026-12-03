# common/control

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

## 边界

- 不解析执行量（PWM、舵角、速度、加速度），这些由 motion/驱动决定。
- 不做鉴权、加密、重放保护；这些属于网络传输层，当前未实现。
- `ttl_ms` 已进帧和结构体，但还没有按时间过期。

## 测试

```bash
make test
```

host 测试在 `tests/host/test_goal.c`，覆盖编解码、TLV、截断和错误帧。
