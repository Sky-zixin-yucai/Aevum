# net

Fortuna App 的最小网络栈，跑在 `drivers/virtio_net.c` 之上。

## 分层

- Ethernet：14 字节头，识别 ARP `0x0806` 和 IPv4 `0x0800`。
- ARP：请求/应答、4 项缓存；收到 IP 包时学习源 MAC，保证 QEMU user-net 回包。
- IPv4：20 字节头、校验和、分片不重组；只接受本机地址和广播。
- UDP：接收队列 4 项，每项最多 1024 字节，记录目的端口。
- 控制端口：`5556` 是旧 goal 协议，`5557` 是 WAN intent 协议。

## 配置

guest 默认：

```text
ip          10.0.2.15
gateway     10.0.2.2
mask        255.255.255.0
goal port   5556
wan port    5557
wan server  10.0.2.2:5557
```

编译宏可覆盖：`AEVUM_NET_IP`、`AEVUM_NET_GATEWAY`、`AEVUM_NET_MASK`、
`AEVUM_WAN_SERVER_IP`、`AEVUM_WAN_SERVER_PORT`。
DHCP、TCP、TLS、鉴权均未实现。

## WAN 入口

设备永远主动发起，服务器只回复观察到的 UDP 源地址，因此可以穿过 NAT，
设备侧不需要公网入站端口。

```text
设备                          服务器
  HELLO  (device_id, joints) →
                             ←  HELLO_ACK (session, 500 ms, 0)
  HEARTBEAT / STATUS         →
                             ←  INTENT (BIND / JOINT / MOVE / TURN / STOP)
  RESULT + STATUS            →
```

WAN 头 20 字节：

```text
W | ver | type | flags | device_id u32 | session u32 | seq u32 | ttl_ms u16 | payload_len u16
```

- `type`：HELLO 1、HELLO_ACK 2、INTENT 3、RESULT 4、STATUS 5、HEARTBEAT 6、PING 7、PONG 8。
- `session` 由 HELLO_ACK 分配；后续 INTENT 必须匹配，`seq` 必须递增。
- `STATUS` 携带 8 个关节的 `q` 和 `target`，Q16.16。
- `WAN_MAX_WIRE` 532 字节（20 字节头 + 最多 512 字节 intent 负载）。

服务器：

```bash
python3 scripts/kernel/wan_server.py --listen 0.0.0.0:5557
python3 scripts/kernel/wan_server.py --demo --timeout 10
```

`--demo` 等第一台设备注册，声明两个关节，下发 `MOVE 1.0`，再打印回传的
`q/target`。QEMU 联调：

```bash
-netdev user,id=n0 -device virtio-net-device,netdev=n0
```

不需要 `hostfwd`：guest 主动发往 `10.0.2.2:5557`。

## 旧 goal 入口

`5556` 仍保留给 Forge 和 `udp_goal_smoke.py`。数据流：

```text
virtio-net RX → net_poll() → UDP 队列
  → rt_platform control_accept_goal()
  → goal_decode() → motion_submit()
  → 立即回 ACCEPTED/REJECTED
  → 每 3 个控制周期回 0x05 路径帧 + 0x53 goal status
```

```bash
python3 scripts/kernel/udp_goal_smoke.py --script move --distance 1.0
```

## 蓝牙 HCI 演示传输

这里不是射频蓝牙，也没有配对、加密或真实芯片。内核跑真实的 HCI 命令/事件
状态机，下面挂一个本地虚拟控制器，用来验证协议和驱动分层：

```text
HCI 命令/事件 → virtio-console → QEMU chardev(TCP) → bt_hci_demo.py
```

QEMU 侧：

```bash
python3 scripts/kernel/bt_hci_demo.py --listen 127.0.0.1:5558
qemu-system-riscv32 ... \
  -chardev socket,id=bt,host=127.0.0.1,port=5558 \
  -device virtio-serial-device \
  -device virtconsole,chardev=bt,nr=0
```

驱动协商 `VIRTIO_CONSOLE_F_MULTIPORT`：队列 0/1 是 port 0 的数据
RX/TX，队列 2/3 是控制 RX/TX。初始化时发送 `DEVICE_READY`，收到
`PORT_ADD` 后回 `PORT_READY`，再回 `PORT_OPEN`，之后数据队列才可用。
这部分握手是必需的，少了它 QEMU 会读走 host 数据但不会投递给 guest。

当前 HCI 流程：

```text
Reset → Read BD_ADDR → Set Event Mask
      → LE Set Scan Params → LE Set Scan Enable
      → LE Advertising Report
```

建立 ACL 连接：

```text
bt connect c8:24:78:9a:c0:27
bt status
bt disconnect
```

`bt connect` 发 HCI `Create Connection`（opcode `0x0405`），控制器回
`Command Status` 后再回 `Connection Complete`；内核打印：

```text
bt: connecting c8:24:78:9a:c0:27
bt: connected c8:24:78:9a:c0:27 handle=00000001
```

`bt disconnect` 发 HCI `Disconnect`（opcode `0x0406`），等待
`Disconnection Complete`。这里的地址是 HCI wire order 的反向显示顺序，
shell 接受常见的 `aa:bb:cc:dd:ee:ff` 写法。

串口输出：

```text
bt: hci transport up
bt: reset ok
bt: local 66:55:44:33:22:11
bt: scanning
bt: adv 11:22:33:44:55:66 name=Fortuna-BLE rssi=-42
```

虚拟控制器会模拟 `Fortuna-BLE`、`Aevum-Sensor`、`Edifier-BT` 三台设备。
它只支持演示所需命令，未知命令回 `Command Complete(status=1)`。

一条命令同时验收 WAN 和 HCI：

```bash
bash scripts/kernel/demo_bt_wan.sh
```

脚本会构建内核、启动 WAN 服务器和虚拟控制器、跑一个 QEMU guest，并断言
WAN 关节移动、HCI Reset、本地地址和 LE 广播都出现。

连接状态机单独验收：

```bash
python3 scripts/kernel/test_bt_connect.py
```

脚本通过串口输入 `bt connect c8:24:78:9a:c0:27`，断言内核收到
`Connection Complete`，再输入 `bt disconnect`，断言控制器收到
`Disconnect` 并回 `Disconnection Complete`。这里的对端是虚拟控制器；
它能证明 HCI 状态机，但不能证明 RF 或真实耳机。

## 边界

- 只有单播 IPv4/UDP，没有分片、ICMP、DNS。
- UDP 不保证顺序和去重；WAN 用 `session + seq` 做最小重放保护，
  没有加密、签名或 HMAC，公网部署前必须补。
- `WAN_TYPE_DISCOVER/ANNOUNCE` 只预留了类型号，局域网发现尚未实现。
- 真实 LAN 需要改静态地址或补 DHCP。
- 旧 goal 和新 intent 目前是两个外部入口；后续应把 5556 适配到 intent
  或直接废弃。
- 蓝牙只有 HCI 字节流和扫描演示；没有 RF、配对、加密、GATT 或连接管理，
  virtio-console 也只适合本地演示和 CI。
