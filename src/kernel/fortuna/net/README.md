# net

Fortuna App 的最小网络栈，跑在 `drivers/virtio_net.c` 之上。

## 分层

- Ethernet：14 字节头，识别 ARP `0x0806` 和 IPv4 `0x0800`。
- ARP：请求/应答、4 项缓存；收到 IP 包时学习源 MAC，保证 QEMU user-net 回包。
- IPv4：20 字节头、校验和、分片不重组；只接受本机地址和广播。
- UDP：控制端口 `5556`，接收队列 4 项，每项最多 1024 字节。

## 配置

guest 默认：

```text
ip      10.0.2.15
gateway 10.0.2.2
mask    255.255.255.0
port    5556
```

编译宏可覆盖：`AEVUM_NET_IP`、`AEVUM_NET_GATEWAY`、`AEVUM_NET_MASK`。
DHCP、TCP、TLS、鉴权、重放保护、心跳/看门狗均未实现。

## 数据流

```text
virtio-net RX → net_poll() → UDP 队列
  → rt_platform control_accept_goal()
  → goal_decode() → motion_submit()
  → 立即回 ACCEPTED/REJECTED
  → 每 3 个控制周期回 0x05 路径帧 + 0x53 goal status
```

## QEMU

```bash
-netdev user,id=n0,hostfwd=udp:127.0.0.1:5556-:5556 \
-device virtio-net-device,netdev=n0
```

宿主发：

```bash
python3 scripts/kernel/udp_goal_smoke.py --script move --distance 1.0
```

## 边界

- 只有单播 IPv4/UDP，没有分片、ICMP、DNS。
- 无连接状态；UDP 收到即处理，不保证顺序和去重，靠 `goal_id` 判 stale。
- 真实 LAN 需要改静态地址或补 DHCP；WAN 还没有入口。
