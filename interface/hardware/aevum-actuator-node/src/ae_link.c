#include "ae_link.h"

#include <string.h>

void ae_link_init(struct ae_link *link)
{
    memset(link, 0, sizeof(*link));
}

static uint8_t frame_crc(const uint8_t *buf, uint16_t len)
{
    uint8_t crc = 0;
    uint16_t i;
    for (i = 0; i < len; i++) crc ^= buf[i];
    return crc;
}

int ae_link_feed(struct ae_link *link, uint8_t byte, struct ae_frame *out)
{
    uint16_t need;
    uint8_t count;
    uint8_t crc;
    int i;

    if (!link || !out) return -1;

    if (link->len == 0 && byte != 0xA5) return 0;
    if (link->len >= AE_LINK_BUF) {
        link->len = 0;
        return -1;
    }
    link->buf[link->len++] = byte;

    if (link->len == 2 && link->buf[1] != 0x5A) {
        link->len = 0;
        return -1;
    }
    if (link->len < 4) return 0;

    count = link->buf[3];
    if (count > AE_FRAME_MAX_VALUES) {
        link->len = 0;
        return -1;
    }
    need = (uint16_t)(4 + count * 4 + 1);
    if (link->len < need) return 0;

    crc = frame_crc(link->buf, (uint16_t)(need - 1));
    if (crc != link->buf[need - 1]) {
        link->len = 0;
        link->crc_errors++;
        return -1;
    }

    out->type = link->buf[2];
    out->count = count;
    for (i = 0; i < count; i++) {
        uint32_t v = (uint32_t)link->buf[4 + i * 4] |
                     ((uint32_t)link->buf[5 + i * 4] << 8) |
                     ((uint32_t)link->buf[6 + i * 4] << 16) |
                     ((uint32_t)link->buf[7 + i * 4] << 24);
        out->value[i] = (int32_t)v;
    }
    link->frames++;
    link->len = 0;
    return 1;
}

int ae_link_build_frame(uint8_t type, const int32_t *value, uint8_t count,
                        uint8_t *out, int cap)
{
    int need = 4 + (int)count * 4 + 1;
    int i;

    if (!out || cap < need || count > AE_FRAME_MAX_VALUES) return -1;
    out[0] = 0xA5;
    out[1] = 0x5A;
    out[2] = type;
    out[3] = count;
    for (i = 0; i < count; i++) {
        uint32_t v = (uint32_t)value[i];
        out[4 + i * 4 + 0] = (uint8_t)(v & 0xFF);
        out[4 + i * 4 + 1] = (uint8_t)((v >> 8) & 0xFF);
        out[4 + i * 4 + 2] = (uint8_t)((v >> 16) & 0xFF);
        out[4 + i * 4 + 3] = (uint8_t)((v >> 24) & 0xFF);
    }
    out[need - 1] = frame_crc(out, (uint16_t)(need - 1));
    return need;
}
