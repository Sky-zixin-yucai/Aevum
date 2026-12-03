# drivers

QEMU `virt` 的 16550 UART、PLIC、virtio-blk 和 virtio-net MMIO。

- UART 基地址 `0x10000000`；`THR=0`、`IER=1`、`LSR=5`、`THRE=0x20`。
- `uart_putc` 轮询发送；`uart_puts` / `uart_put_u32` 供内核输出。
- `uart_handle_irq` 读 RX，交给 `tty_input` 做行编辑。
- PLIC 基地址 `0x0c000000`，S-mode context 1，UART0 IRQ 10。
- `plic_init` 打开 UART 优先级和 enable，`plic_handle` claim/complete。
- `virtio_blk` 扫描 8 个 MMIO 槽（`0x10001000 + i*0x1000`），magic
  `0x74726976`、device id 2；兼容 legacy version 1 和 modern version 2。
- 队列 8 项，4 KiB 对齐；legacy 用 `QueuePFN + GuestPageSize`，modern 用
  desc/avail/used 三个 64 位地址和 `QueueReady`。
- `virtio_blk_read()` / `virtio_blk_write()` 构造 16 字节请求头 + 512 字节数据 +
  1 字节状态；读用 `T_IN`，写用 `T_OUT`，轮询 used ring，超时 2,000,000 个
  `rdtime` 单位；`capacity()` 读配置扇区数。
- 请求完成用 `InterruptACK` 清 `InterruptStatus`，但不等中断。
- `virtio_net` 扫描同一组 MMIO 槽，device id 1；兼容 legacy v1 与 modern v2。
- RX 4 个 2048 字节缓冲，TX 单缓冲；每个缓冲前 10 字节是 `virtio_net_hdr`。
- 读取配置里的 MAC；`virtio_net_recv()` 轮询 used ring，`virtio_net_send()`
  复制一帧后等待发送完成。链路层在 `net/net.c`。

不负责波特率配置、FIFO 和真实板卡探测；行规程在 `tty.c`。
块设备只做单扇区同步读写，没有批量、散列描述符链、DMA 缓存维护和文件系统格式。
FortunaFS 的 superblock/inode/目录解析在 `fortunafs.c`，块缓存在
`block_cache.c`，都不属于驱动。
