# Fortuna 示例

当前最小端到端示例是 P2.2.2 的 U-mode shell、`exec`，以及 P4.2 的
FortunaFS 只读挂载：

```bash
cd src/kernel/fortuna
make
make disk
make run-disk
```

预期输出开头：

```text
Fortuna S-mode boot
virtio-blk: base 0x10008000 v1 sectors 2048
fortunafs: mounted /disk, files 3
shell ready
Fortuna user shell (U-mode)
fortuna>
```

`v1` 是 QEMU 默认 legacy MMIO；`-global virtio-mmio.force-legacy=false`
会打印 `v2`。两种路径都能挂载同一个 FFS1 镜像。

shell 在 `0x81000000` 的 U-mode 运行。它把 `a0..a3` 参数和 `a7` 调用号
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
/exec  71 bytes
/disk/hello.txt  991 bytes
/disk/long.txt  1520 bytes
/disk/README  480 bytes
fortuna> cat /motd
Fortuna RV32
P2.2 read-only ramfs
fortuna> cat /disk/hello.txt
Fortuna persistent hello
This file is read from virtio-blk.
It is not embedded in kernel .rodata.
The filesystem maps it through inode 2.
...
fortuna> ps
ID PRI STATE
0 0 READY
1 7 RUNNING
fortuna> uptime
ticks 250 (2 s)
fortuna> nosuch
sh: nosuch: not found
fortuna> exec /exec
exec: U-mode program from ramfs
```

`cat /disk/hello.txt` 每次都只向 `SYS_VFS_READ` 传 128 字节缓冲，但 shell
用文件 offset 循环，所以 991 B（2 块）能完整输出；`cat /disk/long.txt` 的
1520 B（3 块）同理。`cat /motd` 仍来自 ramfs。

`exec /exec` 先把 `/exec` 的 `FEXE` 正文复制到 `0x81000004`，把代码页从
U|RW 切回 U|RX，执行 `sfence.vma` 和 `fence.i`，然后清零 trap frame 并
`sret` 到第二个程序。成功后 shell 已被替换，第二个程序调用 `SYS_EXIT`，
之后只剩 idle。`exec /nope` 和 `exec /motd` 会返回 -1，shell 打印
`exec: failed: ...`，不会跳到错误地址。

`SYS_READ` 阻塞等待终端行；没有输入时 shell 线程 BLOCKED，idle 运行。
`ps` 显示 idle 和用户 shell；终端支持退格；Ctrl-C 丢弃当前编辑行并回到提示符。

启动路径：OpenSBI → `arch/riscv/start.S` → `main.c` → `vm.c` → `sched.c` →
`trap.S` → `trap.c` / `syscall.c` / `drivers/uart.c` / `drivers/plic.c` /
`drivers/virtio_blk.c` → `tty.c` / `vfs.c` / `ramfs.c` / `fortunafs.c` →
`user/shell.c` →（可选）`user/exec.c`。

F001 的 host 单测仍然保留：

```bash
make test
```

输出：

```text
fortuna process tests: OK
```

`SYS_EXEC` 只支持 `FEXE` 平铺镜像；P4.2 的 FortunaFS 只读，重定向、管道、
作业控制和写回要等后续阶段。
