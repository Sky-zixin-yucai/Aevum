#ifndef AEVUM_COMMON_SKILL_BG_H
#define AEVUM_COMMON_SKILL_BG_H

#include <stddef.h>

#include "base_types.h"

/*
 * 字对计数表：不训练，只数。
 *
 * 网络在留出上停在 6.7 nat，比一张数过一遍的字对表（4.7）还差两 nat，
 * 说明它没把"上一个字"这层关系压进权重。这张表不抢网络的活：它只把
 * 自己算出的对数概率当作加法偏置，垫在输出分数下面；网络要学的是
 * 表解释不掉的那部分。没有乘法、没有归一化，就是一路加。
 */

typedef struct bg bg;

/* 数表：ids 是字 id 流，n 是长度，vocab 是词表宽度。失败返回 0。 */
int bg_build(bg *t, const unsigned short *ids, size_t n, unsigned int vocab);

bg *bg_new(unsigned int vocab);
void bg_free(bg *t);

/* 落盘/读盘。魔数不符或宽度不一致一律拒收，不猜。 */
int bg_save(const bg *t, const char *path);
bg *bg_load(const char *path);

/*
 * 把偏置写进 out[0..vocab)，Q20。只看 ctx[base-1] 这一个字。
 * 没见过的后继给一个固定的下限，不参与竞争，也不至于让 softmax 除零。
 */
void bg_bias(const bg *t, const unsigned short *ctx, int base, mem_fx *out);

unsigned int bg_vocab(const bg *t);

/* 偏置的份量：1.0 是两个分布直接相乘，低于 1 是往网络那边让。 */
void bg_set_weight(double w);

#endif
