#include "virtio_blk.h"

#include "sbi.h"
#include "types.h"

#define VIRTIO_MMIO_BASE 0x10001000u
#define VIRTIO_MMIO_STRIDE 0x1000u
#define VIRTIO_MMIO_SLOTS 8u
#define VIRTIO_MAGIC 0x74726976u
#define VIRTIO_DEVICE_BLOCK 2u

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

#define VRING_DESC_F_NEXT 1u
#define VRING_DESC_F_WRITE 2u

#define VIRTIO_STATUS_ACK 1u
#define VIRTIO_STATUS_DRIVER 2u
#define VIRTIO_STATUS_DRIVER_OK 4u
#define VIRTIO_STATUS_FEATURES_OK 8u
#define VIRTIO_STATUS_FAILED 0x80u

#define VIRTIO_F_VERSION_1_HIGH 1u
#define VIRTIO_TIMEOUT_TICKS 2000000u

static u32 dev_base;
static u32 dev_version;
static u64 dev_capacity;
static u16 avail_seq;
static u16 used_seq;

static u8 queue_mem[VQ_MEM_SIZE] __attribute__((aligned(4096)));
static u8 request[16] __attribute__((aligned(16)));
static u8 data[512] __attribute__((aligned(16)));
static u8 status_byte __attribute__((aligned(16)));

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
    u32 high;

    if (dev_version == 1u) {
        mmio_write(VIRTIO_OFF_DRIVER_FEATURES, 0);
        mmio_write(VIRTIO_OFF_DRIVER_FEATURES_SEL, 0);
        return 0;
    }

    mmio_write(VIRTIO_OFF_DEVICE_FEATURES_SEL, 0);
    (void)mmio_read(VIRTIO_OFF_DEVICE_FEATURES);
    mmio_write(VIRTIO_OFF_DRIVER_FEATURES, 0);
    mmio_write(VIRTIO_OFF_DRIVER_FEATURES_SEL, 0);

    mmio_write(VIRTIO_OFF_DEVICE_FEATURES_SEL, 1);
    high = mmio_read(VIRTIO_OFF_DEVICE_FEATURES);
    if ((high & VIRTIO_F_VERSION_1_HIGH) == 0)
        return -1;

    mmio_write(VIRTIO_OFF_DRIVER_FEATURES_SEL, 1);
    mmio_write(VIRTIO_OFF_DRIVER_FEATURES, VIRTIO_F_VERSION_1_HIGH);
    return 0;
}

