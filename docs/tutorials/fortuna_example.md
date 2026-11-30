# Fortuna 示例

当前最小端到端示例是 P3.1 的串口 shell + 只读 ramfs：

```bash
cd src/kernel/fortuna
make
make run
```

预期输出开头：

```text
Fortuna S-mode boot
shell ready
user hello
Fortuna shell
fortuna>
```

启动时先跑 `0x81000000` 的 U-mode 程序：它把字符串地址和长度放进 `a0/a1`、
调用号 `1` 放进 `a7`，执行 `ecall`；`trap_handler()` 识别 `scause=8`，
`sepc += 4`，`syscall_dispatch()` 校验用户指针后用 UART 输出 `user hello`。
随后 `SYS_EXIT=2` 把用户线程置 ZOMBIE。

shell 线程拿到 CPU 后打印提示符。可以试：

```text
fortuna> help
fortuna> echo hi there
hi there
fortuna> ps
ID PRI STATE
0 0 READY
1 4 RUNNING
2 7 ZOMBIE
fortuna> uptime
ticks 207 (2 s)
fortuna> ls
/motd  34 bytes
/README  76 bytes
/hello.txt  17 bytes
fortuna> cat /motd
Fortuna RV32
P3.1 read-only ramfs
fortuna> nosuch
sh: nosuch: not found
```

`ls` 和 `cat` 读的是内核 `.rodata` 里的只读 ramfs，不是磁盘。
`ps` 里 0 是 idle，1 是 shell，2 是已退出的 U-mode 测试线程。终端支持退格；
Ctrl-C 丢弃当前编辑行并回到提示符，例如输入 `echo xx` 后按 Ctrl-C。

启动路径：OpenSBI → `arch/riscv/start.S` → `main.c` → `vm.c` → `sched.c` →
`trap.S` → `trap.c` / `syscall.c` / `drivers/uart.c` / `drivers/plic.c` →
`tty.c` / `shell.c`。

F001 的 host 单测仍然保留：

```bash
make test
```

输出：

```text
fortuna process tests: OK
```

U-mode shell、virtio 持久文件系统、重定向、管道和作业控制要等后续阶段。
