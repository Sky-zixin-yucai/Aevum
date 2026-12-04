#include "bt.h"

#include "hfp.h"
#include "a2dp.h"
#include "net.h"
#include "drivers/uart.h"
#include "drivers/usb_hci.h"
#include "drivers/virtio_bt.h"

#define HCI_COMMAND 0x01u
#define HCI_EVENT 0x04u
#define HCI_CMD_COMPLETE 0x0Eu
#define HCI_CMD_STATUS 0x0Fu
#define HCI_CONN_COMPLETE 0x03u
#define HCI_DISCONN_COMPLETE 0x05u
#define HCI_AUTH_COMPLETE 0x06u
#define HCI_ENCRYPT_CHANGE 0x08u
#define HCI_LINK_KEY_REQ 0x17u
#define HCI_LINK_KEY_NOTIFY 0x18u
#define HCI_IO_CAP_REQ 0x31u
#define HCI_IO_CAP_RSP 0x32u
#define HCI_USER_CONFIRM_REQ 0x33u
#define HCI_SSP_COMPLETE 0x36u
#define HCI_LE_META 0x3Eu

#define HCI_OP_CREATE_CONN 0x0405u
#define HCI_OP_DISCONNECT 0x0406u
#define HCI_OP_LINK_KEY_REQ_NEG 0x040Cu
#define HCI_OP_AUTH_REQUESTED 0x0411u
#define HCI_OP_SET_CONN_ENCRYPT 0x0413u
#define HCI_OP_IO_CAP_REPLY 0x042Bu
#define HCI_OP_USER_CONFIRM_REPLY 0x042Cu
#define HCI_OP_RESET 0x0C03u
#define HCI_OP_SET_EVENT_MASK 0x0C01u
#define HCI_OP_WRITE_SSP_MODE 0x0C56u
#define HCI_OP_READ_BD_ADDR 0x1009u
#define HCI_OP_LE_SET_SCAN_PARAMS 0x200Bu
#define HCI_OP_LE_SET_SCAN_ENABLE 0x200Cu

#define BT_RX_MAX 1024u
#define BT_CONN_REASON_REMOTE 0x13u

static u8 rx_buf[BT_RX_MAX];
static u16 rx_len;
static u8 hci_up;
static u8 scan_on;
static u8 bt_usb;
static u8 conn_state;
static u16 conn_handle;
static u8 conn_peer[BT_ADDR_LEN];

static int hci_cmd(u16 opcode, const u8 *params, u8 plen)
{
    u8 frame[4u + 32u];

    if (plen > 32u)
        return -1;
    frame[0] = HCI_COMMAND;
    frame[1] = (u8)(opcode & 0xffu);
    frame[2] = (u8)(opcode >> 8);
    frame[3] = plen;
    for (u8 i = 0; i < plen; i++)
        frame[4u + i] = params[i];
    if (bt_usb)
        return usb_hci_send(frame, 4u + plen);
    return virtio_bt_send(frame, 4u + plen);
}

static void bt_print_addr(const u8 *addr)
{
    for (int i = 5; i >= 0; i--) {
        if (i != 5)
            uart_putc(':');
        if ((addr[i] >> 4) < 10)
            uart_putc((char)('0' + (addr[i] >> 4)));
        else
            uart_putc((char)('a' + (addr[i] >> 4) - 10));
        if ((addr[i] & 0x0fu) < 10)
            uart_putc((char)('0' + (addr[i] & 0x0fu)));
        else
            uart_putc((char)('a' + (addr[i] & 0x0fu) - 10));
    }
}

int bt_connect(const unsigned char addr[BT_ADDR_LEN])
{
    u8 params[13];

    if (!hci_up)
        return -1;
    if (conn_state != BT_STATE_IDLE)
        return -2;
    if (addr == 0)
        return -1;

    for (u8 i = 0; i < BT_ADDR_LEN; i++)
        params[i] = addr[i];
    params[6] = 0x08;  /* DM1 */
    params[7] = 0x00;
    params[8] = 0x02;  /* page scan repetition: repeat R1 */
    params[9] = 0x00;  /* reserved */
    params[10] = 0x00; /* clock offset */
    params[11] = 0x00;
    params[12] = 0x01; /* allow role switch */

    if (hci_cmd(HCI_OP_CREATE_CONN, params, sizeof(params)) != 0)
        return -1;

    for (u8 i = 0; i < BT_ADDR_LEN; i++)
        conn_peer[i] = addr[i];
    conn_handle = 0;
    conn_state = BT_STATE_CONNECTING;
    uart_puts("bt: connecting ");
    bt_print_addr(conn_peer);
    uart_puts("\n");
    return 0;
}

