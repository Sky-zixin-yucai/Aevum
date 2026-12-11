#ifndef AEVUM_COMMON_MEMORIA_MEM_HEALTH_H
#define AEVUM_COMMON_MEMORIA_MEM_HEALTH_H

#include "base_types.h"
#include "base_weights.h"

/*
 * Memoria 体检。只读。
 *
 * 它把 mem_weights 里几组决定行为最后一公里的矩阵抄成一小组标量，再和
 * 阈值比一下：不写核心状态、不改任何权重、不参与状态选择。所以它可以在
 * 任意步调用，也可以在检查点旁边另存一份，用来回滚"长歪了"的那一版。
 *
 * 为什么单独成块而不是塞进 mem_report：报告是每步都要用的活量，体检是隔
 * 很久看一次的死量。混在一起会让报告的结构被体检指标拖着反复变。
 */

#define MEM_HEALTH_MAGIC 0x4C48434Du   /* "MCHL" */
#define MEM_HEALTH_VERSION 1u

/*
 * 阈值。写在这里是为了让宿主测试和内核看到同一组数，改一处两边一起动。
 *
 * SAT        单个参数到 0.9 且这类参数占比过线：读出层正在往饱和滑。
 * ROW_FLAT   某一行 L1 掉到底：这一行的驱动被压成常数，不再区分输入。
 * ROW_HOT    某一行 L1 涨到天上：同样失去区分度，只是从另一边。
 * DRIFT      读出层离开先验太远：可塑性已经把它带出可解释范围。
 * DARK       某一层能量接近零：这一层实际已经不工作了。
 * SHAPE      units/hid 越界：结构被写坏，后面的数都不必看了。
 */
#define MEM_HEALTH_SAT_LEVEL   ((mem_fx)(MEM_FX_ONE * 9 / 10))
#define MEM_HEALTH_SAT_PERMIL  50u                       /* 5% */
#define MEM_HEALTH_ROW_L1_MIN  ((mem_fx)(MEM_FX_ONE / 4))
#define MEM_HEALTH_ROW_L1_MAX  ((mem_fx)(MEM_FX_ONE * 24))
#define MEM_HEALTH_DRIFT_MAX   ((mem_fx)(MEM_FX_ONE * 3 / 5))
#define MEM_HEALTH_ENERGY_DARK ((mem_fx)(MEM_FX_ONE / 64))

#define MEM_HEALTH_F_SAT       (1u << 0)
#define MEM_HEALTH_F_ROW_FLAT  (1u << 1)
#define MEM_HEALTH_F_ROW_HOT   (1u << 2)
#define MEM_HEALTH_F_DRIFT     (1u << 3)
#define MEM_HEALTH_F_DARK      (1u << 4)
#define MEM_HEALTH_F_SHAPE     (1u << 5)

struct mem_health {
    mem_u32 steps;
    mem_u32 units;
    mem_u32 hid;

    /* 嵌入、平衡器、读出三组的幅度统计（不含 hidden 内部权重） */
    mem_fx  w_abs_mean;
    mem_fx  w_abs_max;
    mem_u32 w_cnt;
    mem_u32 w_sat_cnt;

    /* 读出层每一行的 L1，1.0 == MEM_FX_ONE */
    mem_fx  row_l1_min;
    mem_fx  row_l1_max;

    /* 借自可塑性层的活量 */
    mem_fx  drift;
    mem_fx  habituation;

    /* 借自最近一次报告 */
    mem_fx  density;
    mem_fx  energy_min;
    mem_fx  energy_max;

    mem_u32 flags;
};

/* 读一次，不改任何东西。 */
void mem_health_probe(struct mem_health *out);

/* 位标转名字，给日志用；越界返回 "?"。 */
const char *mem_health_flag_name(unsigned int bit);

/*
 * 落盘。和主检查点分开：主检查点只装权重，语义干净；体检块装的是对某一
 * 时刻的判断，尺寸稳定，不随生长变化，也不参与恢复。
 */
struct mem_health_head {
    mem_u32 magic;
    mem_u32 version;
    mem_u32 bytes;
    mem_u32 crc;
};

#define MEM_HEALTH_BYTES ((mem_u32)(sizeof(struct mem_health_head) + \
                                    sizeof(struct mem_health)))

mem_u32 mem_health_bytes(void);

/* 存一份给定的快照（调用方先 probe 再 save，也可以存一份旧快照做对照）。 */
mem_u32 mem_health_save(const struct mem_health *h, void *dst, mem_u32 cap);

/* 读回一份快照；0 成功，-1 表示尺寸、魔数、版本或 CRC 不符。 */
int mem_health_load(const void *src, mem_u32 len, struct mem_health *out);

#endif
