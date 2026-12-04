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
python3 ops/scripts/kernel/wan_server.py --listen 0.0.0.0:5557
python3 ops/scripts/kernel/wan_server.py --demo --timeout 10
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
python3 ops/scripts/kernel/udp_goal_smoke.py --script move --distance 1.0
```

## 蓝牙 HCI

`net/bt.c` 是传输无关的 HCI 主机状态机。启动时先尝试真实 USB，失败才回退
virtio-console 虚拟控制器：

```c
if (usb_hci_init() == 0) {
    bt_usb = 1;                 /* 真实 USB 适配器 */
} else if (virtio_bt_init() == 0) {
    ...                         /* 本地虚拟控制器 */
}
```

### 真实 USB 适配器

`drivers/pci.c` 在 QEMU `virt` 的 PCIe ECAM `0x30000000` 上找 xHCI，
`drivers/xhci.c` 初始化命令环、事件环、端口复位、地址分配和控制/中断端点，
`drivers/usb_hci.c` 把 HCI 命令包转成 EP0 class request，事件从中断 IN
读回。当前固定匹配 `8087:0026`（Intel AX201 蓝牙）。

宿主准备（Windows + WSL2 + usbipd-win）：

```powershell
usbipd list
usbipd bind --busid=1-14 --force
usbipd attach --wsl --busid=1-14
```

WSL 里确认设备并让出内核驱动：

```bash
lsusb -d 8087:0026
sudo hciconfig hci0 down
sudo rmmod btusb
```

`btusb` 必须先移除或解绑，否则它挂起的中断 URB 会抢走 HCI 事件，guest
只能看到 NAK 或空事件。

QEMU：

```bash
qemu-system-riscv32 -machine virt -m 128M -display none -monitor none \
  -kernel src/kernel/fortuna/build/rv32/kernel.elf -serial stdio \
  -device qemu-xhci,id=xhci \
  -device usb-host,hostbus=1,hostaddr=2,bus=xhci.0
```

`hostaddr` 以 WSL `lsusb` 为准；重新 attach 后可能从 `2` 变成 `3`。

串口预期：

```text
usb: device 00008087:00000026
usb: config 1 intr ep 0x00000081
bt: usb transport
bt: hci transport up
bt: reset ok
bt: local ...
bt: scanning
bt: connecting ...
bt: connected ... handle=0x0100
```

shell：

```text
bt connect c8:24:78:9a:c0:27
bt status
bt disconnect
```

`bt status` 连接后为 `state connected`。Create Connection 若回
`status=0x04`，是 Page Timeout，表示对端没有回寻呼；把耳机切到可连接
或配对状态再试。

测试结束把适配器还给 Windows：

```powershell
usbipd detach --busid=1-14
usbipd unbind --busid=1-14
```

### HFP 与内核事件通知

真实耳机连上后，内核继续在 ACL 上跑 HFP AG：SSP Just Works 认证、加密、
L2CAP 信令、RFCOMM `SABM0/PN/SABM6/MSC`，进入 SLC 后按耳机发来的
`AT+BRSF`、`AT+CIND=?`、`AT+CIND?`、`AT+CMER` 逐条回 `OK`。

实测这副耳机（EDIFIER W820NB）不接受带外 `RING`：SLC 建立、`+CIEV: 3,1`
和 `RING` 都发出去了，耳机仍只放自己的开关机提示音。带内铃声要走 SCO
音频，内核还没实现，所以通知改为走宿主：

```text
notify kernel up
```

内核把 `FORTUNA <text>` 打到网关 UDP `5558`，宿主脚本收到后弹 Windows
桌面通知：

```bash
python3 tools/notify_listen.py          # 只弹窗
python3 tools/notify_listen.py --sound  # 弹窗 + 系统提示音
```

`bt connected`、`hfp ready`、`bt disconnected` 三个内核事件会自动触发。
QEMU 需要带上一块网卡：

```bash
qemu-system-riscv32 -machine virt -m 128M -display none -monitor none \
  -kernel build/rv32/kernel.elf -serial stdio \
  -device qemu-xhci,id=xhci -device usb-host,hostbus=1,hostaddr=4,bus=xhci.0 \
  -device virtio-net-device,netdev=n0 -netdev user,id=n0
