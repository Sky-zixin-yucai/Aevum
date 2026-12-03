#include "virtio_net.h"

#include "sbi.h"
#include "types.h"

#define VIRTIO_MMIO_BASE 0x10001000u
#define VIRTIO_MMIO_STRIDE 0x1000u
#define VIRTIO_MMIO_SLOTS 8u
#define VIRTIO_MAGIC 0x74726976u
#define VIRTIO_DEVICE_NET 1u

#define VIRTIO_OFF_MAGIC 0x000u
#define VIRTIO_OFF_VERSION 0x004u
#define VIRTIO_OFF_DEVICE_ID 0x008u
#define VIRTIO_OFF_DEVICE_FEATURES 0x010u
#define VIRTIO_OFF_DEVICE_FEATURES_SEL 0x014u
#define VIRTIO_OFF_DRIVER_FEATURES 0x020u
#define VIRTIO_OFF_DRIVER_FEATURES_SEL 0x024u
#define VIRTIO_OFF_GUEST_PAGE_SIZE 0x028u
#define VIRTIO_OFF_QUEUE_SEL 0x030u
#define VIRTIO_OFF_QUEUE_NUM_MAX 0x034u
#define VIRTIO_OFF_QUEUE_NUM 0x038u
#define VIRTIO_OFF_QUEUE_ALIGN 0x03cu
#define VIRTIO_OFF_QUEUE_PFN 0x040u
#define VIRTIO_OFF_QUEUE_READY 0x044u
#define VIRTIO_OFF_QUEUE_NOTIFY 0x050u
#define VIRTIO_OFF_INTERRUPT_STATUS 0x060u
#define VIRTIO_OFF_INTERRUPT_ACK 0x064u
#define VIRTIO_OFF_STATUS 0x070u
#define VIRTIO_OFF_QUEUE_DESC_LOW 0x080u
#define VIRTIO_OFF_QUEUE_DESC_HIGH 0x084u
#define VIRTIO_OFF_QUEUE_AVAIL_LOW 0x090u
#define VIRTIO_OFF_QUEUE_AVAIL_HIGH 0x094u
#define VIRTIO_OFF_QUEUE_USED_LOW 0x0a0u
#define VIRTIO_OFF_QUEUE_USED_HIGH 0x0a4u
#define VIRTIO_OFF_CONFIG 0x100u

#define VQ_NUM 8u
#define VQ_DESC_SIZE (VQ_NUM * 16u)
#define VQ_AVAIL_OFF VQ_DESC_SIZE
#define VQ_USED_OFF (VQ_AVAIL_OFF + 4u + VQ_NUM * 2u)
#define VQ_USED_LEGACY_OFF 4096u
#define VQ_MEM_SIZE 8192u

#define VRING_DESC_F_WRITE 2u

#define VIRTIO_STATUS_ACK 1u
#define VIRTIO_STATUS_DRIVER 2u
#define VIRTIO_STATUS_DRIVER_OK 4u
#define VIRTIO_STATUS_FEATURES_OK 8u
#define VIRTIO_STATUS_FAILED 0x80u

#define VIRTIO_NET_F_MAC (1u << 5)
#define VIRTIO_F_VERSION_1_HIGH 1u
#define VIRTIO_TIMEOUT_TICKS 2000000u

#define RX_BUFFERS 4u
#define RX_BUFFER_SIZE 2048u
#define VIRTIO_NET_HDR_SIZE 10u

static u32 dev_base;
static u32 dev_version;
static u8 dev_mac[6] = { 0x52, 0x54, 0x00, 0x12, 0x34, 0x56 };

static u8 rx_queue_mem[VQ_MEM_SIZE] __attribute__((aligned(4096)));
static u8 tx_queue_mem[VQ_MEM_SIZE] __attribute__((aligned(4096)));
static u8 rx_buffer[RX_BUFFERS][RX_BUFFER_SIZE] __attribute__((aligned(16)));
static u8 tx_buffer[VIRTIO_NET_FRAME_MAX + VIRTIO_NET_HDR_SIZE]
    __attribute__((aligned(16)));

static u16 rx_avail_seq;
static u16 rx_used_seq;
static u16 tx_avail_seq;
static u16 tx_used_seq;

static inline u32 mmio_read(u32 offset)
{
    return *(volatile u32 *)(dev_base + offset);
}

static inline void mmio_write(u32 offset, u32 value)
{
    *(volatile u32 *)(dev_base + offset) = value;
}

static int set_status(u32 status)
{
    mmio_write(VIRTIO_OFF_STATUS, status);
    return (mmio_read(VIRTIO_OFF_STATUS) & status) == status ? 0 : -1;
}

