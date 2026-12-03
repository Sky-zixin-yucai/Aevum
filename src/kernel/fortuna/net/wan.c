#include "wan.h"

#include "drivers/uart.h"
#include "goal.h"
#include "intent.h"
#include "joint.h"
#include "motion.h"
#include "net.h"
#include "sched.h"

#define WAN_HELLO_PERIOD 100u   /* 1 s at 100 Hz */
#define WAN_STATUS_PERIOD 50u   /* 2 Hz */
#define WAN_HEARTBEAT_PERIOD 500u

static u32 device_id;
static u32 session_id;
static u32 server_ip;
static u16 server_port;
static u32 seq_out;
static u32 last_intent_seq;
static u32 last_hello_tick;
static u32 last_status_tick;
static u32 last_heartbeat_tick;
static u8 registered;
static u8 hello_sent;

static u8 tx_frame[WAN_MAX_WIRE];
static u8 rx_frame[WAN_MAX_WIRE];

static unsigned int get_u16le(const u8 *p)
{
    return (unsigned int)p[0] | ((unsigned int)p[1] << 8);
}

static u32 get_u32le(const u8 *p)
{
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) |
           ((u32)p[3] << 24);
}

static void put_u16le(u8 *p, unsigned int value)
{
    p[0] = (u8)(value & 0xffu);
    p[1] = (u8)((value >> 8) & 0xffu);
}

static void put_u32le(u8 *p, u32 value)
{
    p[0] = (u8)(value & 0xffu);
    p[1] = (u8)((value >> 8) & 0xffu);
    p[2] = (u8)((value >> 16) & 0xffu);
    p[3] = (u8)((value >> 24) & 0xffu);
}

static int send_frame(u8 type, u32 seq, const u8 *payload, u16 len)
{
    int rc;

    if (payload == 0 && len != 0)
        return -1;
    if ((u32)len + WAN_HEADER > sizeof(tx_frame))
        return -1;

    tx_frame[0] = WAN_MAGIC;
    tx_frame[1] = WAN_VERSION;
    tx_frame[2] = type;
    tx_frame[3] = 0;
    put_u32le(&tx_frame[4], device_id);
    put_u32le(&tx_frame[8], session_id);
    put_u32le(&tx_frame[12], seq);
    put_u16le(&tx_frame[16], 0);
    put_u16le(&tx_frame[18], len);
    for (u16 i = 0; i < len; i++)
        tx_frame[WAN_HEADER + i] = payload[i];

    rc = net_udp_send(server_ip, server_port, WAN_PORT, tx_frame,
                      WAN_HEADER + len);
    if (rc != 0) {
        uart_puts("wan: send type ");
        uart_put_u32(type);
        uart_puts(" failed ");
        uart_put_u32((u32)rc);
        uart_puts("\n");
    }
    return rc;
}

static void send_hello(void)
{
    u8 payload[8];

    put_u32le(&payload[0], 0); /* capabilities */
    payload[4] = (u8)joint_count();
    payload[5] = 0;
    payload[6] = 0;
    payload[7] = 0;
    (void)send_frame(WAN_TYPE_HELLO, 0, payload, sizeof(payload));
    hello_sent = 1;
    last_hello_tick = sched_ticks();
}

static void send_result(u32 intent_id, u8 state, u8 fault)
{
    u8 payload[12];

    put_u32le(&payload[0], intent_id);
    payload[4] = state;
    payload[5] = fault;
    payload[6] = 0;
    payload[7] = 0;
    put_u32le(&payload[8], sched_ticks());
    (void)send_frame(WAN_TYPE_RESULT, ++seq_out, payload, sizeof(payload));
}

static void send_status(void)
{
    struct joint_status js;
    u8 payload[68];
    u32 i;

    joint_status_get(&js);
    payload[0] = (u8)js.count;
    payload[1] = (u8)(js.bound != 0);
    payload[2] = 0;
    payload[3] = 0;
    for (i = 0; i < JOINT_MAX; i++) {
        put_u32le(&payload[4u + i * 4u], (u32)js.q[i]);
        put_u32le(&payload[36u + i * 4u], (u32)js.target[i]);
    }
    (void)send_frame(WAN_TYPE_STATUS, ++seq_out, payload, sizeof(payload));
}

static void send_heartbeat(void)
{
    u8 payload[8];

    payload[0] = registered;
    payload[1] = (u8)joint_count();
    payload[2] = 0;
    payload[3] = 0;
    put_u32le(&payload[4], sched_ticks());
    (void)send_frame(WAN_TYPE_HEARTBEAT, ++seq_out, payload, sizeof(payload));
}

static int submit_motion(u8 op, u32 id, geom_i32 value)
{
    struct goal goal;

    goal.id = id;
    goal.ttl_ms = 0;
    goal.flags = 0;
    goal.count = 1;
    goal.params[0].type = op == INTENT_OP_MOVE ? GOAL_PARAM_DISTANCE
                                               : GOAL_PARAM_ANGLE;
    goal.params[0].len = 4;
    goal.params[0].value = value;
    goal.kind = op == INTENT_OP_MOVE ? GOAL_KIND_MOVE : GOAL_KIND_TURN;
    return motion_submit(&goal);
}

