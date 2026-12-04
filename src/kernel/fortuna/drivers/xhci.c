#include "xhci.h"

#include "pci.h"
#include "sbi.h"
#include "uart.h"

#define XHCI_CLASS 0x0cu
#define XHCI_SUBCLASS 0x03u
#define XHCI_PROG_IF 0x30u
#define XHCI_VENDOR_QEMU 0x1b36u
#define XHCI_DEVICE_QEMU 0x000du

#define XHCI_CAPLENGTH 0x00u
#define XHCI_HCSPARAMS1 0x04u
#define XHCI_HCCPARAMS1 0x10u
#define XHCI_DBOFF 0x14u
#define XHCI_RTSOFF 0x18u

#define XHCI_USBCMD 0x00u
#define XHCI_USBSTS 0x04u
#define XHCI_CONFIG 0x38u
#define XHCI_CRCR 0x18u
#define XHCI_DCBAAP 0x30u

#define XHCI_CMD_RUN 0x01u
#define XHCI_CMD_RESET 0x02u
#define XHCI_STS_HCH 0x01u
#define XHCI_STS_CNR 0x08u
#define XHCI_STS_EINT 0x08u

#define XHCI_PORTSC 0x400u
#define XHCI_PORT_STRIDE 0x10u
#define XHCI_PORT_CCS 0x00000001u
#define XHCI_PORT_PED 0x00000002u
#define XHCI_PORT_PR 0x00000010u
#define XHCI_PORT_PP 0x00000200u
#define XHCI_PORT_PRC 0x00200000u
#define XHCI_PORT_CHANGE 0x00fe0000u

#define XHCI_ERSTSZ 0x08u
#define XHCI_ERSTBA 0x10u
#define XHCI_ERDP 0x18u

#define XHCI_CMD_RING_TRBS 256u
#define XHCI_EVT_RING_TRBS 256u
#define XHCI_EP0_RING_TRBS 64u
#define XHCI_INTR_RING_TRBS 64u
#define XHCI_BULK_RING_TRBS 64u
#define XHCI_SAVED_TRBS 16u
#define XHCI_MAX_SLOTS 32u
#define XHCI_MAX_PORTS 32u

#define XHCI_TRB_NORMAL 1u
#define XHCI_TRB_SETUP 2u
#define XHCI_TRB_DATA 3u
#define XHCI_TRB_STATUS 4u
#define XHCI_TRB_LINK 6u
#define XHCI_TRB_ENABLE_SLOT 9u
#define XHCI_TRB_ADDRESS_DEVICE 11u
#define XHCI_TRB_CONFIGURE_ENDPOINT 12u
#define XHCI_TRB_TRANSFER_EVENT 32u
#define XHCI_TRB_COMMAND_COMPLETE 33u

#define XHCI_CC_SUCCESS 1u
#define XHCI_CC_SHORT_PACKET 13u

#define XHCI_TIMEOUT 5000000u

struct xhci_trb {
    u32 param0;
    u32 param1;
    u32 status;
    u32 control;
};

struct xhci_erst_entry {
    u32 ring_lo;
    u32 ring_hi;
    u32 size;
    u32 reserved;
};

static u32 xhci_base;
static u32 xhci_op;
static u32 xhci_run;
static u32 xhci_door;
static u32 xhci_max_slots;
static u32 xhci_max_ports;
static u8 xhci_up;

static struct xhci_trb cmd_ring[XHCI_CMD_RING_TRBS]
    __attribute__((aligned(64)));
static struct xhci_trb evt_ring[XHCI_EVT_RING_TRBS]
    __attribute__((aligned(64)));
static struct xhci_trb ep0_ring[XHCI_EP0_RING_TRBS]
    __attribute__((aligned(64)));
static struct xhci_trb intr_ring[XHCI_INTR_RING_TRBS]
    __attribute__((aligned(64)));
static struct xhci_trb bulk_out_ring[XHCI_BULK_RING_TRBS]
    __attribute__((aligned(64)));
static struct xhci_trb bulk_in_ring[XHCI_BULK_RING_TRBS]
    __attribute__((aligned(64)));
static struct xhci_erst_entry erst[1] __attribute__((aligned(64)));
static u64 dcbaa[256] __attribute__((aligned(64)));
static u8 input_ctx[33u * 32u] __attribute__((aligned(64)));
static struct xhci_trb saved_evt[XHCI_SAVED_TRBS];
static u8 saved_count;

static u32 cmd_enq;
static u8 cmd_cycle;
static u32 evt_cons;
static u8 evt_cycle;
static u32 ep0_enq;
static u8 ep0_cycle;
static u32 intr_enq;
static u8 intr_cycle;
static u8 intr_pending;
static u32 bulk_out_enq;
static u8 bulk_out_cycle;
static u32 bulk_in_enq;
static u8 bulk_in_cycle;
static u8 bulk_in_pending;

