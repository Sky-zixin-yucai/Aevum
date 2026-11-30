# arch/riscv

RV32 S-mode 启动、trap 与链接边界。

- `start.S`：`_start`，设置 `sp=stack_top`，清 `__bss_start..__bss_end`，`call main`。
- `trap.S`：S-mode trap entry，栈上保存完整 trap frame，交给 `trap_handler()` 调度。
- `linker.ld`：内核 RAM 从 `0x80200000` 开始；`.bss` 末尾留 16 KiB 启动栈。

启动方式由 OpenSBI 从 M-mode 切到 S-mode；当前还没有 Sv32、U-mode 和页表。
