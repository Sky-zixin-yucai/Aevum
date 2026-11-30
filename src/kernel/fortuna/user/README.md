# user

U-mode shell，当前唯一用户程序：

- 链接在 `0x81000000`，栈在 `0x81001000..0x81002000`。
- `user/shell.c` 是 C 程序，不链接 libc；用 `ecall` 调 syscall。
- 提示符 `fortuna> `，命令：`help/echo/uptime/ps/ls/cat/clear`。
- `SYS_READ` 阻塞等待终端行；`SYS_WRITE` 输出；`SYS_EXIT` 退出。
- 通过 syscall 查询 VFS 节点和调度器槽，不直接读内核结构。

构建时先把 `user/shell.c` 编译成普通对象，再用 `llvm-objcopy` 把
`.text/.rodata` 改名为 `.user.text/.user.rodata`，由内核链接器放到
`0x81000000`。这里没有独立的用户链接器脚本，也没有 ELF 加载器。

还没有 `exec`、第二个用户程序、用户库、文件描述符和信号。