static u8 slot_id;
static u8 root_port;
static u8 port_speed;
static u8 intr_endpoint;
static u8 intr_dci;
static u8 intr_interval = 1u;
static u8 bulk_out_endpoint;
static u8 bulk_out_dci;
static u16 bulk_out_max_packet;
static u8 bulk_in_endpoint;
static u8 bulk_in_dci;
static u16 bulk_in_max_packet;
static u8 dev_config;
static u8 ep0_max_packet;
static u8 intr_buffer[260] __attribute__((aligned(64)));
static u8 bulk_buffer[2048] __attribute__((aligned(64)));

static inline u32 mmio_read(u32 offset)
{
    return *(volatile u32 *)(xhci_base + offset);
}

static inline void mmio_write(u32 offset, u32 value)
{
    *(volatile u32 *)(xhci_base + offset) = value;
}

static void op_write(u32 offset, u32 value)
{
    *(volatile u32 *)(xhci_op + offset) = value;
}

static void run_write(u32 offset, u32 value)
{
    *(volatile u32 *)(xhci_run + offset) = value;
}

static void op_write64(u32 offset, u64 value)
{
    *(volatile u32 *)(xhci_op + offset) = (u32)value;
    *(volatile u32 *)(xhci_op + offset + 4u) = (u32)(value >> 32);
}

static void delay_ticks(u32 ticks)
{
    u64 start = rdtime();
    while ((u32)(rdtime() - start) < ticks)
        ;
}

static int wait_mask(volatile u32 *reg, u32 mask, u32 value, u32 timeout)
{
    u64 deadline = rdtime() + timeout;

    while ((*reg & mask) != value) {
        if ((s32)(rdtime() - deadline) >= 0)
            return -1;
    }
    return 0;
}

static void ring_doorbell(u8 slot, u8 target)
{
    *(volatile u32 *)(xhci_door + (u32)slot * 4u) = target;
}

static void trb_set(struct xhci_trb *trb, u32 p0, u32 p1, u32 status,
                    u32 control)
{
    trb->param0 = p0;
    trb->param1 = p1;
    trb->status = status;
    trb->control = control;
}

static u32 ring_pa(const struct xhci_trb *ring)
{
    return (u32)ring;
}

static void init_link(struct xhci_trb *ring, u32 count)
{
    struct xhci_trb *link = &ring[count - 1u];

    trb_set(link, ring_pa(ring), 0, 0, (XHCI_TRB_LINK << 10) | (1u << 1) | 1u);
}

static int event_pop(struct xhci_trb *out)
{
    struct xhci_trb *trb = &evt_ring[evt_cons];

    if ((trb->control & 1u) != evt_cycle)
        return 0;
    *out = *trb;
    evt_cons++;
    if (evt_cons == XHCI_EVT_RING_TRBS) {
        evt_cons = 0;
        evt_cycle ^= 1u;
    }
    run_write(XHCI_ERDP, (u32)&evt_ring[evt_cons] | (1u << 3));
    return 1;
}

static void event_save(const struct xhci_trb *ev)
{
    if (saved_count == XHCI_SAVED_TRBS) {
        for (u8 i = 1; i < XHCI_SAVED_TRBS; i++)
            saved_evt[i - 1u] = saved_evt[i];
        saved_count--;
    }
    saved_evt[saved_count++] = *ev;
}

static int event_take_saved(u32 type, u32 ep_filter, struct xhci_trb *out)
{
    for (u8 i = 0; i < saved_count; i++) {
        u32 ev_type = (saved_evt[i].control >> 10) & 0x3fu;
        u32 ep = (saved_evt[i].control >> 16) & 0x1fu;

        if (ev_type != type)
            continue;
        if (ep_filter != 0u && ep != ep_filter)
            continue;
        *out = saved_evt[i];
        for (u8 j = i; j + 1u < saved_count; j++)
            saved_evt[j] = saved_evt[j + 1u];
        saved_count--;
        return 1;
    }
    return 0;
}

static void event_fields(const struct xhci_trb *ev, u32 *slot, u32 *endpoint,
                         u32 *code, u32 *residual)
{
    if (slot != 0)
        *slot = (ev->control >> 24) & 0xffu;
    if (endpoint != 0)
        *endpoint = (ev->control >> 16) & 0x1fu;
    if (code != 0)
        *code = (ev->status >> 24) & 0xffu;
    if (residual != 0)
        *residual = ev->status & 0xffffffu;
}

static int event_wait(u32 type, u32 ep_filter, u32 *slot, u32 *endpoint,
                      u32 *code, u32 *residual, u32 timeout)
{
    u64 deadline = rdtime() + timeout;
    struct xhci_trb ev;

    if (event_take_saved(type, ep_filter, &ev)) {
        event_fields(&ev, slot, endpoint, code, residual);
        return 0;
    }

    for (;;) {
        while (event_pop(&ev)) {
            u32 ev_type = (ev.control >> 10) & 0x3fu;
            u32 ep = (ev.control >> 16) & 0x1fu;

            if (ev_type == type && (ep_filter == 0u || ep == ep_filter)) {
                event_fields(&ev, slot, endpoint, code, residual);
                return 0;
            }
            event_save(&ev);
        }
        if ((s32)(rdtime() - deadline) >= 0)
            return -1;
    }
}

