#include "virtio_bt.h"

#include "sbi.h"

#define VIRTIO_MMIO_BASE 0x10001000u
#define VIRTIO_MMIO_STRIDE 0x1000u
#define VIRTIO_MMIO_SLOTS 8u
#define VIRTIO_MAGIC 0x74726976u
#define VIRTIO_DEVICE_CONSOLE 3u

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
#define VIRTIO_OFF_STATUS 0x070u
#define VIRTIO_OFF_QUEUE_DESC_LOW 0x080u
#define VIRTIO_OFF_QUEUE_DESC_HIGH 0x084u
#define VIRTIO_OFF_QUEUE_AVAIL_LOW 0x090u
#define VIRTIO_OFF_QUEUE_AVAIL_HIGH 0x094u
#define VIRTIO_OFF_QUEUE_USED_LOW 0x0a0u
#define VIRTIO_OFF_QUEUE_USED_HIGH 0x0a4u

#define VQ_NUM 8u
#define VQ_DATA_RX 0u
#define VQ_DATA_TX 1u
#define VQ_CTRL_RX 2u
#define VQ_CTRL_TX 3u
#define VQ_DESC_SIZE (VQ_NUM * 16u)
#define VQ_AVAIL_OFF VQ_DESC_SIZE
#define VQ_USED_OFF (VQ_AVAIL_OFF + 4u + VQ_NUM * 2u)
#define VQ_USED_LEGACY_OFF 4096u
#define VQ_MEM_SIZE 8192u

#define RX_BUFFERS 4u
#define RX_BUFFER_SIZE 512u
#define TX_BUFFER_SIZE 512u
#define CTRL_BUFFER_SIZE 64u

#define VIRTIO_STATUS_ACK 1u
#define VIRTIO_STATUS_DRIVER 2u
#define VIRTIO_STATUS_DRIVER_OK 4u
#define VIRTIO_STATUS_FEATURES_OK 8u
#define VIRTIO_STATUS_FAILED 0x80u
#define VIRTIO_F_VERSION_1_HIGH 1u
#define VIRTIO_CONSOLE_F_MULTIPORT_LOW 2u
#define VIRTIO_TIMEOUT_TICKS 2000000u

static u32 dev_base;
static u32 dev_version;

static u8 rx_queue_mem[VQ_MEM_SIZE] __attribute__((aligned(4096)));
static u8 tx_queue_mem[VQ_MEM_SIZE] __attribute__((aligned(4096)));
static u8 ctrl_queue_mem[VQ_MEM_SIZE] __attribute__((aligned(4096)));
static u8 ctrl_rx_queue_mem[VQ_MEM_SIZE] __attribute__((aligned(4096)));
static u8 rx_buffer[RX_BUFFERS][RX_BUFFER_SIZE] __attribute__((aligned(16)));
static u8 tx_buffer[TX_BUFFER_SIZE] __attribute__((aligned(16)));
static u8 ctrl_buffer[CTRL_BUFFER_SIZE] __attribute__((aligned(16)));
static u8 ctrl_rx_buffer[RX_BUFFERS][CTRL_BUFFER_SIZE]
    __attribute__((aligned(16)));

static u16 rx_avail_seq;
static u16 rx_used_seq;
static u16 tx_avail_seq;
static u16 tx_used_seq;
static u16 ctrl_tx_avail_seq;
static u16 ctrl_tx_used_seq;
static u16 ctrl_rx_avail_seq;
static u16 ctrl_rx_used_seq;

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

    mmio_write(VIRTIO_OFF_DEVICE_FEATURES_SEL, 0);
    (void)mmio_read(VIRTIO_OFF_DEVICE_FEATURES);
    mmio_write(VIRTIO_OFF_DEVICE_FEATURES_SEL, 1);
    high = mmio_read(VIRTIO_OFF_DEVICE_FEATURES);

    if (dev_version != 1u && (high & VIRTIO_F_VERSION_1_HIGH) == 0)
        return -1;

    mmio_write(VIRTIO_OFF_DRIVER_FEATURES_SEL, 0);
    mmio_write(VIRTIO_OFF_DRIVER_FEATURES, VIRTIO_CONSOLE_F_MULTIPORT_LOW);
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
        desc[i * 4u + 3u] = 2u; /* VRING_DESC_F_WRITE */
        avail[2u + i] = (u16)i;
    }
    rx_avail_seq = (u16)RX_BUFFERS;
    rx_used_seq = 0;
    avail[0] = 0;
    avail[1] = rx_avail_seq;

    __asm__ volatile("fence" : : : "memory");
    mmio_write(VIRTIO_OFF_QUEUE_NOTIFY, VQ_DATA_RX);
}

