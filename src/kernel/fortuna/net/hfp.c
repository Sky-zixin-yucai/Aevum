#include "hfp.h"
#include "net.h"

#include "../drivers/usb_hci.h"
#include "../drivers/uart.h"

/*
 * HFP AG over the real USB HCI transport.
 *
 * Layers:
 *   HCI ACL (handle + flags, dlen)
 *   L2CAP (length + CID); the RFCOMM PSM is 0x0003.
 *   RFCOMM (address/control/length/FCS); DLCI 0 is the multiplexer,
 *   DLCI 6 is server channel 3 (the headset's HFP channel).
 *   HFP SLC: answer the HF's AT commands, then use RING/+CLIP.
 *
 * The RFCOMM server channel is fixed to 3, discovered from the headset's
 * SDP record (Handsfree 0x111e).  A later SDP client can replace it.
 */

#define HFP_RFCOMM_CHANNEL 3u
#define HFP_DLCI (HFP_RFCOMM_CHANNEL << 1)

#define L2CAP_CID_SIGNAL 0x0001u
#define L2CAP_CID_RFCOMM 0x0040u
#define L2CAP_PSM_RFCOMM 0x0003u

#define L2CAP_CONN_REQ 0x02u
#define L2CAP_CONN_RSP 0x03u
#define L2CAP_CFG_REQ 0x04u
#define L2CAP_CFG_RSP 0x05u
#define L2CAP_DISCONN_REQ 0x06u
#define L2CAP_DISCONN_RSP 0x07u
#define L2CAP_ECHO_REQ 0x08u
#define L2CAP_ECHO_RSP 0x09u
#define L2CAP_INFO_REQ 0x0au
#define L2CAP_INFO_RSP 0x0bu

#define RF_SABM 0x2fu
#define RF_UA 0x63u
#define RF_DM 0x0fu
#define RF_DISC 0x43u
#define RF_UIH 0xefu

#define RF_MCC_PN 0x20u
#define RF_MCC_MSC 0x38u

enum {
    HFP_IDLE = 0,
    HFP_L2CAP_CONN,
    HFP_L2CAP_CFG,
    HFP_RF_SABM0,
    HFP_RF_PN,
    HFP_RF_SABM_DLCI,
    HFP_RF_MSC,
    HFP_SLC,
    HFP_READY
};

static u16 conn_handle;
static u8 active;
static u8 state;
static u8 signal_id;

static u16 l2_remote_cid;
static u8 l2_cfg_local;
static u8 l2_cfg_remote;

static u8 rf_cr;
static u8 pn_retry;
static u8 msc_pending;
static u8 msc_delay;
static u8 msc_val[2];
static u8 rf_line[96];
static u8 rf_line_len;

static u16 get_le16(const u8 *p)
{
    return (u16)p[0] | ((u16)p[1] << 8);
}

static void put_le16(u8 *p, u16 v)
{
    p[0] = (u8)v;
    p[1] = (u8)(v >> 8);
}

/* ------------------------------------------------------------------ */
/* HCI ACL                                                             */
/* ------------------------------------------------------------------ */

static int acl_send(u16 cid, const u8 *payload, u16 len)
{
    static u8 pkt[1024];
    u16 total = (u16)(len + 4u);

    if (!active || len > 1000u)
        return -1;
    put_le16(&pkt[0], conn_handle); /* PB=00 first flushable */
    put_le16(&pkt[2], total);
    put_le16(&pkt[4], len);
    put_le16(&pkt[6], cid);
    for (u16 i = 0; i < len; i++)
        pkt[8u + i] = payload[i];
    return usb_hci_send_acl(pkt, (u32)(8u + len));
}

/* ------------------------------------------------------------------ */
/* L2CAP                                                               */
/* ------------------------------------------------------------------ */