int bt_disconnect(void)
{
    u8 params[3];

    if (!hci_up)
        return -1;
    if (conn_state != BT_STATE_CONNECTED)
        return -2;

    params[0] = (u8)(conn_handle & 0xffu);
    params[1] = (u8)(conn_handle >> 8);
    params[2] = BT_CONN_REASON_REMOTE;
    if (hci_cmd(HCI_OP_DISCONNECT, params, sizeof(params)) != 0)
        return -1;
    conn_state = BT_STATE_DISCONNECTING;
    uart_puts("bt: disconnecting\n");
    return 0;
}

unsigned int bt_state(void)
{
    return conn_state;
}

static void bt_start_scan(void)
{
    static const u8 event_mask[8] = {
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x3f
    };
    static const u8 scan_params[7] = {
        1, 0x10, 0x00, 0x10, 0x00, 0x00, 0x00
    };
    static const u8 scan_enable[2] = { 1, 0 };

    (void)hci_cmd(HCI_OP_SET_EVENT_MASK, event_mask, sizeof(event_mask));
    (void)hci_cmd(HCI_OP_LE_SET_SCAN_PARAMS, scan_params,
                  sizeof(scan_params));
    (void)hci_cmd(HCI_OP_LE_SET_SCAN_ENABLE, scan_enable,
                  sizeof(scan_enable));
}

static void bt_le_report(const u8 *p, u16 len)
{
    u8 reports;
    u16 offset = 2u; /* subevent + num_reports */

    if (len < 3u || p[0] != 0x02u)
        return;
    reports = p[1];

    for (u8 r = 0; r < reports && offset + 10u <= len; r++) {
        const u8 *addr = &p[offset + 2u];
        u8 data_len = p[offset + 8u];
        const u8 *ad;
        u8 name_len = 0;
        const u8 *name = 0;
        int rssi;

        if (offset + 9u + data_len + 1u > len)
            return;
        ad = &p[offset + 9u];
        for (u8 i = 0; i + 1u < data_len;) {
            u8 ad_len = ad[i];

            if (ad_len == 0 || i + 1u + ad_len > data_len)
                break;
            if ((ad[i + 1u] == 0x09u || ad[i + 1u] == 0x08u) &&
                ad_len > 1u) {
                name = &ad[i + 2u];
                name_len = (u8)(ad_len - 1u);
                break;
            }
            i = (u8)(i + 1u + ad_len);
        }
        rssi = (int)(signed char)p[offset + 9u + data_len];

        uart_puts("bt: adv ");
        bt_print_addr(addr);
        if (name != 0) {
            uart_puts(" name=");
            for (u8 i = 0; i < name_len; i++)
                uart_putc((char)name[i]);
        }
        uart_puts(" rssi=");
        if (rssi < 0) {
            uart_putc('-');
            uart_put_u32((u32)(-rssi));
        } else {
            uart_put_u32((u32)rssi);
        }
        uart_puts("\n");

        offset = (u16)(offset + 9u + data_len + 1u);
    }
}

