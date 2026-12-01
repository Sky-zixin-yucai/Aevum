# kernel：内核核心

```text
src/kernel/
├─ fortuna/       # Fortuna App：RV32IMAC、S-mode、Sv32、VFS；QEMU virt
├─ fortuna-tiny/  # Fortuna Tiny：ESP32-C3、M-mode、静态任务、直驱外设
└─ host/          # 旧 x86 内核、串口桥、宿主适配
```

`fortuna` 是 S-mode 应用内核，先在 QEMU 维护；`fortuna-tiny` 是 100 元级
单车方案，编译参数和启动链与 App 不同，独立成树。Tiny 的 `board/` 只碰
SoC 引脚和寄存器，`drivers/` 管 TB6612/N20/MPU6050/OLED/ESP-01S，`tasks/`
不直接碰寄存器。旧 `host/console/robot` 原位保留，只作为行为和测试对照，
不再扩展功能。`host/bridge` 继续作为宿主侧串口桥。
