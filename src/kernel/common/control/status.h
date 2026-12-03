#ifndef AEVUM_COMMON_CONTROL_STATUS_H
#define AEVUM_COMMON_CONTROL_STATUS_H

#include "geom_types.h"

#define STATUS_PATH_TYPE 0x05u
#define STATUS_FRAME_MAX 96u

/*
 * Path status frame shared by UART and UDP:
 *   A5 5A 05 count + count*i32 LE + XOR
 * The renderer already consumes this exact frame, so the transport can
 * change without changing the page.
 */
int status_path_encode(const geom_i32 *values, unsigned int count,
                       unsigned char *buf, geom_u32 cap, geom_u32 *out_len);

#endif