```

### A2DP 放音（耳机播放内核的人声）

`audio on` 把蓝牙切到 A2DP 媒体模式：`bt.c` 在经典链路建立后不再进 HFP，
而是交给 `a2dp.c` 跑 AVDTP 状态机——L2CAP 信令（PSM `0x19`）→ Discover →
GetCapabilities → SetConfiguration（44.1kHz / Joint Stereo / 16 blocks /
8 subbands / Loudness / bitpool 53）→ Open → 媒体通道 → Start → 每 14.51ms
发一个 RTP 包（`1 字节帧数 + 5 个 119 字节 SBC 帧`）。

**编码器不在内核里**：宿主 `tools/make_sbc.py` 用 libsbc 把 WAV 编成定长记录
（`tools/notify_sbc.bin`），内核构建时用 `xxd -i` 内嵌。这样内核负责的是
蓝牙音频链路本身（AVDTP + RTP + 发送节奏），不背 SBC 编码器的风险；也不用
在运行时额外跑一个喂包进程。

```bash
# 1. 换 WAV 就重新编一次（可选，仓库里已带现成的 bin）
python3 tools/make_sbc.py tools/notify_voice.wav tools/notify_sbc.bin

# 2. 编译并一条命令试听
make all
python3 tools/play_a2dp.py            # 默认 C8:24:78:9A:C0:27
python3 tools/play_a2dp.py <MAC>      # 换副耳机
```

`play_a2dp.py` 会启 QEMU、`audio on`、`bt connect <MAC>`，等 `a2dp: done`
后退出；串口上能看到 `streaming packets=660` → `done packets=660`，660 包
正好 9.58 秒音频，实测 9.7 秒放完，约 68 包/秒（实时）。

试听前同样要把适配器让给 QEMU（`sudo service bluetooth stop` +
`sudo rmmod btusb` + `usbipd attach`），否则 `usb-host` 抢不到设备。

### 虚拟控制器演示

这条路径没有射频、配对或真实芯片。内核仍跑真实的 HCI 命令/事件状态机，
下面挂一个本地虚拟控制器，用来验证协议和驱动分层：

```text
HCI 命令/事件 → virtio-console → QEMU chardev(TCP) → bt_hci_demo.py
```

QEMU 侧：

```bash
python3 ops/scripts/kernel/bt_hci_demo.py --listen 127.0.0.1:5558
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
bash ops/scripts/kernel/demo_bt_wan.sh
```

脚本会构建内核、启动 WAN 服务器和虚拟控制器、跑一个 QEMU guest，并断言
WAN 关节移动、HCI Reset、本地地址和 LE 广播都出现。

连接状态机单独验收：

```bash
python3 ops/scripts/kernel/test_bt_connect.py
```

脚本通过串口输入 `bt connect c8:24:78:9a:c0:27`，断言内核收到
`Connection Complete`，再输入 `bt disconnect`，断言控制器收到
`Disconnect` 并回 `Disconnection Complete`。这里的对端是虚拟控制器；
它能证明 HCI 状态机，不能证明 RF 或真实耳机。真实射频走上节的 USB 路径。

## 边界

- 只有单播 IPv4/UDP，没有分片、ICMP、DNS。
- UDP 不保证顺序和去重；WAN 用 `session + seq` 做最小重放保护，
  没有加密、签名或 HMAC，公网部署前必须补。
- `WAN_TYPE_DISCOVER/ANNOUNCE` 只预留了类型号，局域网发现尚未实现。
- 真实 LAN 需要改静态地址或补 DHCP。
- 旧 goal 和新 intent 目前是两个外部入口；后续应把 5556 适配到 intent
  或直接废弃。
- 蓝牙有真实 USB HCI 和虚拟演示两条传输。真实路径做到 HCI Reset、
  Read BD_ADDR、LE 扫描、经典 ACL 连接、SSP Just Works 认证与加密、
  L2CAP 信令、RFCOMM、HFP SLC 和 A2DP 出声；没有 SDP（服务通道和 PSM
  都写死），也没有 SCO、USB 热插拔或多适配器，virtio-console 仍只适合
  本地演示和 CI。
- HFP 只发带外通知，耳机不会因此出声；要真正响铃得补 SCO 等时音频。
  宿主通知依赖 `virtio-net` 和 `tools/notify_listen.py`，没有网卡时
  `notify` 返回 `no host link`。
- A2DP 目前是「单段音频、固定参数」的源端：SBC 载荷编译期内嵌，只支持
  44.1kHz / Joint Stereo / bitpool 53 这一组配置，播完就停在 STREAM 状态，
  没有 SUSPEND/ABORT、没有音量控制，也不接受耳机侧的 START 请求。
