# Fortuna Tiny

Fortuna Tiny is the 100-yuan single-board vehicle profile: ESP32-C3 in M-mode,
direct PWM/GPIO/encoder control, U-mode tasks with PMP isolation, no MMU and no
VFS.  It is not the S-mode Fortuna App in `../fortuna/`.

## Status

This is the first code cut, P0-1 only:

- C3 M-mode reset path (`arch/rv32m/start.S`)
- RAM-linked linker map for the C3 SRAM windows
- minimal trap entry and exception print
- UART0 115200 8N1 console on the SuperMini header
- host-testable static task table and fixed-priority picker
- `make test` host test

Not done yet:

- ESP image header / flash layout; the current ELF is RAM-linked and is **not**
  directly flashable with `esptool`
- timer tick and context switch
- U-mode/PMP task isolation
- TB6612, N20 encoder, MPU6050, OLED, ESP-01S drivers
- 100 Hz control loop and safety state machine
- black-box log

The USB-C port on the SuperMini is the C3 native USB (GPIO18/19).  UART0 is on
the header (GPIO21 TX / GPIO20 RX), so a USB-TTL adapter is needed for this
console until the USB Serial/JTAG console driver lands.

## Layout

```
fortuna-tiny/
  include/        shared types, config, error codes
  core/           scheduler and kernel services (no board registers)
  arch/rv32m/     startup, trap entry, linker script
  board/c3_supermini/  pin map, clock, UART, later PWM/ADC/I2C
  drivers/        TB6612, N20 encoder, MPU6050, OLED, ESP-01S
  tasks/          control, telemetry, safety
  tests/host/     host-side unit tests
  tools/          build/flash/serial helpers
```

`board/` owns SoC pin mux and peripheral registers.  `drivers/` owns external
parts.  `tasks/` must not touch registers directly.

## Build

Current Windows setup uses WSL because the host `clang` is not on PATH:

```powershell
wsl -e bash -lc 'cd /mnt/d/Aevum/src/kernel/fortuna-tiny && make'
wsl -e bash -lc 'cd /mnt/d/Aevum/src/kernel/fortuna-tiny && make test'
```

Expected artifacts:

- `build/fortuna-tiny.elf`
- `build/fortuna-tiny.bin`
- `build/fortuna-tiny.map`

## Next

1. Add a flashable C3 image header and boot chain, or use a debugger-loaded
   RAM image for the first hardware bring-up.
2. Add SYSTIMER tick at 100 Hz and a real context switch.
3. Then TB6612 and the safety stop path.