static int l2_signal(u8 code, u8 id, const u8 *data, u16 len)
{
    u8 pkt[128];

    if ((u16)(len + 4u) > sizeof(pkt))
        return -1;
    pkt[0] = code;
    pkt[1] = id;
    put_le16(&pkt[2], len);
    for (u16 i = 0; i < len; i++)
        pkt[4u + i] = data[i];
    return acl_send(L2CAP_CID_SIGNAL, pkt, (u16)(len + 4u));
}

static void l2_send_conn_req(void)
{
    u8 d[4];

    put_le16(&d[0], L2CAP_PSM_RFCOMM);
    put_le16(&d[2], L2CAP_CID_RFCOMM);
    signal_id++;
    uart_puts("hfp: l2cap connect\n");
    (void)l2_signal(L2CAP_CONN_REQ, signal_id, d, 4);
}

static void l2_send_cfg_req(void)
{
    u8 d[8];

    put_le16(&d[0], l2_remote_cid);
    put_le16(&d[2], 0); /* flags */
    d[4] = 0x01;        /* MTU option */
    d[5] = 2;
    put_le16(&d[6], 1021u);
    signal_id++;
    (void)l2_signal(L2CAP_CFG_REQ, signal_id, d, 8);
}

static void l2_send_cfg_rsp(u8 id)
{
    u8 d[10];

    put_le16(&d[0], l2_remote_cid);
    put_le16(&d[2], 0);
    put_le16(&d[4], 0); /* success */
    d[6] = 0x01;        /* MTU option */
    d[7] = 2;
    put_le16(&d[8], 679u);
    uart_puts("hfp: cfg rsp bytes");
    for (u8 i = 0; i < 10u; i++) {
        uart_putc(' ');
        uart_put_hex(d[i]);
    }
    uart_puts("\n");
    {
        int r = l2_signal(L2CAP_CFG_RSP, id, d, 10);
        uart_puts("hfp: cfg rsp send=");
        uart_put_u32((u32)r);
        uart_puts("\n");
    }
}

/* ------------------------------------------------------------------ */
/* RFCOMM                                                              */
/* ------------------------------------------------------------------ */

static u8 rf_crc_byte(u8 b)
{
    u8 c = 0;

    for (u8 i = 0; i < 8u; i++) {
        c ^= (u8)(b & 1u);
        b >>= 1;
        if (c & 1u)
            c = (u8)((c >> 1) ^ 0xe0u);
        else
            c >>= 1;
    }
    return c;
}

static u8 rf_crc(const u8 *p, u16 n)
{
    u8 crc = 0xffu;

    for (u16 i = 0; i < n; i++)
        crc = rf_crc_byte((u8)(crc ^ p[i]));
    return (u8)(0xffu - crc);
}

static int rf_send_cr(u8 dlci, u8 cr, u8 control, const u8 *info, u16 len)
{
    static u8 f[512];
    u16 n = 0;
    u16 fcs_len;
    u8 addr = (u8)((dlci << 2) | (cr << 1) | 1u);

    if ((u16)(len + 5u) > sizeof(f))
        return -1;
    f[n++] = addr;
    f[n++] = control;
    fcs_len = ((control & 0xefu) == RF_UIH) ? 2u : 3u;
    if (len < 128u) {
        f[n++] = (u8)((len << 1) | 1u);
    } else {
        f[n++] = (u8)((len & 0x7fu) << 1);
        f[n++] = (u8)(len >> 7);
        fcs_len = 4;
    }
    for (u16 i = 0; i < len; i++)
        f[n++] = info[i];
    f[n] = rf_crc(f, fcs_len);
    n++;
    if (control == (u8)(RF_SABM | 0x10u)) {
        uart_puts("hfp: sabm bytes");
        for (u16 i = 0; i < n; i++) {
            uart_putc(' ');
            uart_put_hex(f[i]);
        }
        uart_puts("\n");
    }
    {
        int r = acl_send((u16)(l2_remote_cid ? l2_remote_cid : L2CAP_CID_RFCOMM),
                         f, n);
        if (control == (u8)(RF_SABM | 0x10u)) {
            uart_puts("hfp: sabm send=");
            uart_put_u32((u32)r);
            uart_puts("\n");
        }
        return r;
    }
}
static int rf_send(u8 dlci, u8 control, const u8 *info, u16 len)
{
    return rf_send_cr(dlci, rf_cr, control, info, len);
}

