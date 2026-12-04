#!/usr/bin/env bash
# Local Fortuna demo: WAN intent control plus HCI-over-virtio-console.
#
# Run from WSL:
#   bash ops/scripts/kernel/demo_bt_wan.sh
#
# This is a deterministic host-side acceptance test.  It starts the WAN
# server, the virtual Bluetooth controller, and one QEMU guest, then asserts
# that the guest registered, moved its declared joints, reset the HCI
# controller, and reported LE advertising data.
set -euo pipefail

ROOT=${ROOT:-/mnt/d/Aevum}
BUILD="$ROOT/src/kernel/fortuna/build/rv32"
SERIAL=$(mktemp /tmp/fortuna-demo-serial.XXXXXX)
BT_LOG=$(mktemp /tmp/fortuna-demo-bt.XXXXXX)
WAN_LOG=$(mktemp /tmp/fortuna-demo-wan.XXXXXX)
BT_PID=
WAN_PID=

cleanup() {
    if [ -n "$BT_PID" ]; then kill "$BT_PID" 2>/dev/null || true; fi
    if [ -n "$WAN_PID" ]; then kill "$WAN_PID" 2>/dev/null || true; fi
    wait 2>/dev/null || true
}
trap cleanup EXIT

make -C "$ROOT/src/kernel/fortuna" all >/tmp/fortuna-demo-build.log

python3 "$ROOT/ops/scripts/kernel/bt_hci_demo.py" --listen 127.0.0.1:5558 \
    >"$BT_LOG" 2>&1 &
BT_PID=$!
sleep 0.5

python3 "$ROOT/ops/scripts/kernel/wan_server.py" --listen 0.0.0.0:5557 \
    --demo --timeout 20 >"$WAN_LOG" 2>&1 &
WAN_PID=$!
sleep 0.5

set +e
timeout 25 qemu-system-riscv32 \
    -machine virt -m 128M -bios default \
    -display none -monitor none \
    -kernel "$BUILD/kernel.elf" \
    -serial "file:$SERIAL" \
    -netdev user,id=n0 \
    -device virtio-net-device,netdev=n0 \
    -chardev socket,id=bt,host=127.0.0.1,port=5558 \
    -device virtio-serial-device \
    -device virtconsole,chardev=bt,nr=0 \
    2>/tmp/fortuna-demo-qemu.err
QEMU_RC=$?
set -e
if [ "$QEMU_RC" -ne 0 ] && [ "$QEMU_RC" -ne 124 ]; then
    echo "qemu failed: $QEMU_RC" >&2
    exit 1
fi

wait "$WAN_PID" 2>/dev/null || true
WAN_PID=
wait "$BT_PID" 2>/dev/null || true
BT_PID=

check() {
    local pattern=$1 file=$2 label=$3
    if ! grep -q "$pattern" "$file"; then
        echo "FAIL: $label" >&2
        echo "--- $file ---" >&2
        cat "$file" >&2
        exit 1
    fi
    echo "ok: $label"
}

check 'bt: reset ok' "$SERIAL" 'HCI reset'
check 'bt: local 66:55:44:33:22:11' "$SERIAL" 'HCI local address'
check 'bt: adv .*name=Fortuna-BLE' "$SERIAL" 'LE advertising report'
check 'demo: final q=\[1.000, 0.500\]' "$WAN_LOG" 'WAN joint move'
check 'demo: final q=\[1.000, 0.500\] target=\[1.000, 0.500\]' "$WAN_LOG" \
    'WAN target reached'

echo "PASS: Fortuna WAN + BT local demo"
echo "serial: $SERIAL"
echo "bt log: $BT_LOG"
echo "wan log: $WAN_LOG"