static int ctrl_send(u16 event, u16 value)
{
    u32 *desc = (u32 *)ctrl_queue_mem;
    volatile u16 *avail = (volatile u16 *)(ctrl_queue_mem + VQ_AVAIL_OFF);
    volatile u16 *used = (volatile u16 *)(ctrl_queue_mem + used_offset());
    volatile u32 *used_ring =
        (volatile u32 *)(ctrl_queue_mem + used_offset() + 4u);
    u64 deadline;

    ctrl_buffer[0] = 0; /* port 0 */
    ctrl_buffer[1] = 0;
    ctrl_buffer[2] = 0;
    ctrl_buffer[3] = 0;
    ctrl_buffer[4] = (u8)(event & 0xffu);
    ctrl_buffer[5] = (u8)(event >> 8);
    ctrl_buffer[6] = (u8)(value & 0xffu);
    ctrl_buffer[7] = (u8)(value >> 8);

    desc[0] = (u32)ctrl_buffer;
    desc[1] = 0;
    desc[2] = 8;
    desc[3] = 0;

    avail[2u + (ctrl_tx_avail_seq % VQ_NUM)] = 0;
    ctrl_tx_avail_seq++;
    avail[1] = ctrl_tx_avail_seq;

    __asm__ volatile("fence" : : : "memory");
    mmio_write(VIRTIO_OFF_QUEUE_NOTIFY, VQ_CTRL_TX);

    deadline = rdtime() + VIRTIO_TIMEOUT_TICKS;
    while (used[1] == ctrl_tx_used_seq) {
        if ((s32)(rdtime() - deadline) >= 0)
            return -2;
    }
    if (used_ring[(ctrl_tx_used_seq % VQ_NUM) * 2u] != 0)
        return -3;
    ctrl_tx_used_seq++;
    return 0;
}

static void ctrl_rx_prime(void)
{
    u32 *desc = (u32 *)ctrl_rx_queue_mem;
    volatile u16 *avail = (volatile u16 *)(ctrl_rx_queue_mem + VQ_AVAIL_OFF);
    u32 i;

    for (i = 0; i < RX_BUFFERS; i++) {
        desc[i * 4u + 0u] = (u32)ctrl_rx_buffer[i];
        desc[i * 4u + 1u] = 0;
        desc[i * 4u + 2u] = CTRL_BUFFER_SIZE;
        desc[i * 4u + 3u] = 2u;
        avail[2u + i] = (u16)i;
    }
    ctrl_rx_avail_seq = (u16)RX_BUFFERS;
    ctrl_rx_used_seq = 0;
    avail[0] = 0;
    avail[1] = ctrl_rx_avail_seq;
    __asm__ volatile("fence" : : : "memory");
    mmio_write(VIRTIO_OFF_QUEUE_NOTIFY, VQ_CTRL_RX);
}

static void ctrl_poll(void)
{
    volatile u16 *avail;
    volatile u16 *used;
    volatile u32 *used_ring;
    u32 head;
    u32 id;
    u16 event;
    u16 value;

    if (dev_base == 0)
        return;

    used = (volatile u16 *)(ctrl_rx_queue_mem + used_offset());
    used_ring = (volatile u32 *)(ctrl_rx_queue_mem + used_offset() + 4u);
    avail = (volatile u16 *)(ctrl_rx_queue_mem + VQ_AVAIL_OFF);

    while (used[1] != ctrl_rx_used_seq) {
        head = used_ring[(ctrl_rx_used_seq % VQ_NUM) * 2u];
        if (head >= RX_BUFFERS) {
            ctrl_rx_used_seq++;
            continue;
        }
        id = ctrl_rx_buffer[head][0] |
             ((u32)ctrl_rx_buffer[head][1] << 8) |
             ((u32)ctrl_rx_buffer[head][2] << 16) |
             ((u32)ctrl_rx_buffer[head][3] << 24);
        event = (u16)(ctrl_rx_buffer[head][4] |
                      ((u16)ctrl_rx_buffer[head][5] << 8));
        value = (u16)(ctrl_rx_buffer[head][6] |
                      ((u16)ctrl_rx_buffer[head][7] << 8));

        avail[2u + (ctrl_rx_avail_seq % VQ_NUM)] = (u16)head;
        ctrl_rx_avail_seq++;
        avail[1] = ctrl_rx_avail_seq;
        ctrl_rx_used_seq++;
        __asm__ volatile("fence" : : : "memory");
        mmio_write(VIRTIO_OFF_QUEUE_NOTIFY, VQ_CTRL_RX);

        if (id == 0 && event == 1u)       /* PORT_ADD */
            (void)ctrl_send(3, 1);        /* PORT_READY */
        if (id == 0 && event == 6u && value)
            (void)ctrl_send(6, 1);        /* PORT_OPEN */
    }
}

