#ifndef FORTUNA_BT_H
#define FORTUNA_BT_H

/*
 * Tiny HCI host.  The transport is virtio-console; a host-side controller
 * emulator answers Reset, Read BD_ADDR, LE scan and ACL link commands.  This
 * is the kernel-side Bluetooth stack, not a radio driver.
 *
 * Addresses are in HCI wire order (least significant octet first), the same
 * order used by hci_cmd().
 */
#define BT_ADDR_LEN 6u

#define BT_STATE_IDLE 0u
#define BT_STATE_CONNECTING 1u
#define BT_STATE_CONNECTED 2u
#define BT_STATE_DISCONNECTING 3u

void bt_init(void);
void bt_poll(void);
int bt_ready(void);

/* 0 = command accepted, -1 = not ready, -2 = busy/invalid state. */
int bt_connect(const unsigned char addr[BT_ADDR_LEN]);
int bt_disconnect(void);
unsigned int bt_state(void);

#endif