static int rf_send_uih_cr(u8 dlci, u8 cr, const u8 *info, u16 len)
{
    return rf_send_cr(dlci, cr, RF_UIH, info, len);
}

static int rf_send_uih(u8 dlci, const u8 *info, u16 len)
{
    return rf_send_uih_cr(dlci, rf_cr, info, len);
}

/* Credit-based flow control grant: UIH with length 0 and one credit octet. */
static int rf_send_credit(u8 dlci, u8 credits)
{
    static u8 f[5];
    u8 addr = (u8)((dlci << 2) | (rf_cr << 1) | 1u);

    f[0] = addr;
    f[1] = 0xffu;
    f[2] = 0x01u; /* length 0, EA */
    f[3] = credits;
    f[4] = rf_crc(f, 2);
    uart_puts("hfp: credit grant ");
    uart_put_u32(credits);
    uart_puts("\n");
    return acl_send((u16)(l2_remote_cid ? l2_remote_cid : L2CAP_CID_RFCOMM),
                    f, 5);
}

/* Credit-based flow control frame: length 0, then the credit count. */

static int rf_send_mcc_cr(u8 type, u8 cr, const u8 *data, u8 len)
{
    u8 mcc[64];
    u16 n = 0;

    mcc[n++] = (u8)((type << 2) | (cr << 1) | 1u);
    mcc[n++] = (u8)((len << 1) | 1u);
    for (u8 i = 0; i < len; i++)
        mcc[n++] = data[i];
    if (type == RF_MCC_MSC || type == RF_MCC_PN) {
        uart_puts("hfp: mcc");
        for (u16 i = 0; i < n; i++) {
            uart_putc(' ');
            uart_put_hex(mcc[i]);
        }
        uart_puts("\n");
    }
    return rf_send_uih_cr(0, cr, mcc, n);
}

static int rf_send_mcc(u8 type, u8 cr, const u8 *data, u8 len)
{
    return rf_send_mcc_cr(type, cr, data, len);
}

static void rf_send_pn(void)
{
    u8 d[8];

    d[0] = HFP_DLCI;
    d[1] = 0x00; /* no credit based flow control */
    d[2] = 7;
    d[3] = 0;
    put_le16(&d[4], 674u);
    d[6] = 0;
    d[7] = 0;
    uart_puts("hfp: rfcomm pn\n");
    uart_puts("hfp: pn data");
    for (u8 i = 0; i < 8u; i++) {
        uart_putc(' ');
        uart_put_hex(d[i]);
    }
    uart_puts("\n");
    (void)rf_send_mcc(RF_MCC_PN, 1, d, 8);
}

static void rf_send_msc(void)
{
    u8 d[2];

    d[0] = (u8)((HFP_DLCI << 2) | 3u);
    d[1] = 0x8d;
    (void)rf_send_mcc_cr(RF_MCC_MSC, 1, d, 2);
}

static void hfp_at_reply(const char *s)
{
    u16 n = 0;

    while (s[n] != '\0' && n < 480u)
        n++;
    (void)rf_send_uih(HFP_DLCI, (const u8 *)s, n);
}

static void hfp_at_reply_ok(void)
{
    hfp_at_reply("\r\nOK\r\n");
}

