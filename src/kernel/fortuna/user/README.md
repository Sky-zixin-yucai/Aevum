# user

当前有两个 U-mode 程序和一个 header-only 用户库：

- `lib.h`：`syscall3/syscall4`、`user_write/user_puts/user_read/user_exit/user_exec/
  user_vfs_write/user_block_stat`，不链接 libc。
- `shell.c`：交互 shell，链接 `0x81000000`，代码两页，栈
  `0x81002000..0x81002fff`。
- `exec.c`：第二个程序，链接 `0x81000004`，由 `SYS_EXEC` 从 ramfs 装入。

`shell.c` 提示符 `fortuna> `，命令：
`help/echo/uptime/ps/ls/cat/write/cache/exec/clear`。
`SYS_READ` 阻塞等待终端行；`SYS_WRITE` 输出；`SYS_EXIT` 退出。
`write` 用 `SYS_VFS_WRITE` 覆盖已有磁盘文件，`cache` 用 `SYS_BLOCK_STAT`
读块缓存计数；两者都通过 syscall 查询，不直接读内核结构。

构建时 `shell.c` 先编译成普通对象，再用 `llvm-objcopy` 把 `.text/.rodata`
改名为 `.user.text/.user.rodata`，由内核链接器放到 `0x81000000`。
`exec.c` 用 `user.ld` 单独链接到 `0x81000004`，转成二进制后加 4 字节
`FEXE` 头，用 `xxd -i` 嵌进内核 `.rodata`，注册为 `/exec`。

`SYS_EXEC` 成功后 shell 已被替换；`exec.c` 打印一行后调用 `SYS_EXIT`，
没有 shell 重启。还没有 ELF、argv/envp、`fork`、文件描述符和信号。
