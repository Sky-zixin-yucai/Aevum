# arch/riscv

RV32 S-mode 启动、trap、Sv32 页表和链接边界。

- `start.S`：`_start`，设置 `sp=stack_top`，清 `__bss_start..__bss_end`，`call main`。
- `trap.S`：U-mode 陷入先保存 `x1..x31 / sepc / sstatus`，再用 `sscratch`
  换到每线程内核栈；`pad[1]` 必须等于该线程内核栈顶，返回前原样写回
  `sscratch`。不要在 `pad[1]` 上加 16 B 的 stash，否则每次 U-mode trap 都会
  把内核栈顶向上漂 16 B，最终踩坏相邻全局变量。
- `linker.ld`：
  - 内核从 `0x80200000` 开始，BSS 末尾 16 KiB 启动栈。
  - `.user` 固定在 `0x81000000`，放 U-mode 代码和只读数据；F003.26 起占五页，
    链接器断言其末尾不超过 `0x81005000`。
  - `.user_guard` 固定在 `0x81005000..0x81006000`，只占虚拟地址，不映射物理页。
  - `.user_stack` 固定在 `0x81006000..0x81007000`。

Sv32 页表由 `vm.c` 建：内核 4 MiB 大页、PLIC `0x0c000000`、UART `0x10000000`、
五页用户代码和用户栈页；代码和栈之间的 guard 页保持无效。16 个进程槽各有
独立根表、二级表和页帧；U-mode 页错误投递 SIGSEGV，S-mode 页错误 panic。

U-mode trap 使用每线程 4 KiB 内核栈：U-mode 陷入经 `sscratch` 换栈，S-mode
嵌套陷入保持当前 sp；trap frame 不再放在用户栈上。