static void hfp_handle_at(const u8 *line, u16 len)
{
    u8 text[96];
    u16 n = 0;

    for (u16 i = 0; i < len && n + 1u < sizeof(text); i++)
        text[n++] = line[i];
    text[n] = 0;
    uart_puts("hfp: ");
    uart_puts((const char *)text);
    uart_puts("\n");

    if (n >= 2u && text[0] == 'A' && text[1] == 'T') {
        if (n >= 8u && text[2] == '+' && text[3] == 'B' &&
            text[4] == 'R' && text[5] == 'S' && text[6] == 'F') {
            hfp_at_reply("\r\n+BRSF: 1\r\n");
            hfp_at_reply_ok();
        } else if (n >= 9u && text[2] == '+' && text[3] == 'C' &&
                   text[4] == 'I' && text[5] == 'N' && text[6] == 'D' &&
                   text[7] == '=' && text[8] == '?') {
            hfp_at_reply("\r\n+CIND: (\"service\",(0,1)),(\"call\",(0,1)),"
                         "(\"callsetup\",(0-3)),(\"callhold\",(0-2)),"
                         "(\"battchg\",(0-5)),(\"signal\",(0-5)),"
                         "(\"roam\",(0,1))\r\n");
            hfp_at_reply_ok();
        } else if (n >= 8u && text[2] == '+' && text[3] == 'C' &&
                   text[4] == 'I' && text[5] == 'N' && text[6] == 'D' &&
                   text[7] == '?') {
            hfp_at_reply("\r\n+CIND: 1,0,0,0,5,5,0\r\n");
            hfp_at_reply_ok();
        } else if (n >= 8u && text[2] == '+' && text[3] == 'C' &&
                   text[4] == 'M' && text[5] == 'E' && text[6] == 'R') {
            hfp_at_reply_ok();
            if (state == HFP_SLC) {
                state = HFP_READY;
                uart_puts("hfp: slc ready\n");
                (void)net_notify("hfp ready", 9);
                (void)hfp_notify(0);
            }
        } else if (n >= 8u && text[2] == '+' && text[3] == 'C' &&
                   text[4] == 'H' && text[5] == 'L' && text[6] == 'D' &&
                   text[7] == '?') {
            hfp_at_reply("\r\n+CHLD: (0,1,2,3)\r\n");
            hfp_at_reply_ok();
        } else if (n >= 8u && text[2] == '+' && text[3] == 'C' &&
                   text[4] == 'L' && text[5] == 'I' && text[6] == 'P') {
            hfp_at_reply_ok();
        } else if (n >= 8u && text[2] == '+' && text[3] == 'C' &&
                   text[4] == 'C' && text[5] == 'W' && text[6] == 'A') {
            hfp_at_reply_ok();
        } else if (n >= 9u && text[2] == '+' && text[3] == 'N' &&
                   text[4] == 'R' && text[5] == 'E' && text[6] == 'C') {
            hfp_at_reply_ok();
        } else if (n >= 9u && text[2] == '+' && text[3] == 'C' &&
                   text[4] == 'M' && text[5] == 'E' && text[6] == 'E') {
            hfp_at_reply_ok();
        } else if (n >= 9u && text[2] == '+' && text[3] == 'B' &&
                   text[4] == 'I' && text[5] == 'N' && text[6] == 'P') {
            hfp_at_reply_ok();
        } else if (n >= 8u && text[2] == '+' && text[3] == 'C' &&
                   text[4] == 'H' && text[5] == 'U' && text[6] == 'P') {
            hfp_at_reply_ok();
        } else if (n >= 8u && text[2] == '+' && text[3] == 'C' &&
                   text[4] == 'K' && text[5] == 'P' && text[6] == 'D') {
            hfp_at_reply_ok();
        } else if (n >= 7u && text[2] == '+' && text[3] == 'V' &&
                   text[4] == 'G' &&
                   (text[5] == 'S' || text[5] == 'M')) {
            hfp_at_reply_ok();
        } else {
            hfp_at_reply_ok();
        }
    } else {
        hfp_at_reply_ok();
    }
}

