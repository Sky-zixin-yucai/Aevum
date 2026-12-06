#include "a2dp.h"

#include "../drivers/usb_hci.h"
#include "../drivers/uart.h"
#include "../sched.h"

/*
 * A2DP source over the real USB HCI transport.
 *
 * Layers:
 *   HCI ACL -> L2CAP (PSM 0x0019) -> AVDTP signalling
 *   second L2CAP channel on PSM 0x0019 -> RTP + SBC media payload
 *
 * 关键格式（真机抓包验过）：
 *   - AVDTP 头 2 字节：byte0 = TL<<4 | pkt<<2 | msg_type，byte1 = signal id
 *   - 响应 msg_type 在 byte0 的低 2 位，accept = 2
 *   - SEP 信息 2 字节：byte0 = in_use<<7 | seid<<2，byte1 = media<<4 | tsep<<3
 *   - SBC 能力 6 字节：media, codec, freq|mode, blk|sub|alloc, bitpool min/max
 *   - 媒体净荷 = 1 字节帧数 + N 个 SBC 帧（少这个字节耳机全程静音）
 */

#define L2CAP_CID_SIGNAL 0x0001u
#define L2CAP_CID_SIG 0x0042u
#define L2CAP_CID_MEDIA 0x0044u
#define L2CAP_PSM_AVDTP 0x0019u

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

#define AVDTP_DISCOVER 0x01u
#define AVDTP_GET_CAP 0x02u
#define AVDTP_SET_CONF 0x03u
#define AVDTP_OPEN 0x06u
#define AVDTP_START 0x07u

#define AVDTP_MSG_CMD 0x00u
#define AVDTP_MSG_ACCEPT 0x02u
#define AVDTP_MSG_REJECT 0x03u

#define LOCAL_SEID 0x0eu

/* 5 帧 × 119 字节（44.1kHz / Joint Stereo / 16 blocks / 8 subbands /
 * Loudness / bitpool 53），正好和 BlueZ 的默认打包大小一致。 */
#define FRAMES_PER_PACKET 5u
#define FRAME_MAX 128u
#define PACKET_MAX (1u + FRAMES_PER_PACKET * FRAME_MAX)

/* 一包音频在空口上的时长：5 × 128 样本 @44.1k = 14.51ms。 */
#define PACKET_US 14510u

enum {
    A2DP_IDLE = 0,
    A2DP_SIG_CONN,
    A2DP_SIG_CFG,
    A2DP_DISCOVER,
    A2DP_GET_CAP,
    A2DP_SET_CONF,
    A2DP_OPEN,
    A2DP_MEDIA_CONN,
    A2DP_MEDIA_CFG,
    A2DP_START,
    A2DP_STREAM
};

static u16 conn_handle;
static u8 active;
static u8 enabled;
static u8 state;
static u8 sig_tl;

static u16 sig_remote_cid;
static u8 sig_cfg_local;
static u8 sig_cfg_remote;
static u16 media_remote_cid;
static u8 media_cfg_local;
static u8 media_cfg_remote;

static u8 expect_id;
static u8 expect_kind;
static u8 retry_count;
static u8 retry_delay;

static u8 remote_seid;
static u8 sbc_conf[6];

static u16 rtp_seq;
static u32 rtp_ts;
static u32 credit_us;
static u32 last_tick;
static u32 packets_sent;
static u32 want_idx;
static u8 done_reported;

static u32 clip_packets(void);
static void media_pump(void);

static u16 get_le16(const u8 *p)
{
    return (u16)p[0] | ((u16)p[1] << 8);
}

static void put_le16(u8 *p, u16 v)
{
    p[0] = (u8)v;
    p[1] = (u8)(v >> 8);
}

static void put_le32(u8 *p, u32 v)
{
    p[0] = (u8)v;
    p[1] = (u8)(v >> 8);
    p[2] = (u8)(v >> 16);
    p[3] = (u8)(v >> 24);
}

/* ------------------------------------------------------------------ */
/* HCI ACL                                                             */
/* ------------------------------------------------------------------ */