static int command_submit(u32 p0, u32 p1, u32 status, u32 type,
                          u8 slot_id_field, u32 *out_slot)
{
    struct xhci_trb *trb;
    u32 slot = 0;
    u32 code = 0;

    if (cmd_enq == XHCI_CMD_RING_TRBS - 1u) {
        struct xhci_trb *link = &cmd_ring[XHCI_CMD_RING_TRBS - 1u];

        link->control = (link->control & ~1u) | cmd_cycle;
        cmd_enq = 0;
        cmd_cycle ^= 1u;
    }
    trb = &cmd_ring[cmd_enq];
    trb_set(trb, p0, p1, status,
            ((u32)slot_id_field << 24) | (type << 10) | cmd_cycle);
    __asm__ volatile("fence" : : : "memory");
    cmd_enq++;
    ring_doorbell(0, 0);

    if (event_wait(XHCI_TRB_COMMAND_COMPLETE, 0u, &slot, 0, &code, 0,
                   XHCI_TIMEOUT) != 0) {
        uart_puts("xhci: command timeout type ");
        uart_put_u32(type);
        uart_puts(" evt0 ");
        uart_put_hex(evt_ring[0].control);
        uart_puts(" evt1 ");
        uart_put_hex(evt_ring[1].control);
        uart_puts(" erstsz ");
        uart_put_hex(*(volatile u32 *)(xhci_run + XHCI_ERSTSZ));
        uart_puts(" erdp ");
        uart_put_hex(*(volatile u32 *)(xhci_run + XHCI_ERDP));
        uart_puts(" sts ");
        uart_put_hex(*(volatile u32 *)(xhci_op + XHCI_USBSTS));
        uart_puts(" erst ");
        uart_put_hex(erst[0].ring_lo);
        uart_putc('/');
        uart_put_hex(erst[0].size);
        uart_puts(" dcbaa0 ");
        uart_put_hex((u32)dcbaa[0]);
        uart_puts(" dcbaa1 ");
        uart_put_hex((u32)dcbaa[1]);
        uart_puts("\n");
        return -1;
    }
    if (code != XHCI_CC_SUCCESS) {
        uart_puts("xhci: command type ");
        uart_put_u32(type);
        uart_puts(" code ");
        uart_put_u32(code);
        uart_puts(" slot ");
        uart_put_u32(slot);
        uart_puts("\n");
        return -2;
    }
    if (out_slot != 0)
        *out_slot = slot;
    return 0;
}

int xhci_ready(void)
{
    return xhci_up;
}

u8 xhci_interrupt_endpoint(void)
{
    return intr_endpoint;
}

u8 xhci_port_speed(void)
{
    return port_speed;
}

static int reset_port(u32 port)
{
    u32 sc;
    u64 deadline;

    deadline = rdtime() + XHCI_TIMEOUT;
    for (;;) {
        sc = mmio_read(XHCI_PORTSC + port * XHCI_PORT_STRIDE);
        if ((sc & XHCI_PORT_CCS) != 0u)
            break;
        if ((s32)(rdtime() - deadline) >= 0)
            return -1;
    }
    sc &= ~XHCI_PORT_CHANGE;
    sc |= XHCI_PORT_PR | XHCI_PORT_PP;
    mmio_write(XHCI_PORTSC + port * XHCI_PORT_STRIDE, sc);

    deadline = rdtime() + XHCI_TIMEOUT;
    for (;;) {
        sc = mmio_read(XHCI_PORTSC + port * XHCI_PORT_STRIDE);
        if ((sc & XHCI_PORT_PRC) != 0u)
            break;
        if ((s32)(rdtime() - deadline) >= 0)
            return -2;
    }
    mmio_write(XHCI_PORTSC + port * XHCI_PORT_STRIDE, sc | XHCI_PORT_PRC);
    delay_ticks(10000u);
    sc = mmio_read(XHCI_PORTSC + port * XHCI_PORT_STRIDE);
    if ((sc & XHCI_PORT_PED) == 0u)
        return -3;
    port_speed = (u8)((sc >> 10) & 0x0fu);
    if (port_speed == 0u)
        port_speed = 1u;
    return (int)port;
}

static int enable_slot(void)
{
    u32 slot = 0;

    if (command_submit(0, 0, 0, XHCI_TRB_ENABLE_SLOT, 0, &slot) != 0)
        return -1;
    if (slot == 0 || slot > XHCI_MAX_SLOTS)
        return -2;
    slot_id = (u8)slot;
    return 0;
}

static void zero_bytes(void *ptr, u32 len)
{
    u8 *p = (u8 *)ptr;

    while (len-- != 0u)
        *p++ = 0;
}

static u32 *ctx_dword(void *ctx, u32 offset)
{
    return (u32 *)((u8 *)ctx + offset);
}