static int negotiate_features(void)
{
    u32 low;
    u32 high;

    mmio_write(VIRTIO_OFF_DEVICE_FEATURES_SEL, 0);
    low = mmio_read(VIRTIO_OFF_DEVICE_FEATURES);
    mmio_write(VIRTIO_OFF_DEVICE_FEATURES_SEL, 1);
    high = mmio_read(VIRTIO_OFF_DEVICE_FEATURES);

    if (dev_version != 1u && (high & VIRTIO_F_VERSION_1_HIGH) == 0)
        return -1;

    mmio_write(VIRTIO_OFF_DRIVER_FEATURES_SEL, 0);
    mmio_write(VIRTIO_OFF_DRIVER_FEATURES, low & VIRTIO_NET_F_MAC);
    mmio_write(VIRTIO_OFF_DRIVER_FEATURES_SEL, 1);
    mmio_write(VIRTIO_OFF_DRIVER_FEATURES,
               dev_version == 1u ? 0u : VIRTIO_F_VERSION_1_HIGH);
    return 0;
}

static int setup_queue(u32 index, u8 *mem)
{
    u32 max;
    u32 desc = (u32)mem;
    u32 avail = (u32)(mem + VQ_AVAIL_OFF);
    u32 used = (u32)(mem + VQ_USED_OFF);

    mmio_write(VIRTIO_OFF_QUEUE_SEL, index);
    max = mmio_read(VIRTIO_OFF_QUEUE_NUM_MAX);
    if (max < VQ_NUM)
        return -1;

    if (dev_version == 1u) {
        mmio_write(VIRTIO_OFF_GUEST_PAGE_SIZE, 4096u);
        mmio_write(VIRTIO_OFF_QUEUE_NUM, VQ_NUM);
        mmio_write(VIRTIO_OFF_QUEUE_ALIGN, 4096u);
        mmio_write(VIRTIO_OFF_QUEUE_PFN, desc >> 12);
    } else {
        mmio_write(VIRTIO_OFF_QUEUE_READY, 0);
        mmio_write(VIRTIO_OFF_QUEUE_NUM, VQ_NUM);
        mmio_write(VIRTIO_OFF_QUEUE_DESC_LOW, desc);
        mmio_write(VIRTIO_OFF_QUEUE_DESC_HIGH, 0);
        mmio_write(VIRTIO_OFF_QUEUE_AVAIL_LOW, avail);
        mmio_write(VIRTIO_OFF_QUEUE_AVAIL_HIGH, 0);
        mmio_write(VIRTIO_OFF_QUEUE_USED_LOW, used);
        mmio_write(VIRTIO_OFF_QUEUE_USED_HIGH, 0);
        mmio_write(VIRTIO_OFF_QUEUE_READY, 1);
    }
    return 0;
}

static u32 used_offset(void)
{
    return dev_version == 1u ? VQ_USED_LEGACY_OFF : VQ_USED_OFF;
}

static void rx_requeue(u32 id)
{
    volatile u16 *avail = (volatile u16 *)(rx_queue_mem + VQ_AVAIL_OFF);

    if (id >= RX_BUFFERS)
        return;
    avail[2u + (rx_avail_seq % VQ_NUM)] = (u16)id;
    rx_avail_seq++;
    avail[1] = rx_avail_seq;
}

static void rx_prime(void)
{
    u32 *desc = (u32 *)rx_queue_mem;
    volatile u16 *avail = (volatile u16 *)(rx_queue_mem + VQ_AVAIL_OFF);
    u32 i;

    for (i = 0; i < RX_BUFFERS; i++) {
        desc[i * 4u + 0u] = (u32)rx_buffer[i];
        desc[i * 4u + 1u] = 0;
        desc[i * 4u + 2u] = RX_BUFFER_SIZE;
        desc[i * 4u + 3u] = VRING_DESC_F_WRITE;
        avail[2u + i] = (u16)i;
    }
    rx_avail_seq = (u16)RX_BUFFERS;
    rx_used_seq = 0;
    avail[0] = 0;
    avail[1] = rx_avail_seq;

    __asm__ volatile("fence" : : : "memory");
    mmio_write(VIRTIO_OFF_QUEUE_NOTIFY, 0);
}

int virtio_net_init(void)
{
    u32 slot;
    u32 i;

    dev_base = 0;
    dev_version = 0;
    rx_avail_seq = 0;
    rx_used_seq = 0;
    tx_avail_seq = 0;
    tx_used_seq = 0;

    for (slot = 0; slot < VIRTIO_MMIO_SLOTS; slot++) {
        u32 candidate = VIRTIO_MMIO_BASE + slot * VIRTIO_MMIO_STRIDE;

        dev_base = candidate;
        if (mmio_read(VIRTIO_OFF_MAGIC) != VIRTIO_MAGIC)
            continue;
        dev_version = mmio_read(VIRTIO_OFF_VERSION);
        if (dev_version != 1u && dev_version != 2u)
            continue;
        if (mmio_read(VIRTIO_OFF_DEVICE_ID) != VIRTIO_DEVICE_NET)
            continue;
        break;
    }
    if (slot == VIRTIO_MMIO_SLOTS) {
        dev_base = 0;
        dev_version = 0;
        return -1;
    }

    mmio_write(VIRTIO_OFF_STATUS, 0);
    if (set_status(VIRTIO_STATUS_ACK) != 0)
        goto fail;
    if (set_status(VIRTIO_STATUS_ACK | VIRTIO_STATUS_DRIVER) != 0)
        goto fail;
    if (negotiate_features() != 0)
        goto fail;

    if (dev_version != 1u) {
        if (set_status(VIRTIO_STATUS_ACK | VIRTIO_STATUS_DRIVER |
                       VIRTIO_STATUS_FEATURES_OK) != 0)
            goto fail;
    }

    if (setup_queue(0, rx_queue_mem) != 0)
        goto fail;
    if (setup_queue(1, tx_queue_mem) != 0)
        goto fail;

    if (set_status(VIRTIO_STATUS_ACK | VIRTIO_STATUS_DRIVER |
                   (dev_version == 1u ? 0u : VIRTIO_STATUS_FEATURES_OK) |
                   VIRTIO_STATUS_DRIVER_OK) != 0)
        goto fail;

    for (i = 0; i < 6u; i++)
        dev_mac[i] = *(volatile u8 *)(dev_base + VIRTIO_OFF_CONFIG + i);

    rx_prime();
    return 0;

fail:
    mmio_write(VIRTIO_OFF_STATUS, VIRTIO_STATUS_FAILED);
    dev_base = 0;
    dev_version = 0;
    return -1;
}

