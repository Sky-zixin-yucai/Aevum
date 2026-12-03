#ifndef FORTUNA_VIRTIO_NET_H
#define FORTUNA_VIRTIO_NET_H

#include "types.h"

#define VIRTIO_NET_FRAME_MAX 2048u

int virtio_net_init(void);
int virtio_net_send(const void *frame, u32 len);
int virtio_net_recv(void *frame, u32 cap, u32 *out_len);
u32 virtio_net_base(void);
u32 virtio_net_version(void);
void virtio_net_mac(u8 mac[6]);

#endif
