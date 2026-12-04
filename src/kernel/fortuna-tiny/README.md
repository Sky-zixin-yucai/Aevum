# Fortuna Tiny

Fortuna Tiny is the 100-yuan single-board vehicle profile: ESP32-C3 in M-mode,
direct PWM/GPIO/encoder control, U-mode tasks with PMP isolation, no MMU and no
VFS.  It is not the S-mode Fortuna App in `../fortuna/`.

## Status

This is the first code cut, P0-1 through P0-3:

- C3 M-mode reset path (`arch/rv32m/start.S`)
- RAM-linked linker map for the C3 SRAM windows
- 144-byte trap frame with `mstatus`, and a trap entry that can switch stacks
- cooperative context switch over M-mode `ecall`, per-task stacks, and a
  `task_bootstrap` / `task_return` entry path
- UART0 115200 8N1 console over the on-board USB-UART bridge
- two on-board LEDs (GPIO12/13, active-high), toggled by demo tasks
- C3 SYSTIMER time base at 16 MHz, polled from `arch/rv32m/timebase.c`
- 100 Hz software-tick bookkeeping in `sched_tick()`; the timer interrupt is
  not wired yet
- host-testable static task table, fixed-priority picker, tick sleep/wake,
  and initial trap-frame checks
- shared Q16.16 `LINE`/`ARC` geometry and 100 Hz path executor from
  `../common/geometry`, with a boot smoke test for 0.30 m line and 90° arc
- `make test` host test
- flashable C3 image via `tools/make-image.ps1` (esptool `elf2image`)

Not done yet:

- on-board verification: the image is generated and checksum-valid, but has
  **not** been flashed to the real board yet
- SYSTIMER comparator interrupt and preemptive scheduling; the current switch
  is cooperative (`task_yield()` -> `ecall`)
- U-mode/PMP task isolation
- TB6612, N20 encoder, MPU6050, OLED, ESP-01S drivers
- UART `P` command / `0x05` path-status frame, and geometry-to-motor mapping
- 100 Hz control loop and safety state machine
- black-box log

The board is the LuatOS / AirM2M ESP32-C3 Core Board (21 x 51 mm, 4 MB
flash), USB-UART version.  USB-C is wired to UART0 through the on-board
CH343/CH340-family bridge, so the same cable used for flashing also shows the
console.  The USB-direct version of this board has no bridge and would need an
external USB-TTL adapter for UART0.

## Layout

```
fortuna-tiny/
  include/        shared types, config, error codes
  kernel-core/           scheduler and kernel services (no board registers)
  arch/rv32m/     startup, trap entry, context switch, linker script
  ../common/geometry/  shared Q16.16 LINE/ARC and 100 Hz path executor
  board/c3_luatos_core/  pin map, clock, UART, LEDs, later PWM/ADC/I2C
  drivers/        TB6612, N20 encoder, MPU6050, OLED, ESP-01S
  tasks/          control, telemetry, safety
  tests/     host-side unit tests
  tools/          build/flash/serial helpers
```

`board/` owns SoC pin mux and peripheral registers.  `drivers/` owns external
parts.  `tasks/` must not touch registers directly.

## Build and flash

Current Windows setup uses WSL because the host `clang` is not on PATH:

```powershell
# build ELF + raw objcopy binary + host test
.\tools\build.ps1 all
.\tools\build.ps1 test

# install once, then produce the flashable C3 image
python -m pip install esptool
.\tools\build.ps1 image

# flash the image at 0x0, then open the COM port at 115200 8N1
.\tools\flash.ps1 -Port COMx
```

Expected artifacts:

- `build/fortuna-tiny.elf`
- `build/fortuna-tiny.bin` — raw `objcopy` output, **not** for flashing
- `build/fortuna-tiny-image.bin` — ESP32-C3 image for `esptool`
- `build/fortuna-tiny.map`

The image is 8,608 bytes with two RAM segments, entry `0x40380000`, and a
valid checksum (`0x66`).  It is an application image written at flash offset
`0x0` so the C3 ROM loads it directly; no partition table is used yet.

## Next

1. Flash the image to the real board and confirm UART0 banner, geometry
   LINE/ARC self-test output, task output, and both LED patterns.
2. Replace the polled time base with a SYSTIMER comparator interrupt, then
   drive `sched_tick()` from the trap path for preemptive scheduling.
3. Then TB6612 and the safety stop path.
