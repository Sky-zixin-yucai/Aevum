# common/tests

共享层（`src/kernel/common`）的 host 侧单元测试。每个模块一个子目录，文件名就是可执行名。

```
tests/
  control/  test_goal.c  test_intent.c
  geometry/ test_geometry.c
  libc/     test_libc.c
  motion/   test_motion.c
  proc/     test_proc_core.c
  sched/    test_sched_policy.c
```

以前这些文件散在各模块自己的 `tests/host/` 下，于是仓库里出现了 6 个 `tests` 和 6 个 `host` 同名目录，看路径要数三层才知道测的是谁。现在只有一层 `tests`，模块名就是目录名。

规则：

- 只放 host 可编译、可独立运行的测试，`main()` 自己带，能直接被 `cc 测试.c 被测源.c -o` 编出来。
- 需要交叉编译到 rv32 的测试不放这里（那是目标机测试，不是 host 测试）。
- 新增模块时加 `tests/<模块名>/`，不要恢复 `tests/host/` 这一层：`host` 是运行环境，不是被测对象，用目录名复述它只会制造同名目录。

构建入口不变：`src/kernel/fortuna/Makefile` 的 `make test` 会编并跑这里的全部用例，`src/kernel/fortuna-tiny/Makefile` 复用其中的 geometry 和 proc。
