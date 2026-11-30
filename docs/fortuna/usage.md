# Fortuna 使用

目前没有可启动的 Fortuna 内核镜像。F001 是架构无关的进程层，只提供 host 单测。

## 跑 F001 单测

```bash
cd src/kernel/fortuna
make test
```

预期输出：

```text
fortuna process tests: OK
```

Windows 下用 WSL：

```powershell
wsl -d kali-linux -- bash -lc 'cd /mnt/d/Aevum/src/kernel/fortuna && make test'
```

测试产生的 `build/` 是本地产物，已由 `.gitignore` 挡掉。验证后可以 `make clean` 删除。

## 边界

- 不要把它当 RISC-V 可运行内核；启动、trap、UART、链接脚本都还没有。
- 旧 x86 内核在 `src/kernel/host/console/robot/`，和 Fortuna 是两条线。
