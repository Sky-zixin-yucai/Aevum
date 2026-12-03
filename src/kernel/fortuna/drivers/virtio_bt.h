#ifndef FORTUNA_VIRTIO_BT_H
#define FORTUNA_VIRTIO_BT_H

#include "types.h"

/*
 * Minimal virtio-console transport for HCI.
 *
 * QEMU's riscv virt machine has one 8250 UART, which the shell owns.  A
 * virtio-console gives the kernel a second byte stream without touching the
 * console.  Port 0 is enough: HCI is a byte stream, not a port-multiplexed
 * protocol.
 */
int virtio_bt_init(void);
int virtio_bt_ready(void);
int virtio_bt_send(const void *data, u32 len);
int virtio_bt_recv(void *data, u32 cap, u32 *out_len);

#endif
