#ifndef FORTUNA_NET_H
#define FORTUNA_NET_H

#include "types.h"

#define NET_CONTROL_PORT 5556u
#define NET_WAN_PORT 5557u
#define NET_NOTIFY_PORT 5558u

#ifndef AEVUM_NET_IP
#define AEVUM_NET_IP 0x0a00020fu      /* 10.0.2.15, QEMU user network */
#endif
#ifndef AEVUM_NET_GATEWAY
#define AEVUM_NET_GATEWAY 0x0a000202u /* 10.0.2.2 */
#endif
#ifndef AEVUM_NET_MASK
#define AEVUM_NET_MASK 0xffffff00u    /* 255.255.255.0 */
#endif

int net_init(void);
void net_poll(void);
int net_ready(void);
int net_notify(const char *text, u32 len);
int net_udp_send(u32 dst_ip, u16 dst_port, u16 src_port, const void *data,
                 u32 len);
int net_udp_recv(u8 *buf, u32 cap, u32 *out_len, u32 *src_ip, u16 *src_port);
int net_udp_recv_port(u8 *buf, u32 cap, u32 *out_len, u32 *src_ip,
                      u16 *src_port, u16 dst_port);
u32 net_local_ip(void);
u32 net_gateway_ip(void);
void net_mac(u8 mac[6]);

#endif
