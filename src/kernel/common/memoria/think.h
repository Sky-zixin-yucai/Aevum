#ifndef AEVUM_COMMON_MEMORIA_THINK_H
#define AEVUM_COMMON_MEMORIA_THINK_H

/*
 * 3 号之前的"无限思考"：内核后台一直在想的那个环。
 *
 * 它不吃语料、不等训练、不靠离线批。每走一步就是：
 *   世界这一拍的几个标量 + 上一步的想法        → 拼成本步的输入
 *   48 个子核（每个带自己的滞后）过一遍输入    → 未压平的子核响应
 *   子核响应按滞后分 Q/K/V 三份，V→K→Q 依次接  → 2 号 网络层（LAG）
 *   末段的 V 就是这一步的"想法"
 *   想法回灌进下一步的输入                      → 循环不闭合也停不下来
 *
 * 权重是这套环自己的，与行为核的三值网络不共用；同一条可塑性开关管它。
 * 它现在只把想法交出来，说什么由后面那一层决定——嘴环已删，位置空着。
 */
#include "base_types.h"

#define MEM_THINK_DIM   16u   /* 想法的宽度，与 MEM_DIM 同宽 */
#define MEM_THINK_WORLD  8u   /* 每拍从世界拿进来的标量个数 */
#define MEM_THINK_IN   (MEM_THINK_WORLD + MEM_THINK_DIM)

/* 一次性的随机小初值：能自行挑一个；也可以从权重件里恢复。 */
void mem_think_seed(void);

/* 把这一拍的世界写进来；不足 8 个按 0 补齐，超出截断。 */
void mem_think_feed(const mem_fx *world, mem_u32 n);

/* 无限思考：跑 steps 步。返回后 mem_think_last() 是最后一步的想法。 */
void mem_think_run(mem_u32 steps);

/* 最近一步的想法，MEM_THINK_DIM 维，只读。 */
const mem_fx *mem_think_last(void);

/* 已经想过的步数（自进程启动起）。 */
mem_u32 mem_think_steps(void);

/* 导出/装载：把整套环的权重按顺序搬出去、搬回来，头里只放字节数。 */
mem_u32 mem_think_size(void);
mem_u32 mem_think_get(mem_fx *buf, mem_u32 cap);
mem_u32 mem_think_set(const mem_fx *buf, mem_u32 n);

/*
 * 读出：想法 → 字。
 *
 * 表由调用者给（driver 从词表读进来），行权重 th_ow 是这一层自己的：
 * 每说出一个字，就按当时的想法把那行往想法方向推一点。字是它按分数挑的，
 * 没有任何固定顺序，也不是从语料里按 n-gram 排出来的。
 */
void mem_think_vocab(const char **tok, mem_u32 n);
mem_u32 mem_think_ntok(void);

/*
 * 一句话的字数区间：50 到 100。
 *
 * 定在这里而不是由调用方随手写 24：说得太短，两句三字也能被文法收尾判成
 * "完整"，奖励就全被这种碎片领走——表上学的不是"把话说完"，是"赶紧收口"。
 * 下限放在这里，说、判两端读的是同一个数。
 */
#define MEM_THINK_SAY_MIN 50u
#define MEM_THINK_SAY_MAX 100u

/* 说一句：从想法挑 ntok 个字，写进 out（最多 cap 字节）。返回写出的字节数。
   少于 MEM_THINK_SAY_MIN 个字时不收口：想法再没劲也得凑够下限才允许停。 */
mem_u32 mem_think_say(char *out, mem_u32 cap, mem_u32 ntok);

/* 听见一句：把这句话里认得的词压成一组世界偏置，往后几步慢慢退掉。 */
void mem_think_heard(const char *text);

/* 语言前向的签名（8 维）：同一份耳偏置的位置，语言算出来的意思直接当"听见"。 */
void mem_think_lang(const mem_fx *sig, mem_u32 n);

/*
 * 按奖励改字：刚说出去的那一串，正分往想法方向推、负分推离。
 * 改的是它自己的读出分数表，不是语料统计。
 */
void mem_think_reward(mem_i32 sign);

/*
 * 文法奖惩：一句里每个位置一个判定，1 落在允许类、2 第一个破格、0 破格后不判。
 * 增益 +250 / −600，能收尾（finish）每行再补 900/ok。打的是同一张读出表。
 */
void mem_think_gram_reward(const unsigned char *kind, mem_u32 n, mem_i32 finish);
void mem_think_gram_tally(mem_u32 *pos, mem_u32 *neg);
/* 清空读出表（只清这张表，不碰想法与池子）：给 --fresh 用。 */
void mem_think_fresh(void);

/*
 * 计分卡片：选字用的那张表（点积分数）这一拍的前 k 名，
 * 每名带上"它最近被奖励的方向"。这就是奖励看得见的地方。
 */
mem_u32 mem_think_top(mem_u32 *idx, mem_i64 *sc, mem_i32 *mk, mem_u32 k);
void mem_think_reward_tally(mem_u32 *pos, mem_u32 *neg);
/* 一本总账：人为 + 文法合起来（都改同一张读出表）。 */
void mem_think_reward_all(mem_u32 *pos, mem_u32 *neg);

/* 刚刚说出去的那一串字号（奖励打的就是它们），每项带被奖励的方向。 */
mem_u32 mem_think_said(mem_u32 *idx, mem_i32 *mk, mem_u32 k);

#endif