static void bt_handle_event(const u8 *p, u16 len)
{
    u8 event = p[0];

    if (event == HCI_LINK_KEY_REQ && len >= 8u) {
        u8 params[6];

        for (u8 i = 0; i < 6u; i++)
            params[i] = p[2u + i];
        uart_puts("bt: no link key\n");
        (void)hci_cmd(HCI_OP_LINK_KEY_REQ_NEG, params, 6);
        return;
    }

    if (event == HCI_IO_CAP_REQ && len >= 8u) {
        u8 params[9];

        for (u8 i = 0; i < 6u; i++)
            params[i] = p[2u + i];
        params[6] = 0x03; /* NoInputNoOutput */
        params[7] = 0x00; /* no OOB data */
        params[8] = 0x00; /* no bonding, MITM not required */
        uart_puts("bt: io cap\n");
        (void)hci_cmd(HCI_OP_IO_CAP_REPLY, params, 9);
        return;
    }

    if (event == HCI_AUTH_COMPLETE && len >= 5u) {
        u8 params[3];

        uart_puts("bt: auth complete status=");
        uart_put_hex(p[2]);
        uart_puts("\n");
        if (p[2] != 0u)
            return;
        params[0] = p[3];
        params[1] = p[4];
        params[2] = 0x01; /* enable encryption */
        (void)hci_cmd(HCI_OP_SET_CONN_ENCRYPT, params, 3);
        return;
    }

    if (event == HCI_ENCRYPT_CHANGE && len >= 6u) {
        uart_puts("bt: encryption ");
        uart_put_hex(p[5]);
        uart_puts("\n");
        if (p[2] == 0u && p[5] == 0x01u) {
            if (a2dp_enabled())
                a2dp_on_connected(conn_handle);
            else
                hfp_on_connected(conn_handle);
        }
        return;
    }

    if (event == HCI_USER_CONFIRM_REQ && len >= 12u) {
        u8 params[6];

        for (u8 i = 0; i < 6u; i++)
            params[i] = p[2u + i];
        uart_puts("bt: user confirm\n");
        (void)hci_cmd(HCI_OP_USER_CONFIRM_REPLY, params, 6);
        return;
    }

    if (event == HCI_SSP_COMPLETE && len >= 9u) {
        uart_puts("bt: ssp complete status=");
        uart_put_hex(p[2]);
        uart_puts("\n");
        return;
    }

    if (event == HCI_IO_CAP_RSP && len >= 11u) {
        uart_puts("bt: io cap rsp\n");
        return;
    }

    if (event == HCI_LINK_KEY_NOTIFY && len >= 25u) {
        uart_puts("bt: link key stored\n");
        return;
    }

    if (event == HCI_CONN_COMPLETE && len >= 13u) {
        u8 status = p[2];
        u16 handle = (u16)p[3] | ((u16)p[4] << 8);

        if (status != 0) {
            conn_state = BT_STATE_IDLE;
            uart_puts("bt: connect failed status=");
            uart_put_hex(status);
            uart_puts("\n");
            return;
        }
        conn_handle = handle;
        for (u8 i = 0; i < BT_ADDR_LEN; i++)
            conn_peer[i] = p[5u + i];
        conn_state = BT_STATE_CONNECTED;
        /* 经典链路建起来就别再扫 LE 了：广播报告会把串口刷爆，拖慢音频发送 */
        {
            static const u8 scan_off[2] = { 0, 0 };

            (void)hci_cmd(HCI_OP_LE_SET_SCAN_ENABLE, scan_off,
                          sizeof(scan_off));
            scan_on = 0;
        }
        uart_puts("bt: connected ");
        bt_print_addr(conn_peer);
        uart_puts(" handle=");
        uart_put_hex(conn_handle);
        uart_puts("\n");
        (void)net_notify("bt connected", 12);
        {
            u8 auth[2];
            auth[0] = (u8)(conn_handle & 0xffu);
            auth[1] = (u8)(conn_handle >> 8);
            uart_puts("bt: authenticating\n");
            (void)hci_cmd(HCI_OP_AUTH_REQUESTED, auth, 2);
        }
        return;
    }

    if (event == HCI_DISCONN_COMPLETE && len >= 6u) {
        u8 status = p[2];
        u16 handle = (u16)p[3] | ((u16)p[4] << 8);

        if (status == 0 && handle == conn_handle)
            conn_state = BT_STATE_IDLE;
        hfp_on_disconnected();
        a2dp_on_disconnected();
        (void)net_notify("bt disconnected", 15);
        uart_puts("bt: disconnected reason=");
        uart_put_hex(p[5]);
        uart_puts("\n");
        return;
    }

    if (event == HCI_CMD_COMPLETE && len >= 6u) {
        u16 opcode = (u16)p[3] | ((u16)p[4] << 8);
        u8 status = p[5];

        if (status != 0) {
            uart_puts("bt: command failed ");
            uart_put_hex(opcode);
            uart_puts("\n");
            return;
        }
        if (opcode == HCI_OP_RESET) {
            u8 ssp = 1;

            uart_puts("bt: reset ok\n");
            (void)hci_cmd(HCI_OP_WRITE_SSP_MODE, &ssp, 1);
            (void)hci_cmd(HCI_OP_READ_BD_ADDR, 0, 0);
            bt_start_scan();
        } else if (opcode == HCI_OP_READ_BD_ADDR && len >= 12u) {
            uart_puts("bt: local ");
            bt_print_addr(&p[6]);
            uart_puts("\n");
        } else if (opcode == HCI_OP_LE_SET_SCAN_ENABLE) {
            scan_on = 1;
            uart_puts("bt: scanning\n");
        }
        return;
    }

    if (event == HCI_CMD_STATUS && len >= 5u) {
        u16 opcode = (u16)p[3] | ((u16)p[4] << 8);
        u8 status = p[2];

        if (opcode == HCI_OP_CREATE_CONN && status != 0) {
            conn_state = BT_STATE_IDLE;
            uart_puts("bt: connect rejected status=");
            uart_put_hex(status);
            uart_puts("\n");
        }
        if (opcode == HCI_OP_LE_SET_SCAN_ENABLE && status == 0 && !scan_on) {
            scan_on = 1;
            uart_puts("bt: scanning\n");
        }
        return;
    }

    if (event == HCI_LE_META && len >= 3u)
        bt_le_report(&p[2], (u16)(len - 2u));
    /* 别的厂商/完成事件在放音时会一秒钟来几十个，别刷屏 */
}

