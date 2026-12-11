#ifndef AEVUM_COMMON_SKILL_TG_H
#define AEVUM_COMMON_SKILL_TG_H

#include <stddef.h>

#include "base_types.h"

/*
 * 三元字表：还是只数，不训练。
 *
 * 存法是把 (前一个字, 当前字) 压成一个桶，桶里按出现顺序摆后继字的 id。
 * 不预先合并、不排序——一段平均十几条，评估时顺手数一遍比排序便宜得多，
 * 也省掉一份合并后的副本。整张表就是"谁后面跟过谁"的原始流水。
 */

typedef struct tg tg;

tg *tg_new(unsigned int vocab);
void tg_free(tg *t);

/* 一遍建表：ids 是字 id 流。失败返回 0。 */
int tg_build(tg *t, const unsigned short *ids, size_t n);

/* (a,b) 的后继段，*len 拿到长度。没有就返回 NULL、*len=0。 */
const unsigned short *tg_row(const tg *t, unsigned int a, unsigned int b,
                             unsigned int *len);

/* 段里 c 出现过几次。 */
unsigned int tg_hit(const unsigned short *row, unsigned int len,
                    unsigned int c);

unsigned int tg_vocab(const tg *t);
unsigned long long tg_total(const tg *t);

#endif
