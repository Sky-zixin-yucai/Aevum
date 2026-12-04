#include "net.h"

#include "drivers/virtio_net.h"

#define ETH_HDR 14u
#define ETH_TYPE_IP 0x0800u
#define ETH_TYPE_ARP 0x0806u
#define IP_PROTO_UDP 17u

#define ARP_ENTRIES 8u
#define UDP_QUEUE 4u
#define UDP_MAX 1024u

struct arp_entry {
    u32 ip;
    u8 mac[6];
    u8 valid;
};

struct udp_slot {
    u32 src_ip;
    u16 src_port;
    u16 dst_port;
    u16 len;
    u8 data[UDP_MAX];
};

static u32 local_ip = AEVUM_NET_IP;
static u32 gateway_ip = AEVUM_NET_GATEWAY;
static u32 netmask = AEVUM_NET_MASK;
static u8 local_mac[6];
static u8 net_up;

static struct arp_entry arp_table[ARP_ENTRIES];
static struct udp_slot udp_queue[UDP_QUEUE];
static u8 udp_head;
static u8 udp_tail;
static u8 udp_count;

static u8 rx_frame[VIRTIO_NET_FRAME_MAX];
static u8 tx_frame[VIRTIO_NET_FRAME_MAX];
static u8 udp_buffer[UDP_MAX];
static u32 ip_ident;

static u16 get_be16(const u8 *p)
{
    return (u16)(((u16)p[0] << 8) | (u16)p[1]);
}

static u32 get_be32(const u8 *p)
{
    return ((u32)p[0] << 24) | ((u32)p[1] << 16) |
           ((u32)p[2] << 8) | (u32)p[3];
}

static void put_be16(u8 *p, u16 value)
{
    p[0] = (u8)(value >> 8);
    p[1] = (u8)(value & 0xffu);
}

static void put_be32(u8 *p, u32 value)
{
    p[0] = (u8)(value >> 24);
    p[1] = (u8)(value >> 16);
    p[2] = (u8)(value >> 8);
    p[3] = (u8)(value & 0xffu);
}

static void copy_bytes(u8 *dst, const u8 *src, u32 len)
{
    u32 i;

    for (i = 0; i < len; i++)
        dst[i] = src[i];
}

static void zero_bytes(u8 *dst, u32 len)
{
    u32 i;

    for (i = 0; i < len; i++)
        dst[i] = 0;
}

static u32 checksum_sum(const u8 *data, u32 len, u32 sum)
{
    u32 i;

    for (i = 0; i + 1u < len; i += 2u)
        sum += ((u32)data[i] << 8) | (u32)data[i + 1u];
    if ((len & 1u) != 0u)
        sum += (u32)data[len - 1u] << 8;
    while ((sum >> 16) != 0u)
        sum = (sum & 0xffffu) + (sum >> 16);
    return sum;
}

static u16 checksum_fold(u32 sum)
{
    while ((sum >> 16) != 0u)
        sum = (sum & 0xffffu) + (sum >> 16);
    return (u16)(~sum & 0xffffu);
}

static struct arp_entry *arp_lookup(u32 ip)
{
    u32 i;

    for (i = 0; i < ARP_ENTRIES; i++) {
        if (arp_table[i].valid && arp_table[i].ip == ip)
            return &arp_table[i];
    }
    return 0;
}

static void arp_learn(u32 ip, const u8 *mac)
{
    struct arp_entry *entry = arp_lookup(ip);
    u32 i;

    if (entry == 0) {
        for (i = 0; i < ARP_ENTRIES; i++) {
            if (!arp_table[i].valid) {
                entry = &arp_table[i];
                break;
            }
        }
        if (entry == 0)
            entry = &arp_table[0];
    }
    entry->ip = ip;
    copy_bytes(entry->mac, mac, 6);
    entry->valid = 1;
}