static void fill_slot_context(u32 entries)
{
    u32 *slot = ctx_dword(input_ctx, 32u);

    slot[0] = ((u32)port_speed << 20) | ((entries & 0x1fu) << 27);
    slot[1] = ((u32)root_port << 16); /* root hub port */
    slot[2] = 0;
    slot[3] = 0;
}

static void fill_ep_context(u8 dci, u8 ep_type, u16 max_packet,
                            const struct xhci_trb *ring, u32 avg_trb,
                            u8 interval)
{
    u32 offset = 64u + ((u32)dci - 1u) * 32u;
    u32 *ep = ctx_dword(input_ctx, offset);

    ep[0] = (u32)interval << 16;
    ep[1] = ((u32)max_packet << 16) | (3u << 1) | ((u32)ep_type << 3);
    ep[2] = ((u32)ring | 1u);
    ep[3] = 0;
    ep[4] = avg_trb;
}

static int address_device(void)
{
    u32 slot = 0;
    u32 *ctrl = ctx_dword(input_ctx, 0);
    u32 entries = 1u;

    zero_bytes(input_ctx, sizeof(input_ctx));
    ctrl[1] = (1u << 0) | (1u << 1); /* A0 + A1 */
    fill_slot_context(entries);
    fill_ep_context(1u, 4u, ep0_max_packet, ep0_ring, 8u, 0u);
    uart_puts("xhci: ictl ");
    uart_put_hex(ctrl[0]);
    uart_putc('/');
    uart_put_hex(ctrl[1]);
    uart_puts(" slot ");
    uart_put_hex(*(ctx_dword(input_ctx, 32u)));
    uart_putc('/');
    uart_put_hex(*(ctx_dword(input_ctx, 36u)));
    uart_puts(" ep0 ");
    uart_put_hex(*(ctx_dword(input_ctx, 68u)));
    uart_putc('/');
    uart_put_hex(*(ctx_dword(input_ctx, 72u)));
    uart_puts("\n");

    if (command_submit((u32)input_ctx, 0, 0, XHCI_TRB_ADDRESS_DEVICE,
                       slot_id, &slot) != 0)
        return -1;
    if (slot != slot_id)
        return -2;
    return 0;
}

static int configure_endpoints(void)
{
    u32 *ctrl = ctx_dword(input_ctx, 0);
    u32 slot = 0;
    u8 entries = intr_dci;

    if (bulk_out_dci > entries)
        entries = bulk_out_dci;
    if (bulk_in_dci > entries)
        entries = bulk_in_dci;

    zero_bytes(input_ctx, sizeof(input_ctx));
    ctrl[1] = (1u << 0) | (1u << intr_dci);
    if (bulk_out_dci != 0u)
        ctrl[1] |= 1u << bulk_out_dci;
    if (bulk_in_dci != 0u)
        ctrl[1] |= 1u << bulk_in_dci;
    fill_slot_context(entries);
    fill_ep_context(1u, 4u, ep0_max_packet, ep0_ring, 8u, 0u);
    fill_ep_context(intr_dci, 7u, 64u, intr_ring, 64u, intr_interval);
    if (bulk_out_dci != 0u)
        fill_ep_context(bulk_out_dci, 2u, bulk_out_max_packet,
                        bulk_out_ring, 1024u, 0u);
    if (bulk_in_dci != 0u)
        fill_ep_context(bulk_in_dci, 6u, bulk_in_max_packet,
                        bulk_in_ring, 1024u, 0u);
    if (command_submit((u32)input_ctx, 0, 0,
                       XHCI_TRB_CONFIGURE_ENDPOINT, slot_id, &slot) != 0)
        return -1;
    return 0;
}

