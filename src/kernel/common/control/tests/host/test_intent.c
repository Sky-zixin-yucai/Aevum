#include <stdio.h>
#include <string.h>

#include "intent.h"
#include "joint.h"

#define FXONE 65536
#define CHECK(cond) do { \
    if (!(cond)) { \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        return 1; \
    } \
} while (0)

static void put32(unsigned char *p, int value)
{
    unsigned int v = (unsigned int)value;

    p[0] = (unsigned char)(v & 0xffu);
    p[1] = (unsigned char)((v >> 8) & 0xffu);
    p[2] = (unsigned char)((v >> 16) & 0xffu);
    p[3] = (unsigned char)((v >> 24) & 0xffu);
}

static unsigned int pack_joint(unsigned char *p, unsigned char id,
                               int home, int min, int max, int forward,
                               int turn)
{
    p[0] = id;
    p[1] = JOINT_AXIS_ROTARY;
    p[2] = 0;
    p[3] = 0;
    put32(&p[4], home);
    put32(&p[8], min);
    put32(&p[12], max);
    put32(&p[16], forward);
    put32(&p[20], turn);
    return JOINT_DESC_WIRE;
}

static int test_intent_codec(void)
{
    unsigned char bind_blob[2u + 2u * JOINT_DESC_WIRE];
    unsigned char wire[INTENT_MAX_WIRE];
    struct intent out;
    struct intent in;
    struct intent_arg bind_arg;
    geom_u32 wire_len = 0;
    geom_u32 offset = 2u;

    bind_blob[0] = 2;
    bind_blob[1] = 0;
    offset += pack_joint(&bind_blob[offset], 0, 0, -FXONE, FXONE,
                         FXONE, FXONE / 2);
    offset += pack_joint(&bind_blob[offset], 1, 0, -FXONE, FXONE,
                         FXONE / 2, FXONE / 2);
    CHECK(offset == sizeof(bind_blob));

    bind_arg.type = INTENT_ARG_JOINTS;
    bind_arg.len = (unsigned short)sizeof(bind_blob);
    bind_arg.data = bind_blob;
    in.op = INTENT_OP_BIND;
    in.flags = 0;
    in.id = 7;
    in.ttl_ms = 500;
    in.argc = 1;
    in.args[0] = bind_arg;

    CHECK(intent_encode(&in, wire, sizeof(wire), &wire_len) == 0);
    CHECK(wire_len == 12u + 3u + sizeof(bind_blob));
    CHECK(intent_decode(wire, wire_len, &out) == 0);
    CHECK(out.op == INTENT_OP_BIND);
    CHECK(out.id == 7);
    CHECK(out.ttl_ms == 500);
    CHECK(out.argc == 1);
    CHECK(out.args[0].type == INTENT_ARG_JOINTS);
    CHECK(out.args[0].len == sizeof(bind_blob));

    CHECK(joint_bind_wire(out.args[0].data, out.args[0].len) == 0);
    CHECK(joint_bound() == 1);
    CHECK(joint_count() == 2);
    return 0;
}

static int test_joint_move_and_clamp(void)
{
    struct joint_status st;

    CHECK(joint_move(FXONE) == 0);
    joint_status_get(&st);
    CHECK(st.target[0] == FXONE);
    CHECK(st.target[1] == FXONE / 2);

    CHECK(joint_move(FXONE) == 0);
    joint_status_get(&st);
    CHECK(st.target[0] == FXONE); /* clamped */
    CHECK(st.target[1] == FXONE);

    CHECK(joint_turn(FXONE / 2) == 0);
    joint_status_get(&st);
    CHECK(st.target[0] == FXONE);
    CHECK(st.target[1] == FXONE);

    {
        geom_i32 targets[2] = { -FXONE * 2, FXONE * 3 };

        CHECK(joint_set_targets(targets, 2) == 0);
        joint_status_get(&st);
        CHECK(st.target[0] == -FXONE);
        CHECK(st.target[1] == FXONE);
    }

    for (int i = 0; i < 100; i++)
        joint_tick();
    joint_status_get(&st);
    CHECK(st.q[0] == st.target[0]);
    CHECK(st.q[1] == st.target[1]);

    joint_stop();
    joint_status_get(&st);
    CHECK(st.target[0] == st.q[0]);
    CHECK(st.target[1] == st.q[1]);
    return 0;
}

static int test_bad_frames(void)
{
    unsigned char wire[INTENT_MAX_WIRE];
    struct intent in;
    struct intent out;

    memset(&in, 0, sizeof(in));
    in.op = INTENT_OP_MOVE;
    in.id = 1;
    in.argc = 1;
    in.args[0].type = INTENT_ARG_DISTANCE;
    in.args[0].len = 4;
    in.args[0].data = (const unsigned char *)"\x00\x00\x01\x00";
    CHECK(intent_encode(&in, wire, sizeof(wire), &(geom_u32){0}) == 0);
    CHECK(intent_decode(wire, 12, &out) != 0);
    CHECK(intent_decode(wire, 12u + 3u, &out) != 0);
    CHECK(joint_targets_wire((const unsigned char *)"\x00", 1) != 0);
    return 0;
}

int main(void)
{
    if (test_intent_codec() != 0)
        return 1;
    if (test_joint_move_and_clamp() != 0)
        return 1;
    if (test_bad_frames() != 0)
        return 1;
    printf("test_intent: ok\n");
    return 0;
}
