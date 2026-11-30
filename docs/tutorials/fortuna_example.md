# Fortuna 示例

当前最小端到端示例是 P2.2.1 的 U-mode shell：

```bash
cd src/kernel/fortuna
make
make run
```

预期输出开头：

```text
Fortuna S-mode boot
shell ready
Fortuna user shell (U-mode)
fortuna>
```

shell 在 `0x81000000` 的 U-mode 运行。它把 `a0/a1/a2` 参数和 `a7` 调用号
放好后执行 `ecall`；`trap_handler()` 识别 `scause=8`，`sepc += 4`，
`syscall_dispatch()` 校验用户指针再分派。

可以试：

```text
fortuna> help
fortuna> echo hi
hi
fortuna> ls
/motd  34 bytes
/README  76 bytes
/hello.txt  17 bytes
fortuna> cat /motd
Fortuna RV32
P3.1 read-only ramfs
fortuna> ps
ID PRI STATE
0 0 READY
1 7 RUNNING
fortuna> uptime
ticks 250 (2 s)
fortuna> nosuch
sh: nosuch: not found
```

`SYS_READ` 阻塞等待终端行；没有输入时 shell 线程 BLOCKED，idle 运行。
`ps` 显示 idle 和用户 shell；`ls/cat` 通过 VFS syscall 读取 `.rodata` 里的
只读 ramfs，不是磁盘。终端支持退格；Ctrl-C 丢弃当前编辑行并回到提示符。

启动路径：OpenSBI → `arch/riscv/start.S` → `main.c` → `vm.c` → `sched.c` →
`trap.S` → `trap.c` / `syscall.c` / `drivers/uart.c` / `drivers/plic.c` →
`tty.c` / `vfs.c` / `ramfs.c` → `user/shell.c`。

F001 的 host 单测仍然保留：

```bash
make test
```

输出：

```text
fortuna process tests: OK
```

`SYS_EXEC`、virtio 持久文件系统、重定向、管道和作业控制要等后续阶段。