int xhci_control_msg(u8 request_type, u8 request, u16 value, u16 index,
                     void *data, u16 length)
{
    u32 setup0;
    u32 setup1;
    u32 data_type;
    u32 status_type;
    u32 data_dir;
    u16 actual = 0;
    u8 *buf = (u8 *)data;
    u32 count = 2u;

    if (!xhci_up || slot_id == 0)
        return -1;
    if (length != 0u && buf == 0)
        return -1;

    setup0 = (u32)request_type | ((u32)request << 8) |
             ((u32)value << 16);
    setup1 = (u32)index | ((u32)length << 16);
    data_dir = (request_type & 0x80u) ? (1u << 16) : 0u;

    if (length != 0u) {
        data_type = (XHCI_TRB_DATA << 10) | data_dir;
        status_type = (XHCI_TRB_STATUS << 10) |
                      (data_dir ? 0u : (1u << 16)) | (1u << 5);
        count = 3u;
    } else {
        data_type = 0;
        status_type = (XHCI_TRB_STATUS << 10) | (1u << 16) | (1u << 5);
    }

    if (ep0_enq + count >= XHCI_EP0_RING_TRBS - 1u) {
        struct xhci_trb *link = &ep0_ring[XHCI_EP0_RING_TRBS - 1u];

        link->control = (link->control & ~1u) | ep0_cycle;
        ep0_enq = 0;
        ep0_cycle ^= 1u;
    }

    {
        struct xhci_trb *trb = &ep0_ring[ep0_enq];

        trb_set(trb, setup0, setup1, 8u,
                (XHCI_TRB_SETUP << 10) | (1u << 6) | data_dir | ep0_cycle);
        ep0_enq++;
        if (length != 0u) {
            trb = &ep0_ring[ep0_enq];
            trb_set(trb, (u32)buf, 0, length, data_type | ep0_cycle);
            ep0_enq++;
        }
        trb = &ep0_ring[ep0_enq];
        trb_set(trb, 0, 0, 0, status_type | ep0_cycle);
        ep0_enq++;
    }

    __asm__ volatile("fence" : : : "memory");
    ring_doorbell(slot_id, 1);

    {
        u32 code = 0;
        u32 slot = 0;
        u32 ep = 0;
        u32 residual = 0;

        if (event_wait(XHCI_TRB_TRANSFER_EVENT, 1u, &slot, &ep, &code,
                       &residual, XHCI_TIMEOUT) != 0)
            return -2;
        if (ep != 1u)
            return -3;
        if (code != XHCI_CC_SUCCESS && code != XHCI_CC_SHORT_PACKET)
            return -4;
        actual = (u16)(length - residual);
    }
    (void)actual;
    return 0;
}

static int get_descriptor(u8 type, u8 index, void *buf, u16 length)
{
    return xhci_control_msg(0x80u, 6u, (u16)((type << 8) | index), 0,
                            buf, length);
}

static int parse_config(const u8 *buf, u16 length)
{
    u16 offset = 0;
    u8 in_interface = 0;

    while (offset + 2u <= length) {
        u8 dlen = buf[offset];
        u8 dtype = buf[offset + 1u];

        if (dlen < 2u || (u16)(offset + dlen) > length)
            break;
        if (dtype == 4u && dlen >= 9u) {
            in_interface = (buf[offset + 2u] == 0u) ? 1u : 0u;
        } else if (dtype == 5u && dlen >= 7u && in_interface != 0u) {
            u8 addr = buf[offset + 2u];
            u8 attr = buf[offset + 3u] & 0x03u;
            u16 max_packet = (u16)((buf[offset + 4u] |
                                    ((u16)buf[offset + 5u] << 8)) & 0x7ffu);

            if (max_packet == 0u)
                max_packet = 64u;
            if (attr == 3u && (addr & 0x80u) != 0u && intr_endpoint == 0u) {
                intr_endpoint = addr;
                intr_dci = (u8)(((addr & 0x0fu) << 1) | 1u);
                intr_interval = buf[offset + 6u];
                if (intr_interval == 0u)
                    intr_interval = 1u;
            } else if (attr == 2u && (addr & 0x80u) == 0u &&
                       bulk_out_endpoint == 0u) {
                bulk_out_endpoint = addr;
                bulk_out_dci = (u8)((addr & 0x0fu) << 1);
                bulk_out_max_packet = max_packet;
            } else if (attr == 2u && (addr & 0x80u) != 0u &&
                       bulk_in_endpoint == 0u) {
                bulk_in_endpoint = addr;
                bulk_in_dci = (u8)(((addr & 0x0fu) << 1) | 1u);
                bulk_in_max_packet = max_packet;
            }
        }
        offset = (u16)(offset + dlen);
    }
    if (intr_endpoint == 0u || bulk_out_endpoint == 0u ||
        bulk_in_endpoint == 0u)
        return -1;
    return 0;
}

