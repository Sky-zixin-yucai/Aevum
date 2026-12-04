#ifndef FORTUNA_BT_H
#define FORTUNA_BT_H

/*
 * Tiny HCI host.  It prefers the real USB transport exposed by
 * drivers/usb_hci.c and falls back to the virtio-console demo controller.
 * This is the controller-side Bluetooth host stack, not a full radio stack:
 * there is no pairing, encryption, SCO, L2CAP, SDP or audio profile.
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

/* Hands-Free 通知：已连上耳机且 HFP SLC 完成后返回 0。 */
int bt_hfp_ready(void);
int bt_notify(const char *text);

/*
 * A2DP 媒体模式：打开后重连耳机走 A2DP 而不是 HFP，
 * bt_audio_state() 返回 0=放音中 1=协商中 2=没流 -1=未启用。
 */
int bt_audio_mode(int on);
int bt_audio_state(void);

#endif
