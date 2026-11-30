# user

第一个 U-mode 程序。只验证 Sv32 映射和 `ecall`：

- 入口 `user_entry` 链接在 `0x81000000`。
- 用户栈在 `0x81001000..0x81002000`。
- 先 `SYS_WRITE` 打印 `user hello`，再 `SYS_EXIT`。
- 不放 C 库、文件系统和 shell；后续再扩。

汇编仍用 GNU as / clang 的 `.S`。
