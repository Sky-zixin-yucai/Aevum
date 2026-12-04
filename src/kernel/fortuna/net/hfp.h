#ifndef FORTUNA_NET_HFP_H
#define FORTUNA_NET_HFP_H

#include "types.h"

/*
 * Hands-Free Profile 的最小 AG 侧实现：L2CAP -> RFCOMM -> HFP SLC。
 * 只用于把内核事件以 RING/+CLIP 的形式送到已经连上的耳机。
 */
void hfp_reset(void);
void hfp_on_connected(u16 handle);
void hfp_on_disconnected(void);
void hfp_poll(void);
int hfp_ready(void);
int hfp_notify(const char *text);

#endif
