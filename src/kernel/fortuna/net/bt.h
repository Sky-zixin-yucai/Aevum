#ifndef FORTUNA_BT_H
#define FORTUNA_BT_H

/*
 * Tiny HCI host.  The transport is virtio-console; a host-side controller
 * emulator answers Reset, Read BD_ADDR and LE scan commands.  This is the
 * kernel-side Bluetooth stack, not a radio driver.
 */
void bt_init(void);
void bt_poll(void);
int bt_ready(void);

#endif