static int arp_send(u16 operation, const u8 *dst_mac, u32 target_ip)
{
    u8 *frame = tx_frame;
    u8 *arp = frame + ETH_HDR;
    u32 i;

    for (i = 0; i < 6u; i++) {
        frame[i] = dst_mac[i];
        frame[6u + i] = local_mac[i];
        arp[8u + i] = local_mac[i];
        arp[18u + i] = 0;
    }
    put_be16(frame + 12, ETH_TYPE_ARP);
    put_be16(arp + 0, 1);          /* Ethernet */
    put_be16(arp + 2, ETH_TYPE_IP);
    arp[4] = 6;
    arp[5] = 4;
    put_be16(arp + 6, operation);
    put_be32(arp + 14, local_ip);
    put_be32(arp + 24, target_ip);
    return virtio_net_send(frame, ETH_HDR + 28u);
}

static void arp_request(u32 ip)
{
    static const u8 broadcast[6] = {
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff
    };

    (void)arp_send(1, broadcast, ip);
}

static void arp_handle(const u8 *frame, u32 len)
{
    const u8 *arp;
    u16 operation;
    u32 sender_ip;
    u32 target_ip;

    if (len < ETH_HDR + 28u)
        return;
    arp = frame + ETH_HDR;
    if (get_be16(arp) != 1u || get_be16(arp + 2) != ETH_TYPE_IP)
        return;
    if (arp[4] != 6u || arp[5] != 4u)
        return;

    operation = get_be16(arp + 6);
    sender_ip = get_be32(arp + 14);
    target_ip = get_be32(arp + 24);
    arp_learn(sender_ip, arp + 8);

    if (operation == 1u && target_ip == local_ip)
        (void)arp_send(2, arp + 8, sender_ip);
}

static int ip_send(u32 dst_ip, u8 protocol, const u8 *payload, u32 len)
{
    u8 *frame = tx_frame;
    u8 *ip = frame + ETH_HDR;
    u32 next_hop;
    struct arp_entry *entry;

    if (len + 20u + ETH_HDR > VIRTIO_NET_FRAME_MAX)
        return -1;

    next_hop = ((dst_ip & netmask) == (local_ip & netmask)) ? dst_ip
                                                            : gateway_ip;
    entry = arp_lookup(next_hop);
    if (entry == 0) {
        arp_request(next_hop);
        return -2;
    }

    copy_bytes(frame, entry->mac, 6);
    copy_bytes(frame + 6, local_mac, 6);
    put_be16(frame + 12, ETH_TYPE_IP);

    zero_bytes(ip, 20);
    ip[0] = 0x45;
    put_be16(ip + 2, (u16)(20u + len));
    ip_ident++;
    put_be16(ip + 4, (u16)ip_ident);
    ip[8] = 64;
    ip[9] = protocol;
    put_be32(ip + 12, local_ip);
    put_be32(ip + 16, dst_ip);
    put_be16(ip + 10, checksum_fold(checksum_sum(ip, 20, 0)));
    copy_bytes(ip + 20, payload, len);

    return virtio_net_send(frame, ETH_HDR + 20u + len);
}

static void udp_push(u32 src_ip, u16 src_port, u16 dst_port, const u8 *data,
                     u32 len)
{
    struct udp_slot *slot;

    if (len > UDP_MAX || udp_count >= UDP_QUEUE)
        return;

    slot = &udp_queue[udp_tail];
    slot->src_ip = src_ip;
    slot->src_port = src_port;
    slot->dst_port = dst_port;
    slot->len = (u16)len;
    copy_bytes(slot->data, data, len);
    udp_tail = (u8)((udp_tail + 1u) % UDP_QUEUE);
    udp_count++;
}