static void hfp_feed(const u8 *data, u16 len)
{
    for (u16 i = 0; i < len; i++) {
        u8 c = data[i];

        if (c == '\r' || c == '\n') {
            if (rf_line_len > 0u) {
                hfp_handle_at(rf_line, rf_line_len);
                rf_line_len = 0;
            }
        } else if (rf_line_len + 1u < sizeof(rf_line)) {
            rf_line[rf_line_len++] = c;
        }
    }
}

static void rf_handle(const u8 *f, u16 n)
{
    u8 addr, ctrl, dlci;
    u16 len;
    u16 hdr;
    const u8 *info;
    u16 ilen;

    if (n < 4u)
        return;
    addr = f[0];
    ctrl = f[1];
    dlci = (u8)(addr >> 2);
    if (f[2] & 1u) {
        len = (u16)(f[2] >> 1);
        hdr = 3;
    } else {
        if (n < 5u)
            return;
        len = (u16)((f[2] >> 1) | ((u16)f[3] << 7));
        hdr = 4;
    }
    if ((u16)(hdr + len) > n)
        len = (u16)(n - hdr);
    info = &f[hdr];
    ilen = len;

    if ((ctrl & 0xefu) == RF_SABM) {
        if (dlci == 0) {
            uart_puts("hfp: rfcomm sabm0\n");
            (void)rf_send_cr(0, 1, (u8)(RF_UA | 0x10u), 0, 0);
            rf_send_pn();
            state = HFP_RF_PN;
        } else if (dlci == HFP_DLCI) {
            uart_puts("hfp: rfcomm sabm dlci\n");
            (void)rf_send_cr(dlci, 1, (u8)(RF_UA | 0x10u), 0, 0);
            rf_send_msc();
            (void)rf_send_credit(HFP_DLCI, 34);
            state = HFP_SLC;
            uart_puts("hfp: probe AT\n");
            hfp_at_reply("AT\r");
            uart_puts("hfp: waiting slc\n");
        }
        return;
    }
    if ((ctrl & 0xefu) == RF_UA) {
        uart_puts("hfp: rfcomm ua\n");
        if (dlci == 0 && state == HFP_RF_SABM0) {
            rf_send_pn();
            state = HFP_RF_PN;
        } else if (dlci == HFP_DLCI && state == HFP_RF_SABM_DLCI) {
            rf_send_msc();
            (void)rf_send_credit(HFP_DLCI, 34);
            state = HFP_SLC;
            uart_puts("hfp: waiting slc\n");
        }
        return;
    }
    if ((ctrl & 0xefu) == RF_DM) {
        uart_puts("hfp: rfcomm dm\n");
        return;
    }
    if ((ctrl & 0xefu) != RF_UIH)
        return;
    if (dlci != 0 && ctrl == 0xffu && ilen == 1u)
        return; /* credit-based flow control frame */

    if (dlci == 0) {
        /* Multiplexer control channel. */
        if (ilen >= 2u) {
            u8 type = (u8)(info[0] >> 2);
            u8 mcr = (u8)((info[0] >> 1) & 1u);
            u16 mlen = (u16)(info[1] >> 1);
            const u8 *val = &info[2];

            if ((u16)(2u + mlen) > ilen)
                mlen = (u16)(ilen - 2u);
            if (type == RF_MCC_PN) {
                u8 credits = (mlen >= 8u) ? val[7] : 0u;

                uart_puts("hfp: rfcomm pn rsp credits=");
                uart_put_u32(credits);
                uart_puts("\n");
                if (state == HFP_RF_PN) {
                    if (credits == 0u && pn_retry < 2u) {
                        pn_retry++;
                        uart_puts("hfp: pn zero, defer sabm\n");
                    } else {
                        uart_puts("hfp: sabm dlci send\n");
                        (void)rf_send(HFP_DLCI, (u8)(RF_SABM | 0x10u), 0, 0);
                        state = HFP_RF_SABM_DLCI;
                    }
                }
            } else if (type == RF_MCC_MSC) {
                if (mcr) {
                    msc_val[0] = val[0];
                    msc_val[1] = val[1];
                    msc_pending = 1;
                    msc_delay = 0;
                }
            }
        }
        return;
    }
    if (dlci == HFP_DLCI)
        hfp_feed(info, ilen);
}

