# arch/riscv

RV32 S-mode 启动、trap、Sv32 页表和链接边界。

- `start.S`：`_start`，设置 `sp=stack_top`，清 `__bss_start..__bss_end`，`call main`。
- `trap.S`：保存 `x1..x31 / sepc / sstatus`，交给 `trap_handler()` 调度。
- `linker.ld`：
  - 内核从 `0x80200000` 开始，BSS 末尾 16 KiB 启动栈。
  - `.user` 固定在 `0x81000000`，放 U-mode 代码和只读数据；P4.3 起占两页，
    链接器断言其末尾不超过 `0x81002000`。
  - `.user_stack` 固定在 `0x81002000..0x81003000`。

Sv32 页表由 `vm.c` 建：内核 4 MiB 大页、PLIC `0x0c000000`、UART `0x10000000`、
两页用户代码和用户栈页。没有页错误处理和按进程页表。

U-mode trap 当前仍把帧保存在用户栈上，靠 `sstatus.SUM` 让 S-mode 访问；
后续要换成 `sscratch` 内核 trap 栈。
