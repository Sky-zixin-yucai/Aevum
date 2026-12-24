#include "kernel/flow.h"
#include "kernel/virtio_blk.h"
#include "kernel/task.h"
#include "arch/x86/interrupt.h"
#include "config/memory.h"

/*
 * 读盘的分片机：许诺 / 兑现 / 分片 / 环 / 命中。
 *
 * 片池在 PDE 2（8..12 MiB），64 片 × 64 KiB，零 BSS 开销。
 * 片槽按 shard % SHARDS 直接映射：顺序读时每片只读一次，读过的片留在池里，
 * 回头再要就是命中。片与片不共享游标——每片的盘地址由 shard 序号算出，
 * 所以八条请求同时在飞也互不干扰。
 *
 * 需要盘上字节的只有 virtio：它支持多扇区和排队。ATA 是单扇区 PIO，
 * 接进来只会更慢，所以这里不接（flow_open 直接拒）。
 *
 * 注意：片池在 8 MiB，只在内核页目录里加了 PDE 2。用户的地址空间还没有这条，
 * 所以 flow_* 只能在内核上下文（面板页、内核任务）里调用。
 */

#define SHARDS  ((u32)AEVUM_FLOW_SHARDS)
#define SBYTES  ((u32)AEVUM_FLOW_SHARD_BYTES)
#define SSECT   (SBYTES / 512u)                  /* 一片 128 扇区 = 64 KiB */
#define DEPTH   ((u32)VIRTIO_BLK_DEPTH)

static u8 *const pool = (u8 *)AEVUM_FLOW_POOL;

static u32 s_tag[SHARDS];
static u8  s_valid[SHARDS];
static u8  s_pend[SHARDS];
static int s_vslot[DEPTH];      /* virtio 槽位 → 片槽，-1 表示该 virtio 槽空闲 */

static u32 vma_lba;
static u32 vma_sectors;
static u32 served;
static int inited;
static struct flow_stat st;

static void flush_tlb(void)
{
    __asm__ __volatile__("mov %%cr3, %%eax\n\tmov %%eax, %%cr3" ::: "eax", "memory");
}

int flow_init(void)
{
    u32 *pd = (u32 *)AEVUM_KERNEL_PD;
    u32 *pt = (u32 *)AEVUM_FLOW_PT;
    u32 i;

    if (inited)
        return 0;

    /* 页表页 0x1A000：把 8..12 MiB 逐页映射成 present|rw，再挂到 PDE 2。 */
    for (i = 0; i < 1024u; i++)
        pt[i] = (AEVUM_FLOW_POOL + i * 4096u) | 0x3u;
    pd[AEVUM_FLOW_PDE] = AEVUM_FLOW_PT | 0x3u;
    flush_tlb();

    for (i = 0; i < SHARDS; i++) {
        s_tag[i] = 0xFFFFFFFFu;
        s_valid[i] = 0;
        s_pend[i] = 0;
    }
    for (i = 0; i < DEPTH; i++)
        s_vslot[i] = -1;

    vma_lba = 0;
    vma_sectors = 0;
    served = 0;
    st.windows = 0;
    st.shards = 0;
    st.hits = 0;
    st.misses = 0;
    st.depth = DEPTH;
    st.ms = 0;
    st.mb_s = 0;
    st.win_s = 0;
    inited = 1;
    return 0;
}

int flow_open(u32 lba, u32 sectors)
{
    if (!inited && flow_init() != 0)
        return -1;
    if (!virtio_blk_ready())
        return -2;
    if (sectors < SSECT)
        return -3;

    vma_lba = lba;
    vma_sectors = sectors - (sectors % SSECT);   /* 只许整片 */
    served = 0;
    return 0;
}

/* 一个完成：把片上状态从"在飞"改成"已驻留"。 */
static void note_done(int vs)
{
    int sl;

    if (vs < 0 || vs >= (int)DEPTH)
        return;
    sl = s_vslot[vs];
    s_vslot[vs] = -1;
    if (sl < 0 || sl >= (int)SHARDS)
        return;
    s_pend[sl] = 0;
    s_valid[sl] = 1;
}

/* 收一个完成；没有就返回 0。 */
static int drain_one(void)
{
    int vs = -1;

    if (virtio_blk_reap(&vs) != 1)
        return 0;
    note_done(vs);
    return 1;
}