/* ------------------------------------------------------------------ */
/* L2CAP dispatch                                                      */
/* ------------------------------------------------------------------ */

static void l2_signal_in(const u8 *p, u16 n)
{
    u8 code, id;

    if (n < 4u)
        return;
    code = p[0];
    id = p[1];
    uart_puts("hfp: l2sig ");
    uart_put_hex(code);
    uart_puts(" id=");
    uart_put_u32(id);
    uart_puts("\n");
    n = get_le16(&p[2]);
    p += 4;
    if (code == L2CAP_CONN_RSP && n >= 8u) {
        u16 dcid = get_le16(&p[0]);
        u16 result = get_le16(&p[4]);

        if (result == 1u) {
            uart_puts("hfp: l2cap pending\n");
            return;
        }
        if (result != 0) {
            uart_puts("hfp: l2cap refused ");
            uart_put_hex((u8)(result >> 8));
            uart_put_hex((u8)result);
            uart_puts("\n");
            return;
        }
        l2_remote_cid = dcid;
        uart_puts("hfp: l2cap open cid=");
        uart_put_hex(dcid);
        uart_puts("\n");
        l2_send_cfg_req();
        state = HFP_L2CAP_CFG;
    } else if (code == L2CAP_CFG_REQ) {
        uart_puts("hfp: cfg req\n");
        l2_send_cfg_rsp(id);
        l2_cfg_remote = 1;
        if (l2_cfg_local && l2_remote_cid != 0u && state == HFP_L2CAP_CFG) {
            uart_puts("hfp: rfcomm sabm0 send\n");
            (void)rf_send(0, (u8)(RF_SABM | 0x10u), 0, 0);
            state = HFP_RF_SABM0;
        }
    } else if (code == L2CAP_CFG_RSP && n >= 6u) {
        u16 result = get_le16(&p[4]);
        uart_puts("hfp: cfg rsp result=");
        uart_put_hex((u8)result);
        uart_puts("\n");
        if (result == 0u || result == 1u) {
            l2_cfg_local = 1;
            if (l2_cfg_remote && l2_remote_cid != 0u &&
                state == HFP_L2CAP_CFG) {
                uart_puts("hfp: rfcomm sabm0 send\n");
                (void)rf_send(0, (u8)(RF_SABM | 0x10u), 0, 0);
                state = HFP_RF_SABM0;
            }
        }
    } else if (code == L2CAP_DISCONN_REQ && n >= 4u) {
        u8 d[4];
        put_le16(&d[0], get_le16(&p[0]));
        put_le16(&d[2], L2CAP_CID_RFCOMM);
        (void)l2_signal(L2CAP_DISCONN_RSP, id, d, 4);
        hfp_reset();
    } else if (code == L2CAP_ECHO_REQ) {
        (void)l2_signal(L2CAP_ECHO_RSP, id, p, n);
    } else if (code == L2CAP_INFO_REQ && n >= 2u) {
        u8 d[12];
        u16 req = get_le16(&p[0]);
        u8 len = 0;

        put_le16(&d[0], req);
        put_le16(&d[2], 0);
        if (req == 0x0002u) {
            put_le16(&d[4], 4);
            put_le16(&d[6], 0x0000u);
            len = 8;
        } else if (req == 0x0003u) {
            put_le16(&d[4], 8);
            d[6] = 0x02; /* signaling channel */
            d[7] = 0;
            d[8] = 0;
            d[9] = 0;
            d[10] = 0;
            d[11] = 0;
            len = 12;
        } else {
            put_le16(&d[2], 1); /* not supported */
            put_le16(&d[4], 0);
            len = 6;
        }
        (void)l2_signal(L2CAP_INFO_RSP, id, d, len);
    }
}