int xhci_probe_device(u16 vendor, u16 product)
{
    u8 desc[256];
    u16 total;
    u16 vid;
    u16 pid;
    int port = -1;
    u32 i;

    for (i = 0; i < xhci_max_ports; i++) {
        u32 sc = mmio_read(XHCI_PORTSC + i * XHCI_PORT_STRIDE);

        uart_puts("xhci: port ");
        uart_put_u32(i + 1u);
        uart_puts(" sc 0x");
        uart_put_hex(sc);
        uart_puts("\n");
        if ((sc & XHCI_PORT_CCS) != 0u) {
            port = reset_port(i);
            if (port >= 0)
                break;
        }
    }
    if (port < 0) {
        uart_puts("xhci: port reset failed\n");
        return -1;
    }
    uart_puts("xhci: port speed ");
    uart_put_u32(port_speed);
    uart_puts("\n");
    root_port = 1;

    if (enable_slot() != 0) {
        uart_puts("xhci: enable slot failed\n");
        return -1;
    }
    uart_puts("xhci: slot ");
    uart_put_u32(slot_id);
    uart_puts("\n");

    ep0_max_packet = 64u;
    int addressed = 0;
    for (u32 rp = 1; rp <= 8u; rp++) {
        root_port = (u8)rp;
        uart_puts("xhci: try root port ");
        uart_put_u32(rp);
        uart_puts("\n");
        if (address_device() == 0) {
            addressed = 1;
            break;
        }
    }
    if (!addressed) {
        uart_puts("xhci: address device failed\n");
        return -1;
    }

    zero_bytes(desc, sizeof(desc));
    if (get_descriptor(1u, 0u, desc, 18u) != 0) {
        uart_puts("xhci: get device descriptor failed\n");
        return -1;
    }
    if (desc[0] < 18u || desc[1] != 1u) {
        uart_puts("xhci: bad device descriptor\n");
        return -1;
    }
    vid = (u16)(desc[8] | ((u16)desc[9] << 8));
    pid = (u16)(desc[10] | ((u16)desc[11] << 8));
    uart_puts("usb: device ");
    uart_put_hex(vid);
    uart_puts(":");
    uart_put_hex(pid);
    uart_puts("\n");
    if (vid != vendor || pid != product) {
        uart_puts("usb: unexpected device\n");
        return -2;
    }

    zero_bytes(desc, sizeof(desc));
    if (get_descriptor(2u, 0u, desc, 255u) != 0) {
        uart_puts("xhci: get config descriptor failed\n");
        return -1;
    }
    total = (u16)(desc[2] | ((u16)desc[3] << 8));
    if (total > sizeof(desc))
        total = sizeof(desc);
    dev_config = desc[5];
    if (parse_config(desc, total) != 0) {
        uart_puts("xhci: missing HCI endpoints\n");
        return -1;
    }
    uart_puts("usb: config ");
    uart_put_u32(dev_config);
    uart_puts(" intr 0x");
    uart_put_hex(intr_endpoint);
    uart_puts(" acl-out 0x");
    uart_put_hex(bulk_out_endpoint);
    uart_puts(" acl-in 0x");
    uart_put_hex(bulk_in_endpoint);
    uart_puts(" max ");
    uart_put_u32(bulk_out_max_packet);
    uart_putc('/');
    uart_put_u32(bulk_in_max_packet);
    uart_puts("\n");

    if (xhci_control_msg(0x00u, 9u, dev_config, 0, 0, 0) != 0) {
        uart_puts("xhci: set config failed\n");
        return -1;
    }
    if (xhci_control_msg(0x01u, 11u, 0u, 0u, 0, 0) != 0) {
        uart_puts("xhci: set interface failed\n");
        return -1;
    }
    if (configure_endpoints() != 0) {
        uart_puts("xhci: configure endpoints failed\n");
        return -1;
    }
    return 0;
}

static void reset_rings(void)
{
    zero_bytes(cmd_ring, sizeof(cmd_ring));
    zero_bytes(evt_ring, sizeof(evt_ring));
    zero_bytes(ep0_ring, sizeof(ep0_ring));
    zero_bytes(intr_ring, sizeof(intr_ring));
    zero_bytes(bulk_out_ring, sizeof(bulk_out_ring));
    zero_bytes(bulk_in_ring, sizeof(bulk_in_ring));
    zero_bytes(dcbaa, sizeof(dcbaa));
    zero_bytes(&erst[0], sizeof(erst[0]));
    init_link(cmd_ring, XHCI_CMD_RING_TRBS);
    init_link(ep0_ring, XHCI_EP0_RING_TRBS);
    init_link(intr_ring, XHCI_INTR_RING_TRBS);
    init_link(bulk_out_ring, XHCI_BULK_RING_TRBS);
    init_link(bulk_in_ring, XHCI_BULK_RING_TRBS);

    cmd_enq = 0;
    cmd_cycle = 1;
    evt_cons = 0;
    evt_cycle = 1;
    ep0_enq = 0;
    ep0_cycle = 1;
    intr_enq = 0;
    intr_cycle = 1;
    intr_pending = 0;
    bulk_out_enq = 0;
    bulk_out_cycle = 1;
    bulk_in_enq = 0;
    bulk_in_cycle = 1;
    bulk_in_pending = 0;
    saved_count = 0;
    slot_id = 0;
    intr_endpoint = 0;
    intr_dci = 0;
    bulk_out_endpoint = 0;
    bulk_out_dci = 0;
    bulk_out_max_packet = 0;
    bulk_in_endpoint = 0;
    bulk_in_dci = 0;
    bulk_in_max_packet = 0;
}

