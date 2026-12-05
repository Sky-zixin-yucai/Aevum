#include "mem_health.h"

#include "memoria.h"

/*
 * 体检的实现只有一件事：把三组矩阵扫一遍，攒几个标量，和阈值比一下。
 *
 * 覆盖面定在嵌入（in_w/in_b）、平衡器（tri_*）、读出（out_w/out_b）三组，
 * 不扫 hidden 内部的 w1/w2。理由是那部分的正确性已经由"生长前后函数等价"
 * 的测试锁住，而这三组直接决定"同样的输入还给不给同样的驱动"，行为歪掉时
 * 最先坏在这里。
 */

struct acc {
    mem_i64 sum;
    mem_fx mx;
    mem_u32 n;
    mem_u32 sat;
};

static void acc_zero(struct acc *a)
{
    a->sum = 0;
    a->mx = 0;
    a->n = 0;
    a->sat = 0;
}

static void acc_one(struct acc *a, mem_fx v)
{
    mem_fx m = mem_abs(v);

    a->sum += (mem_i64)m;
    a->n++;
    if (m > a->mx)
        a->mx = m;
    if (m >= MEM_HEALTH_SAT_LEVEL)
        a->sat++;
}

static void acc_row(struct acc *a, const mem_fx *row, mem_u32 n)
{
    mem_u32 i;

    for (i = 0; i < n; i++)
        acc_one(a, row[i]);
}

void mem_health_probe(struct mem_health *out)
{
    const struct mem_weights *w = mem_weights_get();
    const struct mem_report *r = mem_last_report();
    const struct mem_plasticity *p = mem_plasticity_get();
    struct acc a;
    mem_u32 out_sat = 0;
    mem_u32 out_cnt = 0;
    mem_fx l1_min = 0;
    mem_fx l1_max = 0;
    mem_fx e_min = 0;
    mem_fx e_max = 0;
    mem_u32 i;
    mem_u32 j;

    if (out == 0)
        return;

    acc_zero(&a);

    for (i = 0; i < MEM_DIM; i++)
        acc_row(&a, w->in_w[i], MEM_IN_WIDTH);
    acc_row(&a, w->in_b, MEM_DIM);

    for (i = 0; i < 3; i++) {
        for (j = 0; j < MEM_DIM; j++)
            acc_row(&a, w->tri_w[i][j], MEM_DIM);
        acc_row(&a, w->tri_b[i], MEM_DIM);
        acc_one(&a, w->tri_gate[i]);
    }

    /*
     * 读出层单独记饱和：它是唯一被 Hebbian 改写的部分，其余三组的偏置在
     * 先验里本来就是 1.0，算进饱和只会一直误报。L1 直接按 Q16.16 累加，
     * 不再移位——移了就把 0..1 的行压成 0。
     */
    for (i = 0; i < MEM_DRIVES; i++) {
        mem_i64 l1 = 0;

        for (j = 0; j < MEM_DIM; j++) {
            mem_fx v = w->out_w[i][j];
            mem_fx m = mem_abs(v);

            l1 += (mem_i64)m;
            acc_one(&a, v);
            out_cnt++;
            if (m >= MEM_HEALTH_SAT_LEVEL)
                out_sat++;
        }
        if (i == 0 || l1 < (mem_i64)l1_min)
            l1_min = (mem_fx)mem_sat(l1);
        if (l1 > (mem_i64)l1_max)
            l1_max = (mem_fx)mem_sat(l1);
    }
    acc_row(&a, w->out_b, MEM_DRIVES);

    for (i = 0; i < MEM_DEPTHS; i++) {
        if (i == 0 || r->energy[i] < e_min)
            e_min = r->energy[i];
        if (r->energy[i] > e_max)
            e_max = r->energy[i];
    }

    out->steps = r->steps;
    out->units = w->units;
    out->hid = w->hid;

    out->w_cnt = a.n;
    out->w_sat_cnt = out_sat;
    out->w_abs_mean = a.n ? (mem_fx)mem_sat(a.sum / (mem_i64)a.n) : 0;
    out->w_abs_max = a.mx;
    out->row_l1_min = l1_min;
    out->row_l1_max = l1_max;

    out->drift = p->drift;
    out->habituation = p->habituation;
    out->density = r->density;
    out->energy_min = e_min;
    out->energy_max = e_max;

    out->flags = 0;
    if (out_cnt != 0u &&
        (mem_u64)out_sat * 1000u >= (mem_u64)out_cnt *
                                        (mem_u64)MEM_HEALTH_SAT_PERMIL)
        out->flags |= MEM_HEALTH_F_SAT;
    if (l1_min < MEM_HEALTH_ROW_L1_MIN)
        out->flags |= MEM_HEALTH_F_ROW_FLAT;
    if (l1_max > MEM_HEALTH_ROW_L1_MAX)
        out->flags |= MEM_HEALTH_F_ROW_HOT;
    if (p->drift > MEM_HEALTH_DRIFT_MAX)
        out->flags |= MEM_HEALTH_F_DRIFT;
    if (e_min < MEM_HEALTH_ENERGY_DARK)
        out->flags |= MEM_HEALTH_F_DARK;
    if (w->units == 0u || w->units > MEM_UNITS_MAX ||
        w->hid < MEM_HID || w->hid > MEM_HID_MAX)
        out->flags |= MEM_HEALTH_F_SHAPE;
}

const char *mem_health_flag_name(unsigned int bit)
{
    switch (bit) {
    case 0: return "sat";
    case 1: return "row_flat";
    case 2: return "row_hot";
    case 3: return "drift";
    case 4: return "dark";
    case 5: return "shape";
    default: return "?";
    }
}

mem_u32 mem_health_bytes(void)
{
    return MEM_HEALTH_BYTES;
}

mem_u32 mem_health_save(const struct mem_health *h, void *dst, mem_u32 cap)
{
    struct mem_health_head head;
    unsigned char *p = (unsigned char *)dst;
    mem_u32 bytes = (mem_u32)sizeof(struct mem_health);
    mem_u32 i;

    if (h == 0 || dst == 0 || cap < MEM_HEALTH_BYTES)
        return 0;

    head.magic = MEM_HEALTH_MAGIC;
    head.version = MEM_HEALTH_VERSION;
    head.bytes = bytes;
    head.crc = mem_crc32(h, bytes);

    for (i = 0; i < (mem_u32)sizeof(head); i++)
        p[i] = ((const unsigned char *)&head)[i];
    for (i = 0; i < bytes; i++)
        p[sizeof(head) + i] = ((const unsigned char *)h)[i];

    return MEM_HEALTH_BYTES;
}

int mem_health_load(const void *src, mem_u32 len, struct mem_health *out)
{
    struct mem_health_head head;
    const unsigned char *p = (const unsigned char *)src;
    mem_u32 i;

    if (src == 0 || out == 0 || len < MEM_HEALTH_BYTES)
        return -1;

    for (i = 0; i < (mem_u32)sizeof(head); i++)
        ((unsigned char *)&head)[i] = p[i];

    if (head.magic != MEM_HEALTH_MAGIC || head.version != MEM_HEALTH_VERSION ||
        head.bytes != (mem_u32)sizeof(struct mem_health))
        return -1;
    if (mem_crc32(p + sizeof(head), head.bytes) != head.crc)
        return -1;

    for (i = 0; i < head.bytes; i++)
        ((unsigned char *)out)[i] = p[sizeof(head) + i];

    return 0;
}