static int wait_shard(u32 shard)
{
    int sl = (int)(shard % SHARDS);
    u32 spins;

    for (spins = 0; spins < 40000000u; spins++) {
        if (s_valid[sl] && s_tag[sl] == shard)
            return 0;
        if (!s_pend[sl] || s_tag[sl] != shard)
            return -1;
        if (!drain_one()) {
            /* 没有新完成就继续等设备，不让出 CPU：这里没有别的活可干。 */
        }
    }
    return -2;
}

/*
 * 发起一片的读。片槽被别人占着就先把它收完再夺；
 * 环满（-4）就先收一个再重发。返回 0 = 已在飞或已驻留，<0 = 真错。
 */
static int launch(u32 shard)
{
    int sl = (int)(shard % SHARDS);
    u32 lba;
    u32 spins;
    int vs;

    if (shard >= vma_sectors / SSECT)
        return -1;
    if (s_valid[sl] && s_tag[sl] == shard)
        return 0;
    if (s_pend[sl] && s_tag[sl] == shard)
        return 0;

    for (spins = 0; s_pend[sl] && spins < 40000000u; spins++)
        (void)drain_one();
    if (s_pend[sl])
        return -2;

    lba = vma_lba + shard * SSECT;
    for (spins = 0; spins < 40000000u; spins++) {
        vs = virtio_blk_submit_read(lba, pool + (u32)sl * SBYTES, SSECT);
        if (vs >= 0)
            break;
        if (vs != -4)
            return -1;
        (void)drain_one();          /* 环满：收一个腾位再发 */
    }
    if (spins >= 40000000u)
        return -2;

    s_tag[sl] = shard;
    s_pend[sl] = 1;
    s_valid[sl] = 0;
    s_vslot[vs] = sl;
    st.shards++;
    return 0;
}

/* 要一片：命中就直接过，缺片就发本人一片 + 后面七片，把环填满八条。 */
static int ensure(u32 shard)
{
    int sl = (int)(shard % SHARDS);
    u32 i;

    if (s_valid[sl] && s_tag[sl] == shard) {
        st.hits++;
        return 0;
    }
    st.misses++;

    if (launch(shard) != 0)
        return -1;
    for (i = 1; i < DEPTH; i++)
        (void)launch(shard + i);        /* 预读：失败了不影响本人这一片 */
    return wait_shard(shard);
}

int flow_take(const u8 **win)
{
    u32 w, off, shard;
    int sl, rc;

    if (!inited)
        return -1;
    if (win == 0)
        return -1;
    if (vma_sectors == 0u)
        return -1;

    w = served;
    off = w * FLOW_WIN_BYTES;
    if (off + FLOW_WIN_BYTES > vma_sectors * 512u - 0u)
        return 1;               /* 到头 */

    shard = off / SBYTES;
    rc = ensure(shard);
    if (rc != 0)
        return rc;

    sl = (int)(shard % SHARDS);
    *win = pool + (u32)sl * SBYTES + (off % SBYTES);
    served++;
    st.windows++;
    return 0;
}

const struct flow_stat *flow_stats(void)
{
    return &st;
}

/*
 * 顺序读 mb MiB，全程走 flow_take：要窗、缺片读、命中给指针。
 * 时间用 PIT 100 Hz tick（10 ms 粒度），所以读数取 64 MiB 这种量级才有意义。
 */
int flow_bench(u32 mb)
{
    u32 sectors, wins, i, t0, t1, hz, ms, kb;
    u64 cap;
    int rc = 0;

    if (mb == 0u)
        mb = 1u;
    sectors = mb * 2048u;               /* 1 MiB = 2048 扇区 */

    cap = virtio_blk_capacity();
    if ((u64)sectors > cap)
        sectors = (u32)cap;
    if (flow_open(0u, sectors) != 0)
        return -1;

    st.windows = 0;
    st.shards = 0;
    st.hits = 0;
    st.misses = 0;

    hz = interrupt_tick_hz();
    if (hz == 0u)
        hz = 100u;

    wins = (vma_sectors * 512u) / FLOW_WIN_BYTES;
    t0 = task_tick_total();
    for (i = 0; i < wins; i++) {
        const u8 *w = 0;
        if (flow_take(&w) != 0)
            break;
    }
    t1 = task_tick_total();

    ms = (t1 - t0) * 1000u / hz;
    if (ms == 0u)
        ms = 1u;

    st.ms = ms;
    kb = (st.windows * FLOW_WIN_BYTES) / 1024u;
    st.mb_s = (kb * 1000u) / ms / 1024u;
    st.win_s = (st.windows * 1000u) / ms;
    return rc;
}