int xhci_init(void)
{
    struct pci_device pci;
    u32 caplen;
    u32 hcsparams;
    u32 hccparams;
    u32 dboff;
    u32 rtsoff;
    u32 i;

    xhci_base = 0;
    xhci_op = 0;
    xhci_run = 0;
    xhci_door = 0;
    xhci_up = 0;

    if (pci_find(XHCI_CLASS, XHCI_SUBCLASS, XHCI_PROG_IF, &pci) != 0) {
        uart_puts("xhci: no PCI xHCI controller\n");
        return -1;
    }
    (void)pci_enable_mmio(&pci);
    xhci_base = pci_bar_base(&pci, 0);
    uart_puts("xhci: bar0 0x");
    uart_put_hex(xhci_base);
    uart_puts("\n");
    if (xhci_base == 0) {
        (void)pci_assign_mmio_bar(&pci, 0, PCI_MMIO_BASE);
        xhci_base = pci_bar_base(&pci, 0);
        uart_puts("xhci: assigned bar0 0x");
        uart_put_hex(xhci_base);
        uart_puts("\n");
    }
    if (xhci_base == 0) {
        uart_puts("xhci: no MMIO BAR\n");
        return -1;
    }

    uart_puts("xhci: pci ");
    uart_put_hex(pci.vendor);
    uart_puts(":");
    uart_put_hex(pci.device);
    uart_puts(" bar 0x");
    uart_put_hex(xhci_base);
    uart_puts("\n");

    caplen = mmio_read(XHCI_CAPLENGTH) & 0xffu;
    xhci_op = xhci_base + caplen;
    hcsparams = mmio_read(XHCI_HCSPARAMS1);
    xhci_max_slots = (hcsparams >> 24) & 0xffu;
    xhci_max_ports = hcsparams & 0xffu;
    if (xhci_max_slots > XHCI_MAX_SLOTS)
        xhci_max_slots = XHCI_MAX_SLOTS;
    if (xhci_max_ports > XHCI_MAX_PORTS)
        xhci_max_ports = XHCI_MAX_PORTS;
    hccparams = mmio_read(XHCI_HCCPARAMS1);
    dboff = mmio_read(XHCI_DBOFF) & ~0x3u;
    rtsoff = mmio_read(XHCI_RTSOFF) & ~0x1fu;
    xhci_door = xhci_base + dboff;
    /* Runtime 空间前面 0x20 字节是 MFINDEX，中断器 0 从 +0x20 开始。 */
    xhci_run = xhci_base + rtsoff + 0x20u;
    (void)hccparams;

    uart_puts("xhci: caplen ");
    uart_put_u32(caplen);
    uart_puts(" ports ");
    uart_put_u32(xhci_max_ports);
    uart_puts(" slots ");
    uart_put_u32(xhci_max_slots);
    uart_puts("\n");

    op_write(XHCI_USBCMD, 0);
    if (wait_mask((volatile u32 *)(xhci_op + XHCI_USBSTS),
                  XHCI_STS_HCH, XHCI_STS_HCH, XHCI_TIMEOUT) != 0) {
        uart_puts("xhci: halt timeout\n");
        return -1;
    }
    op_write(XHCI_USBCMD, XHCI_CMD_RESET);
    if (wait_mask((volatile u32 *)(xhci_op + XHCI_USBSTS),
                  XHCI_STS_CNR, 0, XHCI_TIMEOUT) != 0) {
        uart_puts("xhci: reset timeout\n");
        return -1;
    }

    reset_rings();
    op_write(XHCI_CONFIG, xhci_max_slots);
    op_write64(XHCI_DCBAAP, (u64)(u32)dcbaa);
    op_write64(XHCI_CRCR, (u64)(u32)cmd_ring | 1u);

    erst[0].ring_lo = (u32)evt_ring;
    erst[0].ring_hi = 0;
    erst[0].size = XHCI_EVT_RING_TRBS;
    erst[0].reserved = 0;
    run_write(XHCI_ERSTSZ, 1);
    run_write(XHCI_ERSTBA, (u32)&erst[0]);
    run_write(XHCI_ERSTBA + 4u, 0); /* 写高 32 位才触发 QEMU 的 er_reset */
    run_write(XHCI_ERDP, (u32)&evt_ring[0] | (1u << 3));
    run_write(0x00u, 0x2u); /* IMAN.IE */

    op_write(XHCI_USBCMD, XHCI_CMD_RUN | 0x4u);
    if (wait_mask((volatile u32 *)(xhci_op + XHCI_USBSTS),
                  XHCI_STS_HCH, 0, XHCI_TIMEOUT) != 0) {
        uart_puts("xhci: run timeout\n");
        return -1;
    }

    for (i = 0; i < xhci_max_ports; i++) {
        u32 sc = mmio_read(XHCI_PORTSC + i * XHCI_PORT_STRIDE);

        if ((sc & XHCI_PORT_PP) == 0u)
            mmio_write(XHCI_PORTSC + i * XHCI_PORT_STRIDE, sc | XHCI_PORT_PP);
    }
    delay_ticks(1000000u);
    xhci_up = 1;
    uart_puts("xhci: running\n");
    return 0;
}

int xhci_bulk_ready(void)
{
    return bulk_out_dci != 0u && bulk_in_dci != 0u;
}

