#ifndef AEVUM_KERNEL_CAPABILITY_H
#define AEVUM_KERNEL_CAPABILITY_H

#include "kernel/types.h"

/*
 * 内核能力描述：只说明“当前内核能对外提供什么”，
 * 不描述具体主板、引脚、PWM 通道或车型。
 * 外部通过 CAPS 查询读取，后续能力扩展只追加位，不改变已有语义。
 */
#define AEVUM_CAP_VERSION 1u

#define AEVUM_CAP_GEOM_LINE (1u << 0)
#define AEVUM_CAP_GEOM_ARC  (1u << 1)

#define AEVUM_CAP_FLAG_PATH (1u << 0)
#define AEVUM_CAP_FLAG_BODY (1u << 1)
#define AEVUM_CAP_FLAG_RT   (1u << 2)
#define AEVUM_CAP_FLAG_ACK  (1u << 3)  /* 0x07 通用命令回执 */

/* 0x07 ACK 的 result 字段；只描述命令是否被接受，不含板级错误。 */
#define AEVUM_RESULT_OK          0
#define AEVUM_RESULT_REJECTED    1
#define AEVUM_RESULT_UNSUPPORTED 2

struct aevum_capability {
    u32 version;
    u32 geometry;   /* AEVUM_CAP_GEOM_* */
    u32 channels;   /* 已注册的通用执行器通道数；当前为 0 */
    u32 flags;      /* AEVUM_CAP_FLAG_* */
};

void capability_get(struct aevum_capability *out);

#endif
