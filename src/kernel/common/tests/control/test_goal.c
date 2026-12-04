#include <stdio.h>
#include <string.h>

#include "goal.h"

static int failures;

static void check(int cond, const char *what)
{
    if (!cond) {
        printf("FAIL: %s\n", what);
        failures++;
    } else {
        printf("ok:   %s\n", what);
    }
}

static void test_goal_roundtrip(void)
{
    struct goal in;
    struct goal out;
    unsigned char wire[GOAL_MAX_WIRE];
    geom_u32 len = 0;

    memset(&in, 0, sizeof(in));
    in.id = 42;
    in.ttl_ms = 500;
    in.kind = GOAL_KIND_MOVE;
    in.flags = GOAL_FLAG_NONE;
    in.count = 1;
    in.params[0].type = GOAL_PARAM_DISTANCE;
    in.params[0].len = 4;
    in.params[0].value = 65536;

    check(goal_encode(&in, wire, sizeof(wire), &len) == 0, "encode move");
    check(len == 18, "move frame is 18 bytes");
    check(wire[0] == GOAL_MAGIC && wire[1] == GOAL_VERSION, "header magic");
    check(goal_decode(wire, len, &out) == 0, "decode move");
    check(out.id == 42 && out.kind == GOAL_KIND_MOVE && out.ttl_ms == 500,
          "move header roundtrip");
    check(out.count == 1 && out.params[0].type == GOAL_PARAM_DISTANCE,
          "move param roundtrip");
    check(goal_param_i32(&out, GOAL_PARAM_DISTANCE, 0) == 65536,
          "move distance value");
}

static void test_goal_short_values(void)
{
    unsigned char wire[GOAL_MAX_WIRE] = {
        GOAL_MAGIC, GOAL_VERSION, GOAL_FLAG_APPEND, GOAL_KIND_TURN,
        7, 0, 0, 0, 200, 0, 1, 0,
        GOAL_PARAM_ANGLE, 2, 0x34, 0xf8
    };
    struct goal out;

    check(goal_decode(wire, sizeof(wire), &out) == 0, "decode short tlv");
    check(out.flags == GOAL_FLAG_APPEND, "append flag preserved");
    check(out.params[0].len == 2, "two-byte tlv length");
    check(goal_param_i32(&out, GOAL_PARAM_ANGLE, 0) == -1996,
          "two-byte signed tlv");
}

static void test_goal_rejects(void)
{
    unsigned char wire[16] = {
        GOAL_MAGIC, GOAL_VERSION, 0, GOAL_KIND_MOVE,
        1, 0, 0, 0, 0, 0, 1, 0,
        GOAL_PARAM_DISTANCE, 4, 0, 0
    };
    struct goal out;

    check(goal_decode(wire, sizeof(wire), &out) != 0, "truncated tlv rejected");
    wire[0] = 'X';
    check(goal_decode(wire, sizeof(wire), &out) != 0, "bad magic rejected");
    wire[0] = GOAL_MAGIC;
    wire[10] = GOAL_MAX_PARAMS + 1u;
    check(goal_decode(wire, sizeof(wire), &out) != 0,
          "too many params rejected");
}

static void test_goal_status(void)
{
    struct goal_status in;
    struct goal_status out;
    unsigned char wire[16];
    geom_u32 len = 0;

    memset(&in, 0, sizeof(in));
    in.id = 9;
    in.state = GOAL_STATE_RUN;
    in.kind = GOAL_KIND_ORBIT;
    in.fault = GOAL_FAULT_NONE;
    in.tick = 1234;

    check(goal_status_encode(&in, wire, sizeof(wire), &len) == 0,
          "encode goal status");
    check(len == 16 && wire[0] == 0x53, "goal status wire");
    check(goal_status_decode(wire, len, &out) == 0, "decode goal status");
    check(out.id == 9 && out.state == GOAL_STATE_RUN &&
          out.kind == GOAL_KIND_ORBIT && out.tick == 1234,
          "goal status roundtrip");
}

int main(void)
{
    test_goal_roundtrip();
    test_goal_short_values();
    test_goal_rejects();
    test_goal_status();

    if (failures) {
        printf("%d failure(s)\n", failures);
        return 1;
    }
    printf("all shared goal tests passed\n");
    return 0;
}
