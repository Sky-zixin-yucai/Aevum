#ifndef AEVUM_COMMON_SKILL_ATT_H
#define AEVUM_COMMON_SKILL_ATT_H

#include "base_types.h"

/*
 * 单头缩放点积注意力。输入 ctx 个位置的向量，输出末尾 ATT_TAIL 个位置
 * 各自的落点向量，拼成 ATT_OUT 维。
 *
 * 早先版本输出"末位 + 全窗均值"两项。均值把 128 个位置的先后抹平，
 * 下一个字节恰恰依赖最近几个字节的顺序，所以那版的上下文贡献实测是零。
 * 改成取末尾几位的落点，顺序才留在向量里。
 *
 * 和 bp 的分工：bp 负责"这一拍该猜哪个字节"，att 只负责"这 ctx 个位置
 * 里，每个位置该看其他位置的哪些东西"。att 不认识字节，也不产生分数，
 * 只把一行向量变成另一行。bp 调它，它不知道 bp 存在。
 *
 * 为什么要有这一层：固定拼接把"第 3 个字节和第 31 个字节的关系"写死在
 * 权重里，学不了；注意力让"看哪里"变成可训练的东西，位置关系才可能被学到。
 *
 * 全部 Q20 定点，矩阵乘单核顺序跑。softmax 与它的反传用 double，
 * 因为要对数域做减法，定点做不了；每步只有 ctx×ctx 次，不影响整体。
 */
#ifndef ATT_CTX
#define ATT_CTX 64
#endif
/* 宽度可由外部覆盖：-DATT_DIM=128 编一份宽的，默认 64 的老档不动。 */
#ifndef ATT_DIM
#define ATT_DIM 64
#endif
#define ATT_TAIL 8
#define ATT_OUT (ATT_TAIL * ATT_DIM)

void att_init(void);
void att_free(void);

/* x 是 ATT_CTX × ATT_DIM 的 Q20 向量，按行连续存放。 */
void att_forward(const mem_fx *x);

/*
 * 梯度不再直接传进来，而是按"取哪几个位置"累加：
 * 一次前向可以服务多个预测位置，各自把自己那 8 位的梯度加进同一份缓冲，
 * 最后统一回传一次——同一窗里多个位置要更新的其实是同一批权重，
 * 分开回传等于把学习率乘上位置数。
 */
void att_dy_clear(void);
void att_dy_add(int base, const mem_fx *dy8);
void att_backward(void);

/* 全窗落点，ATT_CTX × ATT_DIM。base 落在末尾哪一位由调用方决定。 */
const mem_fx *att_pos(void);

/* 末尾 ATT_TAIL 个位置的落点，ATT_OUT 维。只有 base 取末位时才是这个。 */
const mem_fx *att_out(void);

/* 回传给输入的梯度，ATT_CTX × ATT_DIM。必须在 att_backward 之后读。 */
const mem_fx *att_dx(void);

void att_set_lr(mem_fx lr);

mem_u32 att_size(void);
mem_u32 att_get(void *out, mem_u32 cap);
int att_set(const void *in, mem_u32 n);

#endif