void bt_init(void)
{
    u8 reset = 0;

    rx_len = 0;
    hci_up = 0;
    scan_on = 0;
    bt_usb = 0;
    conn_state = BT_STATE_IDLE;
    conn_handle = 0;
    hfp_reset();

    /*
     * 真机路径优先：QEMU 带 xHCI + usb-host 时，HCI 由内核的 xHCI
     * 驱动直接收发。没有 USB 控制器时退回原来的 virtio-console
     * 虚拟控制器，保证旧 demo 仍能跑。
     */
    if (usb_hci_init() == 0) {
        bt_usb = 1;
        uart_puts("bt: usb transport\n");
    } else if (virtio_bt_init() == 0) {
        uart_puts("bt: virtio transport\n");
    } else {
        uart_puts("bt: no HCI transport\n");
        return;
    }

    hci_up = 1;
    uart_puts("bt: hci transport up\n");
    (void)hci_cmd(HCI_OP_RESET, &reset, 0);
}

int bt_ready(void)
{
    return hci_up;
}

void bt_poll(void)
{
    u8 chunk[260];
    u32 got;

    if (!hci_up)
        return;

    while (bt_usb ? (usb_hci_recv(chunk, sizeof(chunk), &got) == 1)
                  : virtio_bt_recv(chunk, sizeof(chunk), &got)) {
        if (got == 0)
            continue;
        if ((u32)rx_len + got > BT_RX_MAX) {
            rx_len = 0;
            continue;
        }
        for (u32 i = 0; i < got; i++)
            rx_buf[rx_len++] = chunk[i];
    }

    while (rx_len >= 3u) {
        u16 packet_len;
        u16 total;

        if (rx_buf[0] != HCI_EVENT) {
            /* The demo transport should only carry events; resync cleanly. */
            rx_len = 0;
            return;
        }
        packet_len = rx_buf[2];
        total = (u16)(3u + packet_len);
        if (rx_len < total)
            return;

        bt_handle_event(&rx_buf[1], (u16)(total - 1u));
        for (u16 i = total; i < rx_len; i++)
            rx_buf[i - total] = rx_buf[i];
        rx_len = (u16)(rx_len - total);
    }

    if (a2dp_enabled())
        a2dp_poll();
    else
        hfp_poll();
}

int bt_audio_mode(int on)
{
    a2dp_enable(on);
    return 0;
}

int bt_audio_state(void)
{
    return a2dp_state();
}

int bt_hfp_ready(void)
{
    return hfp_ready();
}

int bt_notify(const char *text)
{
    return hfp_notify(text);
}
