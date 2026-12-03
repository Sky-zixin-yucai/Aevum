# libc

App 和 Tiny 共用的 freestanding C11 基础库。它不是 hosted glibc，目标是让内核和裸机代码不再重复写字符串、整数、格式化、分配和排序。

## 已提供的头文件

`assert.h`、`ctype.h`、`errno.h`、`inttypes.h`、`iso646.h`、`limits.h`、`locale.h`、`stdalign.h`、`stdbool.h`、`stddef.h`、`stdint.h`、`stdio.h`、`stdlib.h`、`stdnoreturn.h`、`string.h`。

`stdarg.h` 由编译器提供。

## 已实现的功能

- 内存：`memcpy`、`memmove`、`memset`、`memcmp`、`memchr`
- 字符串：`strlen`、`strcmp`、`strncmp`、`strcpy`、`strncpy`、`strcat`、`strncat`、`strcoll`、`strxfrm`、`strchr`、`strrchr`、`strcspn`、`strpbrk`、`strspn`、`strstr`、`strtok`、`strerror`
- 字符分类：`isspace`、`isblank`、`iscntrl`、`isdigit`、`isgraph`、`islower`、`isprint`、`ispunct`、`isupper`、`isxdigit`、`isalpha`、`isalnum`、`tolower`、`toupper`
- 整数转换：`strtol`、`strtoul`、`strtoll`、`strtoull`、`atoi`、`atol`、`atoll`、`abs`、`labs`、`llabs`
- 分配：`malloc`、`calloc`、`realloc`、`aligned_alloc`、`free`
- 排序/查找：`qsort`、`bsearch`
- 随机/除法：`rand`、`srand`、`div`、`ldiv`、`lldiv`
- 进程退出入口：`atexit`、`exit`、`_Exit`、`abort`
- 格式化输出：`printf`、`vprintf`、`sprintf`、`vsprintf`、`snprintf`、`vsnprintf`、`putchar`、`puts`
- 格式化输入：`sscanf`、`vsscanf`
- 多字节：`mblen`、`mbtowc`、`wctomb`、`mbstowcs`、`wcstombs`（C locale，单字节）
- locale：`setlocale`、`localeconv`（只支持 `C` / `POSIX`）
- `inttypes`：`imaxabs`、`imaxdiv`、`strtoimax`、`strtoumax`

## 格式化输出支持

`%d %i %o %u %x %X %c %s %p %n %%`，支持：

- 标志 `- + 空格 # 0`
- 十进制宽度和 `*` 宽度
- 精度和 `.*` 精度
- 长度 `hh h l ll j z t L`
- 64 位整数不生成 `__udivdi3` / `__divdi3`

浮点格式 `%f/%e/%g/%a` 不做：`rv32imac` 没有 F/D 扩展，链接里也没有 compiler-rt 软浮点。遇到浮点格式时 `snprintf` 返回 `-1`，不会伪造输出。

## 内存分配

- 128 KiB 静态 arena，放在 `.bss`。
- 32/64 位兼容的块头，16 字节对齐。
- first-fit、块拆分、物理相邻块合并。
- `malloc(0)` 返回可释放的唯一指针；`aligned_alloc` 的 alignment 必须是 2 的幂。
- 分配器不是线程安全的；当前内核是单线程 RT 环，够用。

## 输出钩子

`printf` / `putchar` / `puts` 走弱符号 `libc_console_write(text, len)`。Fortuna 的 `drivers/uart.c` 提供强符号，直接写 UART0；host 单测保留弱符号空实现。

## 不包含

- `FILE`、`fopen/fread/fwrite`、目录和路径操作。这些要有文件系统后端，不能在通用 libc 层伪造。
- 浮点运算和浮点格式化。
- 宽字符流、`wchar.h`、`wprintf`。
- 线程、`threads.h`、TLS 版 `errno`。
- `setjmp`、`signal`、`math`、`time` 的 hosted 实现。

## 约束

- `errno` 是单线程全局变量。
- `strerror` 覆盖 C 标准错误和内核常用 POSIX 错误，不是完整平台错误表。
- `snprintf` 始终写 `\0`（`cap > 0`），返回值是“原本要写多少字节”。
- 整数格式化宽度上限 1024，防止异常格式串把控制台拖死。

## 测试

```bash
cd src/kernel/fortuna
make build/host/test_libc && ./build/host/test_libc
make test && make all
```

host 测试覆盖：字符串、字符分类、32/64 位转换、越界 `errno`、分配/重分配/对齐分配、`qsort` 随机数组、`bsearch`、`div/lldiv`、格式化标志/精度/长度、`sscanf`、多字节转换、locale。
