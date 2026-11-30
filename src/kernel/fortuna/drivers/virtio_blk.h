#ifndef FORTUNA_VIRTIO_BLK_H
#define FORTUNA_VIRTIO_BLK_H

#include "types.h"

int virtio_blk_init(void);
int virtio_blk_read(u32 sector, void *buf);
int virtio_blk_write(u32 sector, const void *buf);
u64 virtio_blk_capacity(void);
u32 virtio_blk_base(void);
u32 virtio_blk_version(void);

#endif