static int dispatch_intent(const struct intent *in)
{
    const struct intent_arg *arg;

    switch (in->op) {
    case INTENT_OP_BIND:
        arg = intent_find(in, INTENT_ARG_JOINTS);
        if (arg == 0 || arg->len == 0)
            return -1;
        return joint_bind_wire(arg->data, arg->len);

    case INTENT_OP_JOINT:
        arg = intent_find(in, INTENT_ARG_TARGETS);
        if (arg == 0 || arg->len == 0)
            return -1;
        return joint_targets_wire(arg->data, arg->len);

    case INTENT_OP_MOVE:
        arg = intent_find(in, INTENT_ARG_DISTANCE);
        if (joint_bound()) {
            if (arg == 0)
                return -1;
            return joint_move(intent_arg_i32(arg, 0));
        }
        return submit_motion(INTENT_OP_MOVE, in->id,
                             intent_arg_i32(arg, 0));

    case INTENT_OP_TURN:
        arg = intent_find(in, INTENT_ARG_ANGLE);
        if (joint_bound()) {
            if (arg == 0)
                return -1;
            return joint_turn(intent_arg_i32(arg, 0));
        }
        return submit_motion(INTENT_OP_TURN, in->id,
                             intent_arg_i32(arg, 0));

    case INTENT_OP_STOP:
    case INTENT_OP_HOLD:
        joint_stop();
        motion_hold();
        return 0;

    case INTENT_OP_PING:
        return 0;

    default:
        return -2;
    }
}

static void handle_intent(const u8 *payload, u16 len, u32 seq)
{
    struct intent in;
    int result;

    if (intent_decode(payload, len, &in) != 0) {
        send_result(0, INTENT_RESULT_BAD_FRAME, 0);
        return;
    }
    if (last_intent_seq != 0 && seq <= last_intent_seq) {
        send_result(in.id, INTENT_RESULT_STALE, 0);
        return;
    }
    last_intent_seq = seq;

    result = dispatch_intent(&in);
    if (result == 0) {
        uart_puts("wan: intent ");
        uart_put_u32(in.id);
        uart_puts(" op ");
        uart_put_u32(in.op);
        uart_puts(" ok\n");
        send_result(in.id, INTENT_RESULT_ACCEPTED, 0);
        send_status();
    } else {
        uart_puts("wan: intent ");
        uart_put_u32(in.id);
        uart_puts(" op ");
        uart_put_u32(in.op);
        uart_puts(" rejected\n");
        send_result(in.id,
                    result == -2 ? INTENT_RESULT_UNSUPPORTED
                                 : INTENT_RESULT_REJECTED,
                    0);
    }
}

static void handle_packet(const u8 *packet, u16 len, u32 src_ip,
                          u16 src_port)
{
    u8 type;
    u32 device;
    u32 session;
    u32 seq;
    u16 payload_len;

    if (len < WAN_HEADER || packet[0] != WAN_MAGIC ||
        packet[1] != WAN_VERSION)
        return;
    type = packet[2];
    device = get_u32le(&packet[4]);
    session = get_u32le(&packet[8]);
    seq = get_u32le(&packet[12]);
    payload_len = (u16)get_u16le(&packet[18]);
    if (device != device_id || (u32)payload_len + WAN_HEADER != len)
        return;

    if (type == WAN_TYPE_HELLO_ACK) {
        if (payload_len < 4u)
            return;
        session_id = get_u32le(&packet[WAN_HEADER]);
        registered = 1;
        last_intent_seq = 0;
        server_ip = src_ip;
        server_port = src_port;
        uart_puts("wan: registered session ");
        uart_put_hex(session_id);
        uart_puts("\n");
        send_status();
        return;
    }

    if (!registered || session != session_id)
        return;

    if (type == WAN_TYPE_INTENT) {
        handle_intent(&packet[WAN_HEADER], payload_len, seq);
    } else if (type == WAN_TYPE_PING) {
        (void)send_frame(WAN_TYPE_PONG, ++seq_out, 0, 0);
    }
}

void wan_init(void)
{
    u8 mac[6];
    u32 i;

    device_id = 2166136261u;
    net_mac(mac);
    for (i = 0; i < 6u; i++) {
        device_id ^= mac[i];
        device_id *= 16777619u;
    }
    if (device_id == 0)
        device_id = 1;

    session_id = 0;
    server_ip = AEVUM_WAN_SERVER_IP;
    server_port = AEVUM_WAN_SERVER_PORT;
    seq_out = 0;
    last_intent_seq = 0;
    last_hello_tick = 0;
    last_status_tick = 0;
    last_heartbeat_tick = 0;
    registered = 0;
    hello_sent = 0;

    uart_puts("wan: device ");
    uart_put_hex(device_id);
    uart_puts(" server ");
    uart_put_hex(server_ip);
    uart_puts(":");
    uart_put_u32(server_port);
    uart_puts("\n");
}

void wan_poll(void)
{
    u32 now = sched_ticks();
    u32 src_ip;
    u16 src_port;
    u32 len;

    if (!registered && (!hello_sent || now - last_hello_tick >= WAN_HELLO_PERIOD))
        send_hello();

    while (net_udp_recv_port(rx_frame, sizeof(rx_frame), &len, &src_ip,
                             &src_port, WAN_PORT)) {
        handle_packet(rx_frame, (u16)len, src_ip, src_port);
    }

    if (!registered)
        return;

    if (now - last_status_tick >= WAN_STATUS_PERIOD) {
        last_status_tick = now;
        send_status();
    }
    if (now - last_heartbeat_tick >= WAN_HEARTBEAT_PERIOD) {
        last_heartbeat_tick = now;
        send_heartbeat();
    }
}

int wan_is_registered(void)
{
    return registered != 0;
}

u32 wan_device_id(void)
{
    return device_id;
}

u32 wan_session(void)
{
    return session_id;
}

u32 wan_server_ip(void)
{
    return server_ip;
}

u16 wan_server_port(void)
{
    return server_port;
}
