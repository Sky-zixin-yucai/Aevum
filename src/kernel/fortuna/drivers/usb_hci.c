#include "usb_hci.h"

#include "uart.h"
#include "xhci.h"

#define USB_BT_VENDOR 0x8087u
#define USB_BT_PRODUCT 0x0026u

#define HCI_COMMAND_PACKET 0x01u
#define HCI_EVENT_PACKET 0x04u

static u8 usb_up;

int usb_hci_init(void)
{
    usb_up = 0;
    if (xhci_init() != 0)
        return -1;
    if (xhci_probe_device(USB_BT_VENDOR, USB_BT_PRODUCT) != 0) {
        uart_puts("usb-hci: Intel Bluetooth not found\n");
        return -1;
    }
    usb_up = 1;
    uart_puts("usb-hci: transport up\n");
    return 0;
}

int usb_hci_ready(void)
{
    return usb_up != 0;
}

int usb_hci_send(const void *packet, u32 length)
{
    const u8 *p = (const u8 *)packet;

    if (!usb_up || p == 0 || length < 1u || length > 256u)
        return -1;
    if (p[0] != HCI_COMMAND_PACKET)
        return -2;

    /*
     * USB HCI 命令包不带 0x01 指示字节；opcode/plen/params 原样交给
     * class request 0x00，bmRequestType=0x20。
     */
    return xhci_control_msg(0x20u, 0x00u, 0x0000u, 0x0000u,
                            (void *)(p + 1u), (u16)(length - 1u));
}

int usb_hci_recv(void *buffer, u32 capacity, u32 *length)
{
    u8 *p = (u8 *)buffer;
    u16 got = 0;

    if (!usb_up || p == 0 || capacity == 0u)
        return -1;
    if (capacity > 259u)
        capacity = 259u;
    if (xhci_interrupt_in(p, (u16)capacity, &got) != 1)
        return 0;
    if (got < 1u)
        return 0;

    /*
     * USB HCI 事件数据不带 0x04 指示字节（直接从 event code 开始），
     * 而 bt.c 的统一接收缓冲以 0x04 开头，这里补回指示字节。
     */
    if (p[0] != HCI_EVENT_PACKET) {
        if ((u32)got + 1u > capacity)
            return 0;
        for (u16 i = got; i > 0u; i--)
            p[i] = p[i - 1u];
        p[0] = HCI_EVENT_PACKET;
        got++;
    }
    if (length != 0)
        *length = got;
    return 1;
}

int usb_hci_send_acl(const void *packet, u32 length)
{
    const u8 *p = (const u8 *)packet;

    if (!usb_up || p == 0 || length < 4u || length > 2048u)
        return -1;
    /*
     * USB 传输的 ACL 包不带 0x02 指示字节；handle/PB/BC、dlen 和
     * L2CAP 负载原样交给 bulk OUT。
     */
    return xhci_bulk_out(p, (u16)length);
}

int usb_hci_recv_acl(void *buffer, u32 capacity, u32 *length)
{
    u8 *p = (u8 *)buffer;
    u16 got = 0;

    if (!usb_up || p == 0 || capacity == 0u)
        return -1;
    if (capacity > 2048u)
        capacity = 2048u;
    if (xhci_bulk_in(p, (u16)capacity, &got) != 1)
        return 0;
    if (length != 0)
        *length = got;
    return got != 0u ? 1 : 0;
}
