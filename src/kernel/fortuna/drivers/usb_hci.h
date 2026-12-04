#ifndef FORTUNA_USB_HCI_H
#define FORTUNA_USB_HCI_H

#include "types.h"

/*
 * USB 蓝牙 HCI 传输。命令走 EP0 class request，事件走中断 IN；
 * 不跑 ACK/ACL，先把 HCI Reset 和 Create Connection 跑通。
 */
int usb_hci_init(void);
int usb_hci_ready(void);
int usb_hci_send(const void *packet, u32 length);
int usb_hci_recv(void *buffer, u32 capacity, u32 *length);
int usb_hci_send_acl(const void *packet, u32 length);
int usb_hci_recv_acl(void *buffer, u32 capacity, u32 *length);

#endif
