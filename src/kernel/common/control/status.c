#include "status.h"

#define STATUS_SYNC0 0xA5u
#define STATUS_SYNC1 0x5Au
#define STATUS_HDR 4u

int status_path_encode(const geom_i32 *values, unsigned int count,
                       unsigned char *buf, geom_u32 cap, geom_u32 *out_len)
{
    geom_u32 total;
    geom_u32 i;
    unsigned char crc = 0;

    if (values == 0 || buf == 0 || out_len == 0 || count == 0)
        return -1;
    total = STATUS_HDR + (geom_u32)count * 4u;
    if (cap < total + 1u)
        return -1;

    buf[0] = STATUS_SYNC0;
    buf[1] = STATUS_SYNC1;
    buf[2] = STATUS_PATH_TYPE;
    buf[3] = (unsigned char)count;
    for (i = 0; i < count; i++) {
        geom_u32 value = (geom_u32)values[i];

        buf[STATUS_HDR + i * 4u + 0u] = (unsigned char)(value & 0xffu);
        buf[STATUS_HDR + i * 4u + 1u] =
            (unsigned char)((value >> 8) & 0xffu);
        buf[STATUS_HDR + i * 4u + 2u] =
            (unsigned char)((value >> 16) & 0xffu);
        buf[STATUS_HDR + i * 4u + 3u] =
            (unsigned char)((value >> 24) & 0xffu);
    }
    for (i = 0; i < total; i++)
        crc ^= buf[i];
    buf[total] = crc;
    *out_len = total + 1u;
    return 0;
}