static void l2_data_in(u16 cid, const u8 *p, u16 n)
{
    if (cid == L2CAP_CID_RFCOMM || cid == l2_remote_cid)
        rf_handle(p, n);
}

/* ------------------------------------------------------------------ */
/* Public                                                              */
/* ------------------------------------------------------------------ */

void hfp_reset(void)
{
    conn_handle = 0;
    active = 0;
    state = HFP_IDLE;
    signal_id = 0;
    l2_remote_cid = 0;
    l2_cfg_local = 0;
    l2_cfg_remote = 0;
    pn_retry = 0;
    msc_pending = 0;
    msc_delay = 0;
    rf_line_len = 0;
}

void hfp_on_connected(u16 handle)
{
    hfp_reset();
    conn_handle = (u16)(handle & 0x0fffu);
    active = 1;
    rf_cr = 1;
    state = HFP_L2CAP_CONN;
    uart_puts("hfp: acl up\n");
    l2_send_conn_req();
}

void hfp_on_disconnected(void)
{
    hfp_reset();
}

int hfp_ready(void)
{
    return state == HFP_READY;
}

void hfp_poll(void)
{
    static u8 buf[512];
    u32 got;
    static u32 retry;

    if (!active)
        return;
    while (usb_hci_recv_acl(buf, sizeof(buf), &got) == 1) {
        u16 handle;
        u16 dlen;
        u16 llen;
        u16 cid;

        if (got < 8u)
            continue;
        handle = get_le16(&buf[0]) & 0x0fffu;
        dlen = get_le16(&buf[2]);
        if ((u32)dlen + 4u > got)
            dlen = (u16)(got - 4u);
        if (handle != conn_handle || dlen < 4u)
            continue;
        llen = get_le16(&buf[4]);
        cid = get_le16(&buf[6]);
        if ((u16)(llen + 4u) > dlen)
            llen = (u16)(dlen - 4u);
        if (cid == L2CAP_CID_SIGNAL)
            l2_signal_in(&buf[8], llen);
        else
            l2_data_in(cid, &buf[8], llen);
    }

    if (msc_pending) {
        msc_delay++;
        if (msc_delay >= 20u) {
            msc_pending = 0;
            uart_puts("hfp: msc delay rsp\n");
            (void)rf_send_mcc_cr(RF_MCC_MSC, 0, msc_val, 2);
        }
    }

    retry++;
    if (retry >= 200u) {
        retry = 0;
        if (state == HFP_RF_SABM0) {
            uart_puts("hfp: retry sabm0\n");
            (void)rf_send(0, (u8)(RF_SABM | 0x10u), 0, 0);
        } else if (state == HFP_RF_PN) {
            if (pn_retry < 2u) {
                uart_puts("hfp: retry pn\n");
                rf_send_pn();
            } else {
                uart_puts("hfp: pn gave up, sabm dlci\n");
                (void)rf_send(HFP_DLCI, (u8)(RF_SABM | 0x10u), 0, 0);
                state = HFP_RF_SABM_DLCI;
            }
        } else if (state == HFP_RF_SABM_DLCI) {
            uart_puts("hfp: retry sabm dlci\n");
            (void)rf_send(HFP_DLCI, (u8)(RF_SABM | 0x10u), 0, 0);
        } else if (state == HFP_SLC) {
            /* Wait for the headset (HF) to drive the SLC AT sequence. */
        }
    }
}

int hfp_notify(const char *text)
{
    (void)text;
    if (state != HFP_READY)
        return -1;
    uart_puts("hfp: ring\n");
    hfp_at_reply("\r\n+CIEV: 3,1\r\n");
    hfp_at_reply("\r\nRING\r\n");
    hfp_at_reply("\r\n+CLIP: \"10086\",145\r\n");
    return 0;
}
