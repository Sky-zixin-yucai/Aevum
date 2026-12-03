# Renode RV32 启动

Renode 的 `CPU.RiscV32` 不实现 `mstatush`，也没有可用的 S-mode timer 中断，因此这里不用 OpenSBI：

- `fortuna-mmode.S` 作为 344 字节左右的 M-mode 垫片加载到 `0x80000000`
- 垫片设置 `medeleg / mideleg / PMP / mcounteren`，然后 `mret` 到 `0x80200000`
- 接管 S-mode 的 SBI timer ecall，并把 M-mode timer 转成 S-mode 的 SSIP 节拍
- `fortuna-riscv_virt.repl` 是 Renode 平台：UART IRQ 10，PLIC 两个 context

## 构建

```bash
wsl -e bash -lc "make -C /mnt/d/Aevum/src/kernel/fortuna renode"
```

会生成：

- `src/kernel/fortuna/build/rv32-renode/kernel.elf`
- `src/kernel/fortuna/build/rv32-renode/fortuna-mmode.bin`

## 运行

双击 `run-renode.bat`，或在 PowerShell 中：

```powershell
.\arch\riscv\renode\run-renode.ps1
```

脚本会切到仓库根目录，再加载 `fortuna-renode.resc`。看到 `fortuna>` 后点一下终端区域即可输入。

## 注意

- Renode 构建使用 `-DFORTUNA_RENODE`，只影响 Renode 路径；QEMU 的 `make all` 仍走原来的 S-mode timer 和 `rt_control`。
- Renode 路径暂时跳过 `rt_control` 线程，避免它和 shell 抢调度；sleep 在无 timer 时直接返回，由 shell 轮询推进。
- `fortuna-renode.resc` 启动后会向 UART 注入一个换行，把 shell 从启动路径推进到 `read`。