int virtio_bt_init(void)
{
    u32 slot;

    dev_base = 0;
    dev_version = 0;
    rx_avail_seq = 0;
    rx_used_seq = 0;
    tx_avail_seq = 0;
    tx_used_seq = 0;
    ctrl_tx_avail_seq = 0;
    ctrl_tx_used_seq = 0;
    ctrl_rx_avail_seq = 0;
    ctrl_rx_used_seq = 0;

    for (slot = 0; slot < VIRTIO_MMIO_SLOTS; slot++) {
        u32 candidate = VIRTIO_MMIO_BASE + slot * VIRTIO_MMIO_STRIDE;

        dev_base = candidate;
        if (mmio_read(VIRTIO_OFF_MAGIC) != VIRTIO_MAGIC)
            continue;
        dev_version = mmio_read(VIRTIO_OFF_VERSION);
        if (dev_version != 1u && dev_version != 2u)
            continue;
        if (mmio_read(VIRTIO_OFF_DEVICE_ID) != VIRTIO_DEVICE_CONSOLE)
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
    if (dev_version != 1u &&
        set_status(VIRTIO_STATUS_ACK | VIRTIO_STATUS_DRIVER |
                   VIRTIO_STATUS_FEATURES_OK) != 0)
        goto fail;
    if (setup_queue(VQ_DATA_RX, rx_queue_mem) != 0)
        goto fail;
    if (setup_queue(VQ_DATA_TX, tx_queue_mem) != 0)
        goto fail;
    if (setup_queue(VQ_CTRL_RX, ctrl_rx_queue_mem) != 0)
        goto fail;
    if (setup_queue(VQ_CTRL_TX, ctrl_queue_mem) != 0)
        goto fail;
    if (set_status(VIRTIO_STATUS_ACK | VIRTIO_STATUS_DRIVER |
                   (dev_version == 1u ? 0u : VIRTIO_STATUS_FEATURES_OK) |
                   VIRTIO_STATUS_DRIVER_OK) != 0)
        goto fail;

    rx_prime();
    ctrl_rx_prime();
    (void)ctrl_send(0, 1); /* DEVICE_READY */
    return 0;

fail:
    mmio_write(VIRTIO_OFF_STATUS, VIRTIO_STATUS_FAILED);
    dev_base = 0;
    dev_version = 0;
    return -1;
}

int virtio_bt_ready(void)
{
    return dev_base != 0;
}

int virtio_bt_send(const void *data, u32 len)
{
    u32 *desc;
    volatile u16 *avail;
    volatile u16 *used;
    volatile u32 *used_ring;
    u64 deadline;
    u32 i;

    if (dev_base == 0 || data == 0 || len == 0 || len > TX_BUFFER_SIZE)
        return -1;

    for (i = 0; i < len; i++)
        tx_buffer[i] = ((const u8 *)data)[i];

    desc = (u32 *)tx_queue_mem;
    desc[0] = (u32)tx_buffer;
    desc[1] = 0;
    desc[2] = len;
    desc[3] = 0;

    avail = (volatile u16 *)(tx_queue_mem + VQ_AVAIL_OFF);
    avail[2u + (tx_avail_seq % VQ_NUM)] = 0;
    tx_avail_seq++;
    avail[1] = tx_avail_seq;

    __asm__ volatile("fence" : : : "memory");
    mmio_write(VIRTIO_OFF_QUEUE_NOTIFY, VQ_DATA_TX);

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
    return 0;
}

int virtio_bt_recv(void *data, u32 cap, u32 *out_len)
{
    volatile u16 *used;
    volatile u32 *used_ring;
    u32 id;
    u32 len;

    if (dev_base == 0 || data == 0 || out_len == 0)
        return 0;

    ctrl_poll();

    used = (volatile u16 *)(rx_queue_mem + used_offset());
    used_ring = (volatile u32 *)(rx_queue_mem + used_offset() + 4u);
    if (used[1] == rx_used_seq)
        return 0;

    id = used_ring[(rx_used_seq % VQ_NUM) * 2u];
    len = used_ring[(rx_used_seq % VQ_NUM) * 2u + 1u];
    rx_used_seq++;

    if (id < RX_BUFFERS) {
        u32 copy = len;
        u32 i;

        if (copy > cap)
            copy = cap;
        if (copy > RX_BUFFER_SIZE)
            copy = RX_BUFFER_SIZE;
        for (i = 0; i < copy; i++)
            ((u8 *)data)[i] = rx_buffer[id][i];
        *out_len = copy;
        rx_requeue(id);
        __asm__ volatile("fence" : : : "memory");
        mmio_write(VIRTIO_OFF_QUEUE_NOTIFY, VQ_DATA_RX);
        return 1;
    }

    *out_len = 0;
    return 0;
}