static void ip_handle(const u8 *frame, u32 len)
{
    const u8 *ip = frame + ETH_HDR;
    const u8 *udp;
    u32 ihl;
    u32 total;
    u32 src_ip;
    u32 dst_ip;
    u16 dst_port;
    u16 udp_len;

    if (len < ETH_HDR + 20u)
        return;
    if ((ip[0] >> 4) != 4u)
        return;

    ihl = (u32)(ip[0] & 0x0fu) * 4u;
    if (ihl < 20u || len < ETH_HDR + ihl)
        return;
    total = get_be16(ip + 2);
    if (total < ihl || ETH_HDR + total > len)
        return;
    if (checksum_fold(checksum_sum(ip, ihl, 0)) != 0u)
        return;

    src_ip = get_be32(ip + 12);
    dst_ip = get_be32(ip + 16);
    if (dst_ip != local_ip)
        return;

    arp_learn(src_ip, frame + 6);

    if (ip[9] != IP_PROTO_UDP || total < ihl + 8u)
        return;

    udp = ip + ihl;
    dst_port = get_be16(udp + 2);
    if (dst_port != NET_CONTROL_PORT && dst_port != NET_WAN_PORT)
        return;
    udp_len = get_be16(udp + 4);
    if (udp_len < 8u || ihl + udp_len > total)
        return;

    udp_push(src_ip, get_be16(udp), dst_port, udp + 8u,
             (u32)udp_len - 8u);
}

int net_init(void)
{
    u32 i;
    int result = virtio_net_init();

    if (result != 0)
        return result;

    virtio_net_mac(local_mac);
    for (i = 0; i < ARP_ENTRIES; i++)
        arp_table[i].valid = 0;
    udp_head = 0;
    udp_tail = 0;
    udp_count = 0;
    ip_ident = 1;

    arp_request(gateway_ip);
    net_up = 1;
    return 0;
}

int net_ready(void)
{
    return net_up;
}

void net_poll(void)
{
    u32 frame_len;
    u32 i;
    u16 type;

    for (i = 0; i < 8u; i++) {
        int result = virtio_net_recv(rx_frame, sizeof(rx_frame), &frame_len);

        if (result <= 0)
            break;
        if (frame_len < ETH_HDR)
            continue;
        type = get_be16(rx_frame + 12);
        if (type == ETH_TYPE_ARP)
            arp_handle(rx_frame, frame_len);
        else if (type == ETH_TYPE_IP)
            ip_handle(rx_frame, frame_len);
    }
}

int net_udp_send(u32 dst_ip, u16 dst_port, u16 src_port, const void *data,
                 u32 len)
{
    u8 *udp = udp_buffer;

    if (data == 0 || len + 8u > UDP_MAX)
        return -1;

    put_be16(udp + 0, src_port);
    put_be16(udp + 2, dst_port);
    put_be16(udp + 4, (u16)(len + 8u));
    put_be16(udp + 6, 0);
    copy_bytes(udp + 8, (const u8 *)data, len);

    return ip_send(dst_ip, IP_PROTO_UDP, udp, len + 8u);
}

int net_udp_recv_port(u8 *buf, u32 cap, u32 *out_len, u32 *src_ip,
                      u16 *src_port, u16 dst_port)
{
    struct udp_slot *slot;
    u32 len;

    if (buf == 0 || out_len == 0 || udp_count == 0)
        return 0;

    slot = &udp_queue[udp_head];
    if (slot->dst_port != dst_port)
        return 0;

    len = slot->len;
    if (len > cap)
        len = cap;
    copy_bytes(buf, slot->data, len);
    *out_len = len;
    if (src_ip != 0)
        *src_ip = slot->src_ip;
    if (src_port != 0)
        *src_port = slot->src_port;
    udp_head = (u8)((udp_head + 1u) % UDP_QUEUE);
    udp_count--;
    return 1;
}

int net_udp_recv(u8 *buf, u32 cap, u32 *out_len, u32 *src_ip, u16 *src_port)
{
    return net_udp_recv_port(buf, cap, out_len, src_ip, src_port,
                             NET_CONTROL_PORT);
}

u32 net_local_ip(void)
{
    return local_ip;
}

u32 net_gateway_ip(void)
{
    return gateway_ip;
}

void net_mac(u8 mac[6])
{
    u32 i;

    if (mac == 0)
        return;
    for (i = 0; i < 6u; i++)
        mac[i] = local_mac[i];
}
