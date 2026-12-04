/*
 * 内核事件通知：把一条短文本发到宿主侧 UDP 端口，由宿主脚本播提示音。
 * 只在内核网络已初始化时发送，否则返回 -1，不阻塞调用方。
 */

#include "net.h"

#define NOTIFY_MAX 64u
#define NOTIFY_PREFIX "FORTUNA "

int net_notify(const char *text, u32 len)
{
    u8 buf[NOTIFY_MAX];
    u32 n = 0;

    if (!net_ready())
        return -1;
    for (u32 i = 0; NOTIFY_PREFIX[i] != '\0' && n < NOTIFY_MAX; i++)
        buf[n++] = (u8)NOTIFY_PREFIX[i];
    if (text != 0) {
        for (u32 i = 0; i < len && n < NOTIFY_MAX; i++)
            buf[n++] = (u8)text[i];
    }
    return net_udp_send(net_gateway_ip(), NET_NOTIFY_PORT, 5559u, buf, n);
}
