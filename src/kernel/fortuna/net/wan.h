#ifndef FORTUNA_WAN_H
#define FORTUNA_WAN_H

#include "types.h"

/*
 * WAN control channel.
 *
 * The device always initiates: HELLO -> HELLO_ACK, then periodic HEARTBEAT
 * and STATUS.  The server replies to the observed UDP source address, so the
 * same code works through NAT without an inbound port mapping.  INTENT
 * payloads are the common/control_proto/intent frame; the kernel executes them
 * directly.
 *
 *   W | version | type | flags | device_id u32 | session u32 | seq u32 |
 *   ttl_ms u16 | payload_len u16
 */
#define WAN_MAGIC 0x57u
#define WAN_VERSION 1u
#define WAN_PORT 5557u
#define WAN_HEADER 20u
#define WAN_MAX_WIRE 532u /* 20-byte header + 512-byte intent payload */

#define WAN_TYPE_HELLO     1u
#define WAN_TYPE_HELLO_ACK 2u
#define WAN_TYPE_INTENT    3u
#define WAN_TYPE_RESULT    4u
#define WAN_TYPE_STATUS    5u
#define WAN_TYPE_HEARTBEAT 6u
#define WAN_TYPE_PING      7u
#define WAN_TYPE_PONG      8u
#define WAN_TYPE_DISCOVER  9u  /* reserved for LAN inquiry */
#define WAN_TYPE_ANNOUNCE  10u /* reserved for LAN response */

#ifndef AEVUM_WAN_SERVER_IP
#define AEVUM_WAN_SERVER_IP 0x0a000202u /* 10.0.2.2: QEMU host gateway */
#endif
#ifndef AEVUM_WAN_SERVER_PORT
#define AEVUM_WAN_SERVER_PORT WAN_PORT
#endif

void wan_init(void);
void wan_poll(void);
int wan_is_registered(void);
u32 wan_device_id(void);
u32 wan_session(void);
u32 wan_server_ip(void);
u16 wan_server_port(void);

#endif
