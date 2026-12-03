# libc

App 和 Tiny 共用的 freestanding C 库子集。不是完整 ISO C 库，只覆盖内核里会重复写的那部分。

## 范围

- `mem*`：`memcpy`、`memmove`、`memset`、`memcmp`、`memchr`
- `str*`：`strlen`、`strcmp`、`strncmp`、`strcpy`、`strncpy`、`strcat`、`strncat`、`strcoll`、`strxfrm`、`strchr`、`strrchr`、`strcspn`、`strpbrk`、`strspn`、`strstr`、`strtok`、`strerror`
- 数字：`strtol`、`strtoul`、`atoi`、`abs`、`labs`
- `errno`：`EDOM/EILSEQ/ERANGE/EINVAL/ENOMEM/EAGAIN/ETIMEDOUT/ECONNREFUSED/ENOTCONN/EIO`
- 格式化：`snprintf`、`vsnprintf`，支持 `%d/%u/%x/%X/%c/%s/%p/%%`、宽度、左对齐、零填充
- `ctype`：`isspace`、`isdigit`、`isalpha`、`isalnum`、`tolower`、`toupper`

## 不包含

`stdio` 文件、`malloc/free`、`locale`、宽字符、线程、浮点格式化、完整 `math`。

## 约束

- 统一用 `unsigned long` 做格式化，不引入 64 位除法，避免 RV32 软除依赖。
- `snprintf` 始终写 `\0`（`cap > 0`），返回值是“原本要写多少字节”。
- 只实现内核用得到的语义，不追求 glibc 的边界行为。

## 测试

```bash
cd src/kernel/fortuna
make build/host/test_libc && ./build/host/test_libc
```
