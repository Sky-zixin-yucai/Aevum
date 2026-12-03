#include "goal.h"

#define GOAL_STATUS_MAGIC 0x53u
#define GOAL_STATUS_VERSION 1u
#define GOAL_STATUS_WIRE 16u

static void put_u16le(unsigned char *p, unsigned int value)
{
    p[0] = (unsigned char)(value & 0xffu);
    p[1] = (unsigned char)((value >> 8) & 0xffu);
}

static void put_u32le(unsigned char *p, geom_u32 value)
{
    p[0] = (unsigned char)(value & 0xffu);
    p[1] = (unsigned char)((value >> 8) & 0xffu);
    p[2] = (unsigned char)((value >> 16) & 0xffu);
    p[3] = (unsigned char)((value >> 24) & 0xffu);
}

static unsigned int get_u16le(const unsigned char *p)
{
    return (unsigned int)p[0] | ((unsigned int)p[1] << 8);
}

static geom_u32 get_u32le(const unsigned char *p)
{
    return (geom_u32)p[0] | ((geom_u32)p[1] << 8) |
           ((geom_u32)p[2] << 16) | ((geom_u32)p[3] << 24);
}

static geom_i32 get_value(const unsigned char *p, unsigned char len)
{
    geom_u32 value = 0;
    unsigned char i;

    for (i = 0; i < len; i++)
        value |= (geom_u32)p[i] << (i * 8u);

    if (len == 1u && (value & 0x80u) != 0u)
        value |= 0xffffff00u;
    else if (len == 2u && (value & 0x8000u) != 0u)
        value |= 0xffff0000u;

    return (geom_i32)value;
}

int goal_decode(const unsigned char *buf, geom_u32 len, struct goal *out)
{
    geom_u32 offset;
    unsigned char count;
    unsigned char i;

    if (buf == 0 || out == 0 || len < 12u)
        return -1;
    if (buf[0] != GOAL_MAGIC || buf[1] != GOAL_VERSION)
        return -1;

    count = buf[10];
    if (count > GOAL_MAX_PARAMS)
        return -1;

    out->flags = buf[2];
    out->kind = buf[3];
    out->id = get_u32le(&buf[4]);
    out->ttl_ms = (unsigned short)get_u16le(&buf[8]);
    out->count = count;

    offset = 12u;
    for (i = 0; i < count; i++) {
        unsigned char type;
        unsigned char plen;

        if (offset + 2u > len)
            return -1;
        type = buf[offset];
        plen = buf[offset + 1u];
        offset += 2u;
        if (plen != 1u && plen != 2u && plen != 4u)
            return -1;
        if (offset + plen > len)
            return -1;
        out->params[i].type = type;
        out->params[i].len = plen;
        out->params[i].value = get_value(&buf[offset], plen);
        offset += plen;
    }

    return 0;
}

int goal_encode(const struct goal *goal, unsigned char *buf, geom_u32 cap,
                geom_u32 *out_len)
{
    geom_u32 offset = 12u;
    unsigned char i;

    if (goal == 0 || buf == 0 || out_len == 0)
        return -1;
    if (goal->count > GOAL_MAX_PARAMS)
        return -1;
    if (cap < 12u + (geom_u32)goal->count * 6u)
        return -1;

    buf[0] = GOAL_MAGIC;
    buf[1] = GOAL_VERSION;
    buf[2] = goal->flags;
    buf[3] = goal->kind;
    put_u32le(&buf[4], goal->id);
    put_u16le(&buf[8], goal->ttl_ms);
    buf[10] = goal->count;
    buf[11] = 0;

    for (i = 0; i < goal->count; i++) {
        buf[offset++] = goal->params[i].type;
        buf[offset++] = 4u;
        put_u32le(&buf[offset], (geom_u32)goal->params[i].value);
        offset += 4u;
    }

    *out_len = offset;
    return 0;
}

geom_i32 goal_param_i32(const struct goal *goal, unsigned char type,
                        geom_i32 fallback)
{
    unsigned char i;

    if (goal == 0)
        return fallback;
    for (i = 0; i < goal->count; i++) {
        if (goal->params[i].type == type)
            return goal->params[i].value;
    }
    return fallback;
}

int goal_status_decode(const unsigned char *buf, geom_u32 len,
                       struct goal_status *out)
{
    if (buf == 0 || out == 0 || len < GOAL_STATUS_WIRE)
        return -1;
    if (buf[0] != GOAL_STATUS_MAGIC || buf[1] != GOAL_STATUS_VERSION)
        return -1;

    out->state = buf[2];
    out->kind = buf[3];
    out->id = get_u32le(&buf[4]);
    out->fault = buf[8];
    out->reserved = buf[9];
    out->tick = get_u32le(&buf[10]);
    return 0;
}

int goal_status_encode(const struct goal_status *status, unsigned char *buf,
                       geom_u32 cap, geom_u32 *out_len)
{
    if (status == 0 || buf == 0 || out_len == 0 || cap < GOAL_STATUS_WIRE)
        return -1;

    buf[0] = GOAL_STATUS_MAGIC;
    buf[1] = GOAL_STATUS_VERSION;
    buf[2] = status->state;
    buf[3] = status->kind;
    put_u32le(&buf[4], status->id);
    buf[8] = status->fault;
    buf[9] = status->reserved;
    put_u32le(&buf[10], status->tick);
    buf[14] = 0;
    buf[15] = 0;
    *out_len = GOAL_STATUS_WIRE;
    return 0;
}
