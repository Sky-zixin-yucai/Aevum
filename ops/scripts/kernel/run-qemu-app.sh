#!/usr/bin/env bash
# 启动 Fortuna App（RV32 S-mode / QEMU virt），串口走 TCP 供 serial_bridge 接入。
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
kernel="$root/src/kernel/fortuna/build/rv32/kernel.elf"
qemu="${AEVUM_QEMU_RISCV32:-qemu-system-riscv32}"
port="${AEVUM_SERIAL_PORT:-5555}"
udp_port="${AEVUM_UDP_PORT:-5556}"

if [[ ! -f "$kernel" ]]; then
  echo "kernel.elf not found: $kernel" >&2
  echo "Build first: cd src/kernel/fortuna && make all" >&2
  exit 1
fi
if ! command -v "$qemu" >/dev/null 2>&1; then
  echo "$qemu not found. Put it on PATH or set AEVUM_QEMU_RISCV32." >&2
  exit 1
fi

exec "$qemu" \
  -machine virt \
  -m 128M \
  -bios default \
  -display none \
  -monitor none \
  -kernel "$kernel" \
  -serial "tcp:127.0.0.1:$port,server,nowait" \
  -netdev "user,id=n0,hostfwd=udp:127.0.0.1:$udp_port-:5556" \
  -device virtio-net-device,netdev=n0