int virtio_net_send(const void *frame, u32 len)
{
    u32 *desc;
    volatile u16 *avail;
    volatile u16 *used;
    volatile u32 *used_ring;
    u64 deadline;
    u32 i;

    if (dev_base == 0 || frame == 0 || len == 0 ||
        len > VIRTIO_NET_FRAME_MAX)
        return -1;

    for (i = 0; i < VIRTIO_NET_HDR_SIZE; i++)
        tx_buffer[i] = 0;
    for (i = 0; i < len; i++)
        tx_buffer[VIRTIO_NET_HDR_SIZE + i] = ((const u8 *)frame)[i];

    desc = (u32 *)tx_queue_mem;
    desc[0] = (u32)tx_buffer;
    desc[1] = 0;
    desc[2] = VIRTIO_NET_HDR_SIZE + len;
    desc[3] = 0;
    desc[4] = 0;

    avail = (volatile u16 *)(tx_queue_mem + VQ_AVAIL_OFF);
    avail[2u + (tx_avail_seq % VQ_NUM)] = 0;
    tx_avail_seq++;
    avail[1] = tx_avail_seq;

    __asm__ volatile("fence" : : : "memory");
    mmio_write(VIRTIO_OFF_QUEUE_NOTIFY, 1);

    used = (volatile u16 *)(tx_queue_mem + used_offset());
    used_ring = (volatile u32 *)(tx_queue_mem + used_offset() + 4u);
    deadline = rdtime() + VIRTIO_TIMEOUT_TICKS;
    while (used[1] == tx_used_seq) {
        if ((s32)(rdtime() - deadline) >= 0)
            return -2;
    }
    if (used_ring[(tx_used_seq % VQ_NUM) * 2u] != 0)
        return -3;
    tx_used_seq++;
    mmio_write(VIRTIO_OFF_INTERRUPT_ACK,
               mmio_read(VIRTIO_OFF_INTERRUPT_STATUS));
    return 0;
}

int virtio_net_recv(void *frame, u32 cap, u32 *out_len)
{
    volatile u16 *avail;
    volatile u16 *used;
    volatile u32 *used_ring;

    if (dev_base == 0 || frame == 0 || out_len == 0)
        return -1;

    used = (volatile u16 *)(rx_queue_mem + used_offset());
    used_ring = (volatile u32 *)(rx_queue_mem + used_offset() + 4u);
    avail = (volatile u16 *)(rx_queue_mem + VQ_AVAIL_OFF);

    for (;;) {
        u32 id;
        u32 len;
        u32 payload;

        if (used[1] == rx_used_seq)
            return 0;

        id = used_ring[(rx_used_seq % VQ_NUM) * 2u];
        len = used_ring[(rx_used_seq % VQ_NUM) * 2u + 1u];
        rx_used_seq++;

        if (id < RX_BUFFERS && len >= VIRTIO_NET_HDR_SIZE) {
            payload = len - VIRTIO_NET_HDR_SIZE;
            if (payload > cap)
                payload = cap;
            for (u32 i = 0; i < payload; i++)
                ((u8 *)frame)[i] = rx_buffer[id][VIRTIO_NET_HDR_SIZE + i];
            *out_len = payload;
            rx_requeue(id);
            avail[1] = rx_avail_seq;
            __asm__ volatile("fence" : : : "memory");
            mmio_write(VIRTIO_OFF_QUEUE_NOTIFY, 0);
            mmio_write(VIRTIO_OFF_INTERRUPT_ACK,
                       mmio_read(VIRTIO_OFF_INTERRUPT_STATUS));
            return 1;
        }

        rx_requeue(id);
        avail[1] = rx_avail_seq;
    }
}

u32 virtio_net_base(void)
{
    return dev_base;
}

u32 virtio_net_version(void)
{
    return dev_version;
}

void virtio_net_mac(u8 mac[6])
{
    u32 i;

    if (mac == 0)
        return;
    for (i = 0; i < 6u; i++)
        mac[i] = dev_mac[i];
}
