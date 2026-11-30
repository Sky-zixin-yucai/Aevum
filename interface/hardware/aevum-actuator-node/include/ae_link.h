#ifndef AE_LINK_H
#define AE_LINK_H

#include <stdint.h>

#define AE_FRAME_MAX_VALUES 34
#define AE_LINK_BUF 160

struct ae_frame {
    uint8_t type;
    uint8_t count;
    int32_t value[AE_FRAME_MAX_VALUES];
};

struct ae_link {
    uint8_t buf[AE_LINK_BUF];
    uint16_t len;
    uint32_t frames;
    uint32_t crc_errors;
};

void ae_link_init(struct ae_link *link);

/*
 * 喂一个字节：1 得到完整帧，0 继续等，-1 坏帧/超长。
 * 帧格式：A5 5A TYPE COUNT [COUNT * i32 LE] XOR。
 */
int ae_link_feed(struct ae_link *link, uint8_t byte, struct ae_frame *out);

int ae_link_build_frame(uint8_t type, const int32_t *value, uint8_t count,
                        uint8_t *out, int cap);

#endif
