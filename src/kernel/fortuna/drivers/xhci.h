#ifndef FORTUNA_XHCI_H
#define FORTUNA_XHCI_H

#include "types.h"

/*
 * 最小 xHCI 主机：同步控制传输、中断 IN 和蓝牙 ACL 用的 bulk IN/OUT，
 * 不接 MSI/INTx，事件环轮询。足够给 USB 蓝牙 HCI 用，不是通用 USB 核心。
 */
int xhci_init(void);
int xhci_ready(void);
int xhci_probe_device(u16 vendor, u16 product);
int xhci_control_msg(u8 request_type, u8 request, u16 value, u16 index,
                     void *data, u16 length);
int xhci_interrupt_in(void *data, u16 length, u16 *actual);
int xhci_bulk_out(const void *data, u16 length);
int xhci_bulk_in(void *data, u16 length, u16 *actual);
int xhci_bulk_ready(void);
u8 xhci_interrupt_endpoint(void);
u8 xhci_port_speed(void);

#endif
