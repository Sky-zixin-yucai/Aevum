#ifndef AEVUM_COMMON_SKILL_BP_H
#define AEVUM_COMMON_SKILL_BP_H

#include "mem_types.h"

/*
 * 字节级前馈网络：BP_CTX 个历史字节 → 每个字节 32 维向量并叠加位置
 * → 单头注意力选出这一窗该看哪里 → 末位与全窗平均拼成 64 维
 * → 256 个隐藏单元 → 256 路分数。
 *
 * 和 act 的分工：act 是"当下这一拍该怎么动"，只更新最后一层，误差不回头；
 * 这一层专做"下一个字节是什么"，误差一路传回 embedding 与注意力表。
 *
 * 全部 Q20 定点，单核顺序跑，没有批、没有第三方库。
 */
#include "att.h"

#define BP_CTX ATT_CTX
#define BP_EMB ATT_DIM
#define BP_HID 256
#define BP_OUT 256

/* 输入宽度：注意力给出末位与均值两份。 */
#define BP_IN ATT_OUT

void bp_init(void);

/* 一步训练：ctx 是最近 BP_CTX 个字节（越靠后越新），target 是要猜的下一个。
 * 返回交叉熵的千分比（0..5000），调用方自己累计。 */
int bp_train(const unsigned char *ctx, unsigned char target);
/*
 * 一窗多题：窗里末尾 span 个位置各猜一次下一位，前向一次，梯度攒齐回传一次。
 * targets[k] 是位置 BP_CTX-span+k 的下一位。返回末位那道题的损失。
 */
int bp_train_span(const unsigned char *ctx, const unsigned char *targets,
                  int span);

/* 只前向，不改权重。返回 BP_OUT 路分数，Q16.16。 */
const mem_fx *bp_forward(const unsigned char *ctx);

/* 从分数里挑一个字节。temp_q 是温度（65536 为 1.0），topk 为 0 表示不截断。 */
unsigned int bp_pick(const mem_fx *score, int temp_q, unsigned int topk);

/* 学习率，Q16 定点；按训练步数自动衰减到下限。 */
void bp_set_lr(mem_fx lr);
mem_u32 bp_steps(void);
/* 头几步把分数与权重打出来，定位"为什么不学"用；平时不开。 */
void bp_set_diag(int on);

/* 整模型存取：一块字节，调用方自己写文件。 */
mem_u32 bp_size(void);
mem_u32 bp_get(void *out, mem_u32 cap);
int bp_set(const void *in, mem_u32 n);

#endif
