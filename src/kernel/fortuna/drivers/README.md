# drivers

QEMU `virt` 的 16550 UART 和 PLIC。

- UART 基地址 `0x10000000`；`THR=0`、`IER=1`、`LSR=5`、`THRE=0x20`。
- `uart_putc` 轮询发送；`uart_puts` / `uart_put_u32` 供内核输出。
- `uart_handle_irq` 读 RX，当前回显 `[字符]`。
- PLIC 基地址 `0x0c000000`，S-mode context 1，UART0 IRQ 10。
- `plic_init` 打开 UART 优先级和 enable，`plic_handle` claim/complete。

不负责波特率配置、FIFO、TTY 线路规程和真实板卡探测。