int xhci_bulk_out(const void *data, u16 length)
{
    const u8 *p = (const u8 *)data;
    struct xhci_trb *trb;
    u32 code = 0;
    u32 slot = 0;
    u32 ep = 0;
    u32 residual = 0;

    if (!xhci_up || slot_id == 0 || bulk_out_dci == 0u)
        return -1;
    if (p == 0 || length == 0u || length > sizeof(bulk_buffer))
        return -1;
    for (u16 i = 0; i < length; i++)
        bulk_buffer[i] = p[i];

    if (bulk_out_enq == XHCI_BULK_RING_TRBS - 1u) {
        struct xhci_trb *link = &bulk_out_ring[XHCI_BULK_RING_TRBS - 1u];

        link->control = (link->control & ~1u) | bulk_out_cycle;
        bulk_out_enq = 0;
        bulk_out_cycle ^= 1u;
    }
    trb = &bulk_out_ring[bulk_out_enq];
    trb_set(trb, (u32)bulk_buffer, 0, length,
            (XHCI_TRB_NORMAL << 10) | (1u << 5) | bulk_out_cycle);
    __asm__ volatile("fence" : : : "memory");
    bulk_out_enq++;
    ring_doorbell(slot_id, bulk_out_dci);

    if (event_wait(XHCI_TRB_TRANSFER_EVENT, bulk_out_dci, &slot, &ep,
                   &code, &residual, XHCI_TIMEOUT) != 0)
        return -2;
    if (code != XHCI_CC_SUCCESS && code != XHCI_CC_SHORT_PACKET)
        return -3;
    return 0;
}

int xhci_bulk_in(void *data, u16 length, u16 *actual)
{
    u8 *p = (u8 *)data;
    struct xhci_trb *trb;
    u32 code = 0;
    u32 slot = 0;
    u32 ep = 0;
    u32 residual = 0;
    u16 got;

    if (!xhci_up || slot_id == 0 || bulk_in_dci == 0u)
        return -1;
    if (p == 0 || length == 0u || length > sizeof(bulk_buffer))
        return -1;

    if (!bulk_in_pending) {
        if (bulk_in_enq == XHCI_BULK_RING_TRBS - 1u) {
            struct xhci_trb *link = &bulk_in_ring[XHCI_BULK_RING_TRBS - 1u];

            link->control = (link->control & ~1u) | bulk_in_cycle;
            bulk_in_enq = 0;
            bulk_in_cycle ^= 1u;
        }
        trb = &bulk_in_ring[bulk_in_enq];
        trb_set(trb, (u32)bulk_buffer, 0, length,
                (XHCI_TRB_NORMAL << 10) | (1u << 5) | bulk_in_cycle);
        __asm__ volatile("fence" : : : "memory");
        bulk_in_enq++;
        ring_doorbell(slot_id, bulk_in_dci);
        bulk_in_pending = 1;
    }

    if (event_wait(XHCI_TRB_TRANSFER_EVENT, bulk_in_dci, &slot, &ep,
                   &code, &residual, 0) != 0)
        return 0;
    if (code != XHCI_CC_SUCCESS && code != XHCI_CC_SHORT_PACKET) {
        bulk_in_pending = 0;
        return -1;
    }
    got = (residual > length) ? 0u : (u16)(length - residual);
    if (got > length)
        got = length;
    for (u16 i = 0; i < got; i++)
        p[i] = bulk_buffer[i];
    if (actual != 0)
        *actual = got;
    bulk_in_pending = 0;
    return 1;
}

int xhci_interrupt_in(void *data, u16 length, u16 *actual)
{
    u32 code = 0;
    u32 slot = 0;
    u32 ep = 0;
    u32 residual = 0;
    u16 got;

    if (!xhci_up || slot_id == 0 || intr_dci == 0)
        return -1;
    if (length == 0u || data == 0)
        return -1;
    if (length > 260u)
        length = 260u;

    if (!intr_pending) {
        struct xhci_trb *trb;

        if (intr_enq == XHCI_INTR_RING_TRBS - 1u) {
            struct xhci_trb *link = &intr_ring[XHCI_INTR_RING_TRBS - 1u];

            link->control = (link->control & ~1u) | intr_cycle;
            intr_enq = 0;
            intr_cycle ^= 1u;
        }
        trb = &intr_ring[intr_enq];
        trb_set(trb, (u32)intr_buffer, 0, length,
                (XHCI_TRB_NORMAL << 10) | (1u << 5) | intr_cycle);
        __asm__ volatile("fence" : : : "memory");
        intr_enq++;
        ring_doorbell(slot_id, intr_dci);
        intr_pending = 1;
    }

    if (event_wait(XHCI_TRB_TRANSFER_EVENT, intr_dci, &slot, &ep, &code,
                   &residual, 0) != 0)
        return 0;
    if (ep != intr_dci)
        return 0;
    if (code != XHCI_CC_SUCCESS && code != XHCI_CC_SHORT_PACKET) {
        intr_pending = 0;
        return -1;
    }
    got = (u16)(length - residual);
    if (got > length)
        got = length;
    if (actual != 0)
        *actual = got;
    for (u16 i = 0; i < got; i++)
        ((u8 *)data)[i] = intr_buffer[i];
    intr_pending = 0;
    return 1;
}