static int acl_send(u16 cid, const u8 *payload, u16 len)
{
    static u8 pkt[1024];
    u16 total = (u16)(len + 4u);
    int rc;

    if (!active || len > 1000u)
        return -1;
    put_le16(&pkt[0], conn_handle); /* PB=00，首个可刷新包 */
    put_le16(&pkt[2], total);
    put_le16(&pkt[4], len);
    put_le16(&pkt[6], cid);
    for (u16 i = 0; i < len; i++)
        pkt[8u + i] = payload[i];
    rc = usb_hci_send_acl(pkt, (u32)(8u + len));
    if (rc != 0) {
        uart_puts("a2dp: acl send rc=");
        uart_put_hex((u32)rc);
        uart_puts("\n");
    }
    return rc;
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

static void l2_send_conn_req(u16 psm, u16 scid)
{
    u8 d[4];

    put_le16(&d[0], psm);
    put_le16(&d[2], scid);
    sig_tl++;
    expect_id = sig_tl;
    expect_kind = L2CAP_CONN_REQ;
    uart_puts("a2dp: l2cap conn cid=");
    uart_put_hex(scid);
    uart_puts("\n");
    (void)l2_signal(L2CAP_CONN_REQ, sig_tl, d, 4);
}

static void l2_send_cfg_req(u16 rcid)
{
    u8 d[8];

    put_le16(&d[0], rcid);
    put_le16(&d[2], 0);
    d[4] = 0x01; /* MTU */
    d[5] = 2;
    put_le16(&d[6], 672u);
    sig_tl++;
    expect_id = sig_tl;
    expect_kind = L2CAP_CFG_REQ;
    (void)l2_signal(L2CAP_CFG_REQ, sig_tl, d, 8);
}

static void l2_send_cfg_rsp(u8 id, u16 rcid, const u8 *opts, u16 olen)
{
    u8 d[80];

    if (olen > sizeof(d) - 6u)
        olen = (u16)(sizeof(d) - 6u);
    put_le16(&d[0], rcid);
    put_le16(&d[2], 0);
    put_le16(&d[4], 0);
    for (u16 i = 0; i < olen; i++)
        d[6u + i] = opts[i];
    (void)l2_signal(L2CAP_CFG_RSP, id, d, (u16)(6u + olen));
}

/* ------------------------------------------------------------------ */
/* AVDTP                                                               */
/* ------------------------------------------------------------------ */

static void avdtp_send(u8 sig, const u8 *payload, u16 len, u8 kind)
{
    u8 pkt[64];

    sig_tl = (u8)((sig_tl + 1u) % 16u);
    expect_id = sig_tl;
    expect_kind = kind;
    pkt[0] = (u8)((sig_tl << 4) | AVDTP_MSG_CMD);
    pkt[1] = sig;
    for (u16 i = 0; i < len; i++)
        pkt[2u + i] = payload[i];
    (void)acl_send(sig_remote_cid, pkt, (u16)(len + 2u));
}

static void avdtp_discover(void)
{
    uart_puts("a2dp: discover\n");
    avdtp_send(AVDTP_DISCOVER, 0, 0, AVDTP_DISCOVER);
    state = A2DP_DISCOVER;
}

static void avdtp_get_cap(u8 seid)
{
    u8 d[1];

    d[0] = (u8)(seid << 2);
    uart_puts("a2dp: getcap seid=");
    uart_put_hex(seid);
    uart_puts("\n");
    avdtp_send(AVDTP_GET_CAP, d, 1, AVDTP_GET_CAP);
    state = A2DP_GET_CAP;
}

/* 从耳机声明的 SBC 能力里挑一套能用的配置。 */
static void pick_config(const u8 *caps, u8 out[6])
{
    u8 freq = caps[2];
    u8 blk = caps[3];
    u8 bp_max = caps[5];

    out[0] = 0x00; /* media type: audio */
    out[1] = 0x00; /* codec: SBC */
    out[2] = (u8)((freq & 0x20u) ? 0x20u : 0x10u);          /* 44.1 / 48k */
    out[2] |= (u8)((freq & 0x01u) ? 0x01u : 0x02u);         /* Joint/Stereo */
    out[3] = 0x10;                                          /* 16 blocks */
    out[3] |= (u8)((blk & 0x04u) ? 0x04u : 0x08u);          /* 8 subbands */
    out[3] |= (u8)((blk & 0x01u) ? 0x01u : 0x02u);          /* Loudness */
    out[4] = (u8)(bp_max >= 53u ? 53u : bp_max);
    out[5] = out[4];
}

static void avdtp_set_conf(u8 seid)
{
    u8 d[10];

    d[0] = (u8)(seid << 2);
    d[1] = (u8)(LOCAL_SEID << 2);
    d[2] = 0x07; /* media codec */
    d[3] = 0x06;
    for (u8 i = 0; i < 6u; i++)
        d[4u + i] = sbc_conf[i];
    uart_puts("a2dp: setconf\n");
    avdtp_send(AVDTP_SET_CONF, d, 10, AVDTP_SET_CONF);
    state = A2DP_SET_CONF;
}

static void avdtp_open(void)
{
    u8 d[1];

    d[0] = (u8)(remote_seid << 2);
    uart_puts("a2dp: open\n");
    avdtp_send(AVDTP_OPEN, d, 1, AVDTP_OPEN);
    state = A2DP_OPEN;
}

static void avdtp_start(void)
{
    u8 d[1];

    d[0] = (u8)(remote_seid << 2);
    uart_puts("a2dp: start\n");
    avdtp_send(AVDTP_START, d, 1, AVDTP_START);
    state = A2DP_START;
}

/* AVDTP 响应处理。 */
static void avdtp_input(const u8 *p, u16 n)
{
    u8 tl;
    u8 msg;
    u8 sig;
    const u8 *body;
    u16 blen;

    if (n < 2u)
        return;
    tl = (u8)(p[0] >> 4);
    msg = (u8)(p[0] & 0x03u);
    sig = p[1];
    body = &p[2];
    blen = (u16)(n - 2u);
    if (tl != expect_id || sig != expect_kind)
        return;
    if (msg == AVDTP_MSG_REJECT) {
        uart_puts("a2dp: reject sig=");
        uart_put_hex(sig);
        uart_puts(" err=");
        if (blen >= 1u)
            uart_put_hex(body[0]);
        uart_puts("\n");
        return;
    }
    if (msg != AVDTP_MSG_ACCEPT)
        return;

    if (sig == AVDTP_DISCOVER) {
        /* body: SEP 信息对，找空闲的 audio sink */
        u8 found = 0xffu;

        for (u16 i = 0; i + 1u < blen; i += 2u) {
            u8 b0 = body[i];
            u8 b1 = body[i + 1u];
            u8 in_use = (u8)((b0 >> 7) & 1u);
            u8 seid = (u8)((b0 >> 2) & 0x3fu);
            u8 media = (u8)((b1 >> 4) & 0x0fu);
            u8 tsep = (u8)((b1 >> 3) & 1u);

            if (!in_use && media == 0u && tsep == 1u && found == 0xffu)
                found = seid;
        }
        if (found == 0xffu) {
            uart_puts("a2dp: no free sink sep\n");
            return;
        }
        remote_seid = found;
        avdtp_get_cap(found);
    } else if (sig == AVDTP_GET_CAP) {
        /* body: SEP 信息 2 字节 + 服务能力列表 */
        u16 i = 2;

        while (i + 1u < blen) {
            u8 cat = body[i];
            u8 len = body[i + 1u];

            if (cat == 0x07u && len >= 6u) {
                for (u8 k = 0; k < 6u; k++)
                    uart_put_hex(body[i + 2u + k]);
                uart_puts("\n");
                pick_config(&body[i + 2u], sbc_conf);
                break;
            }
            i = (u16)(i + 2u + len);
        }
        avdtp_set_conf(remote_seid);
    } else if (sig == AVDTP_SET_CONF) {
        avdtp_open();
    } else if (sig == AVDTP_OPEN) {
        /* 传输通道要在 OPEN 之后建，先连 L2CAP */
        l2_send_conn_req(L2CAP_PSM_AVDTP, L2CAP_CID_MEDIA);
        state = A2DP_MEDIA_CONN;
    } else if (sig == AVDTP_START) {
        state = A2DP_STREAM;
        credit_us = 0;
        last_tick = sched_ticks();
        if (clip_packets() == 0u) {
            uart_puts("a2dp: no clip loaded\n");
            return;
        }
        uart_puts("a2dp: streaming packets=");
        uart_put_u32(clip_packets());
        uart_puts("\n");
    }
}

/* ------------------------------------------------------------------ */
/* ------------------------------------------------------------------ */
/* 媒体载荷（编译期内嵌）                                               */
/* ------------------------------------------------------------------ */

/*
 * SBC 编码留在宿主做：tools/make_sbc.py 用 libsbc 把 WAV 编成
 * "帧数 + N 个 SBC 帧" 的定长记录，生成 tools/notify_sbc.bin。
 * 数据不进内核镜像：QEMU 由 -device loader 放到 CLIP_BASE，物理板从 flash
 * 分区映射到同一地址，内核只记地址和长度（build/clip_info.h）。
 */

#define SBC_FRAME_BYTES 119u
#define CLIP_RECORD (1u + FRAMES_PER_PACKET * SBC_FRAME_BYTES)

#include "clip_info.h"

static u32 clip_packets(void)
{
    if (CLIP_LEN < CLIP_RECORD)
        return 0;
    if (*(volatile const u8 *)CLIP_BASE == 0u)
        return 0; /* 外部区没有加载 */
    return CLIP_LEN / CLIP_RECORD;
}

u32 a2dp_clip_packets(void)
{
    return clip_packets();
}

/* 到点就发一包：RTP 头 + 帧数 + SBC 帧。节奏用“时间配额”算，
 * 每 tick 攒 10ms，攒够一包的 14.51ms 就发，避免绝对时间戳漂移。 */
static void media_pump(void)
{
    u32 now = sched_ticks();
    static u8 pkt[12u + CLIP_RECORD];

    credit_us += (now - last_tick) * 10000u;
    last_tick = now;
    if (credit_us > 60000u)
        credit_us = 60000u; /* 停过一阵就别一次性补一大串 */

    while (state == A2DP_STREAM) {
        const u8 *rec;
        u16 len;
        u8 frames;

        if (want_idx >= clip_packets()) {
            if (!done_reported) {
                done_reported = 1;
                uart_puts("a2dp: done packets=");
                uart_put_u32(packets_sent);
                uart_puts("\n");
            }
            return;
        }
        if (credit_us < PACKET_US)
            return;

        rec = (const u8 *)(CLIP_BASE + want_idx * CLIP_RECORD);
        frames = rec[0];
        if (frames == 0u || frames > FRAMES_PER_PACKET) {
            want_idx++;
            continue;
        }

        pkt[0] = 0x80;                                /* V=2 */
        pkt[1] = packets_sent == 0u ? 0xe0u : 0x60u;  /* 首包 marker + PT 96 */
        put_le16(&pkt[2], rtp_seq);
        put_le32(&pkt[4], rtp_ts);
        put_le32(&pkt[8], 0x0000beefu);
        pkt[12] = frames;
        for (u16 i = 0; i < (u16)frames * SBC_FRAME_BYTES; i++)
            pkt[13u + i] = rec[1u + i];
        len = (u16)(13u + (u16)frames * SBC_FRAME_BYTES);

        if (acl_send(media_remote_cid, pkt, len) != 0)
            return; /* 控制器没空位，下个 tick 再试 */

        rtp_seq++;
        rtp_ts += 128u * (u32)frames;
        want_idx++;
        packets_sent++;
        credit_us -= PACKET_US;
    }
}

/* ------------------------------------------------------------------ */
/* L2CAP 输入                                                          */
/* ------------------------------------------------------------------ */

static void l2_signal_in(const u8 *p, u16 n)
{
    u8 code;
    u8 id;
    u16 len;

    if (n < 4u)
        return;
    code = p[0];
    id = p[1];
    len = get_le16(&p[2]);
    p += 4;
    if (len > (u16)(n - 4u))
        len = (u16)(n - 4u);

    if (code == L2CAP_CONN_RSP && len >= 8u) {
        u16 dcid = get_le16(&p[0]);
        u16 result = get_le16(&p[4]);

        if (result == 1u)
            return; /* pending */
        if (result != 0u) {
            uart_puts("a2dp: l2cap refused\n");
            return;
        }
        if (state == A2DP_SIG_CONN) {
            sig_remote_cid = dcid;
            uart_puts("a2dp: sig cid=");
            uart_put_hex(dcid);
            uart_puts("\n");
            l2_send_cfg_req(dcid);
            state = A2DP_SIG_CFG;
        } else if (state == A2DP_MEDIA_CONN) {
            media_remote_cid = dcid;
            uart_puts("a2dp: media cid=");
            uart_put_hex(dcid);
            uart_puts("\n");
            l2_send_cfg_req(dcid);
            state = A2DP_MEDIA_CFG;
        }
    } else if (code == L2CAP_CFG_REQ && len >= 4u) {
        u16 rcid = (state == A2DP_MEDIA_CFG) ? media_remote_cid
                                             : sig_remote_cid;

        uart_puts("a2dp: cfg req\n");
        l2_send_cfg_rsp(id, rcid, &p[4], (u16)(len - 4u));
        if (state == A2DP_SIG_CFG)
            sig_cfg_remote = 1;
        else if (state == A2DP_MEDIA_CFG)
            media_cfg_remote = 1;
    } else if (code == L2CAP_CFG_RSP && len >= 6u) {
        u16 result = get_le16(&p[4]);

        if (result != 0u && result != 1u)
            return;
        if (state == A2DP_SIG_CFG)
            sig_cfg_local = 1;
        else if (state == A2DP_MEDIA_CFG)
            media_cfg_local = 1;
    } else if (code == L2CAP_DISCONN_REQ && len >= 4u) {
        u8 d[4];

        put_le16(&d[0], get_le16(&p[0]));
        put_le16(&d[2], get_le16(&p[2]));
        (void)l2_signal(L2CAP_DISCONN_RSP, id, d, 4);
        uart_puts("a2dp: l2cap disc\n");
        a2dp_reset();
    } else if (code == L2CAP_ECHO_REQ) {
        (void)l2_signal(L2CAP_ECHO_RSP, id, p, len);
    } else if (code == L2CAP_INFO_REQ && len >= 2u) {
        u8 d[12];
        u16 req = get_le16(&p[0]);
        u8 out = 0;

        put_le16(&d[0], req);
        put_le16(&d[2], 0);
        if (req == 0x0002u) {
            put_le16(&d[4], 4);
            put_le16(&d[6], 0);
            out = 8;
        } else if (req == 0x0003u) {
            put_le16(&d[4], 8);
            d[6] = 0x02;
            d[7] = 0;
            d[8] = 0;
            d[9] = 0;
            d[10] = 0;
            d[11] = 0;
            out = 12;
        } else {
            put_le16(&d[2], 1);
            put_le16(&d[4], 0);
            out = 6;
        }
        (void)l2_signal(L2CAP_INFO_RSP, id, d, out);
    }
}

/* ------------------------------------------------------------------ */
/* Public                                                              */
/* ------------------------------------------------------------------ */

void a2dp_reset(void)
{
    conn_handle = 0;
    active = 0;
    state = A2DP_IDLE;
    sig_remote_cid = 0;
    media_remote_cid = 0;
    sig_cfg_local = 0;
    sig_cfg_remote = 0;
    media_cfg_local = 0;
    media_cfg_remote = 0;
    expect_id = 0;
    expect_kind = 0;
    retry_count = 0;
    retry_delay = 0;
    remote_seid = 0;
    done_reported = 0;
    want_idx = 0;
    packets_sent = 0;
    rtp_seq = 0;
    rtp_ts = 0;
    credit_us = 0;
    last_tick = sched_ticks();
}

void a2dp_enable(int on)
{
    enabled = on ? 1u : 0u;
    if (!enabled)
        a2dp_reset();
}

int a2dp_enabled(void)
{
    return enabled ? 1 : 0;
}

void a2dp_on_connected(u16 handle)
{
    a2dp_reset();
    conn_handle = (u16)(handle & 0x0fffu);
    active = 1;
    uart_puts("a2dp: acl up\n");
    l2_send_conn_req(L2CAP_PSM_AVDTP, L2CAP_CID_SIG);
    state = A2DP_SIG_CONN;
}

void a2dp_on_disconnected(void)
{
    a2dp_reset();
}

int a2dp_state(void)
{
    if (!enabled)
        return -1;
    if (state == A2DP_STREAM)
        return 0;
    if (!active)
        return 2;
    return 1;
}

void a2dp_poll(void)
{
    static u8 buf[512];
    u32 got;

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
        else if (cid == L2CAP_CID_SIG)
            avdtp_input(&buf[8], llen);
        /* 媒体通道上耳机一般不发数据，忽略 */
    }

    /* 两个通道的配置都完成后推进状态机 */
    if (state == A2DP_SIG_CFG && sig_cfg_local && sig_cfg_remote) {
        sig_cfg_local = 0;
        sig_cfg_remote = 0;
        avdtp_discover();
    }
    if (state == A2DP_MEDIA_CFG && media_cfg_local && media_cfg_remote) {
        media_cfg_local = 0;
        media_cfg_remote = 0;
        avdtp_start();
    }

    /* 卡住就重发一次，避免一次丢包整条链路停住 */
    retry_delay++;
    if (retry_delay >= 40u) {
        retry_delay = 0;
        if (state == A2DP_DISCOVER) {
            avdtp_discover();
        } else if (state == A2DP_GET_CAP) {
            avdtp_get_cap(remote_seid);
        } else if (state == A2DP_OPEN) {
            avdtp_open();
        } else if (state == A2DP_START) {
            avdtp_start();
        }
        retry_count++;
    }

    if (state == A2DP_STREAM)
        media_pump();
}

int a2dp_stats(u32 *sent, u32 *need)
{
    if (sent)
        *sent = packets_sent;
    if (need)
        *need = want_idx;
    return 0;
}