static int setup_queue(void)
{
    u32 max;
    u32 desc = (u32)queue_mem;
    u32 avail = (u32)(queue_mem + VQ_AVAIL_OFF);
    u32 used = (u32)(queue_mem + VQ_USED_OFF);

    mmio_write(VIRTIO_OFF_QUEUE_SEL, 0);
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

int virtio_blk_init(void)
{
    u32 slot;

    dev_base = 0;
    dev_version = 0;
    dev_capacity = 0;
    avail_seq = 0;
    used_seq = 0;

    for (slot = 0; slot < VIRTIO_MMIO_SLOTS; slot++) {
        u32 candidate = VIRTIO_MMIO_BASE + slot * VIRTIO_MMIO_STRIDE;

        dev_base = candidate;
        if (mmio_read(VIRTIO_OFF_MAGIC) != VIRTIO_MAGIC)
            continue;
        dev_version = mmio_read(VIRTIO_OFF_VERSION);
        if (dev_version != 1u && dev_version != 2u)
            continue;
        if (mmio_read(VIRTIO_OFF_DEVICE_ID) != VIRTIO_DEVICE_BLOCK)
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

    if (dev_version == 1u) {
        if (setup_queue() != 0)
            goto fail;
        if (set_status(VIRTIO_STATUS_ACK | VIRTIO_STATUS_DRIVER |
                       VIRTIO_STATUS_DRIVER_OK) != 0)
            goto fail;
    } else {
        if (set_status(VIRTIO_STATUS_ACK | VIRTIO_STATUS_DRIVER |
                       VIRTIO_STATUS_FEATURES_OK) != 0)
            goto fail;
        if (setup_queue() != 0)
            goto fail;
        if (set_status(VIRTIO_STATUS_ACK | VIRTIO_STATUS_DRIVER |
                       VIRTIO_STATUS_FEATURES_OK |
                       VIRTIO_STATUS_DRIVER_OK) != 0)
            goto fail;
    }

    dev_capacity = ((u64)*(volatile u32 *)(dev_base + VIRTIO_OFF_CONFIG + 4u) << 32) |
                   *(volatile u32 *)(dev_base + VIRTIO_OFF_CONFIG);
    return 0;

fail:
    mmio_write(VIRTIO_OFF_STATUS, VIRTIO_STATUS_FAILED);
    dev_base = 0;
    dev_version = 0;
    return -1;
}

static int blk_request(u32 sector, int write)
{
    u32 *hdr = (u32 *)request;
    u32 *desc = (u32 *)queue_mem;
    volatile u16 *avail = (volatile u16 *)(queue_mem + VQ_AVAIL_OFF);
    u32 used_off = dev_version == 1u ? VQ_USED_LEGACY_OFF : VQ_USED_OFF;
    volatile u16 *used = (volatile u16 *)(queue_mem + used_off);
    volatile u32 *used_id;
    u32 index;
    u64 deadline;

    if (dev_base == 0)
        return -1;

    hdr[0] = write ? 1u : 0u; /* VIRTIO_BLK_T_OUT / VIRTIO_BLK_T_IN */
    hdr[1] = 0;
    hdr[2] = sector;
    hdr[3] = 0;
    status_byte = 0xff;

    desc[0] = (u32)request;
    desc[1] = 0;
    desc[2] = 16;
    desc[3] = VRING_DESC_F_NEXT | (1u << 16);
    desc[4] = (u32)data;
    desc[5] = 0;
    desc[6] = 512;
    desc[7] = VRING_DESC_F_NEXT | (write ? 0u : VRING_DESC_F_WRITE) |
              (2u << 16);
    desc[8] = (u32)&status_byte;
    desc[9] = 0;
    desc[10] = 1;
    desc[11] = VRING_DESC_F_WRITE;

    index = (u32)(avail_seq % VQ_NUM);
    avail[2u + index] = 0;
    avail_seq++;
    avail[1] = avail_seq;

    __asm__ volatile("fence" : : : "memory");
    mmio_write(VIRTIO_OFF_QUEUE_NOTIFY, 0);

    deadline = rdtime() + VIRTIO_TIMEOUT_TICKS;
    while (used[1] == used_seq) {
        if ((s32)(rdtime() - deadline) >= 0)
            return -2;
    }

    used_id = (volatile u32 *)(queue_mem + used_off + 4u +
                               (u32)(used_seq % VQ_NUM) * 8u);
    used_seq++;
    mmio_write(VIRTIO_OFF_INTERRUPT_ACK,
               mmio_read(VIRTIO_OFF_INTERRUPT_STATUS));

    if (used_id[0] != 0 || status_byte != 0)
        return -3;
    return 0;
}

int virtio_blk_read(u32 sector, void *buf)
{
    int result;
    u32 i;

    if (buf == 0)
        return -1;
    result = blk_request(sector, 0);
    if (result != 0)
        return result;

    for (i = 0; i < 512u; i++)
        ((u8 *)buf)[i] = data[i];
    return 0;
}

int virtio_blk_write(u32 sector, const void *buf)
{
    u32 i;

    if (buf == 0)
        return -1;
    for (i = 0; i < 512u; i++)
        data[i] = ((const u8 *)buf)[i];
    return blk_request(sector, 1);
}

u64 virtio_blk_capacity(void)
{
    return dev_capacity;
}

u32 virtio_blk_base(void)
{
    return dev_base;
}

u32 virtio_blk_version(void)
{
    return dev_version;
}
