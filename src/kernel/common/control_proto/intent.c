#include "intent.h"

#define INTENT_HEADER 12u

static unsigned int get_u16le(const unsigned char *p)
{
    return (unsigned int)p[0] | ((unsigned int)p[1] << 8);
}

static geom_u32 get_u32le(const unsigned char *p)
{
    return (geom_u32)p[0] | ((geom_u32)p[1] << 8) |
           ((geom_u32)p[2] << 16) | ((geom_u32)p[3] << 24);
}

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

int intent_decode(const unsigned char *buf, geom_u32 len, struct intent *out)
{
    geom_u32 offset = INTENT_HEADER;
    unsigned char argc;
    unsigned char i;

    if (buf == 0 || out == 0 || len < INTENT_HEADER)
        return -1;
    if (buf[0] != INTENT_MAGIC || buf[1] != INTENT_VERSION)
        return -2;

    argc = buf[10];
    if (argc > INTENT_MAX_ARGS)
        return -3;

    out->op = buf[2];
    out->flags = buf[3];
    out->id = get_u32le(&buf[4]);
    out->ttl_ms = (unsigned short)get_u16le(&buf[8]);
    out->argc = argc;

    for (i = 0; i < argc; i++) {
        unsigned int arg_len;

        if (offset + 3u > len)
            return -4;
        out->args[i].type = buf[offset];
        arg_len = get_u16le(&buf[offset + 1u]);
        offset += 3u;
        if (arg_len > INTENT_ARG_MAX || offset + arg_len > len)
            return -5;
        out->args[i].len = (unsigned short)arg_len;
        out->args[i].data = &buf[offset];
        offset += arg_len;
    }

    return 0;
}

int intent_encode(const struct intent *intent, unsigned char *buf,
                  geom_u32 cap, geom_u32 *out_len)
{
    geom_u32 offset = INTENT_HEADER;
    unsigned char i;

    if (intent == 0 || buf == 0 || out_len == 0)
        return -1;
    if (intent->argc > INTENT_MAX_ARGS || cap < INTENT_HEADER)
        return -1;

    buf[0] = INTENT_MAGIC;
    buf[1] = INTENT_VERSION;
    buf[2] = intent->op;
    buf[3] = intent->flags;
    put_u32le(&buf[4], intent->id);
    put_u16le(&buf[8], intent->ttl_ms);
    buf[10] = intent->argc;
    buf[11] = 0;

    for (i = 0; i < intent->argc; i++) {
        const struct intent_arg *arg = &intent->args[i];

        if (arg->len > INTENT_ARG_MAX ||
            offset + 3u + (geom_u32)arg->len > cap)
            return -1;
        buf[offset] = arg->type;
        put_u16le(&buf[offset + 1u], arg->len);
        offset += 3u;
        if (arg->len != 0) {
            if (arg->data == 0)
                return -1;
            for (geom_u32 j = 0; j < arg->len; j++)
                buf[offset + j] = arg->data[j];
        }
        offset += (geom_u32)arg->len;
    }

    *out_len = offset;
    return 0;
}

const struct intent_arg *intent_find(const struct intent *intent,
                                     unsigned char type)
{
    unsigned char i;

    if (intent == 0)
        return 0;
    for (i = 0; i < intent->argc; i++) {
        if (intent->args[i].type == type)
            return &intent->args[i];
    }
    return 0;
}

geom_i32 intent_arg_i32(const struct intent_arg *arg, geom_i32 fallback)
{
    geom_u32 value;

    if (arg == 0 || arg->len < 4u)
        return fallback;
    value = get_u32le(arg->data);
    return (geom_i32)value;
}
