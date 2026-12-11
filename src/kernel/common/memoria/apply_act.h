#ifndef AEVUM_COMMON_SKILL_ACT_H
#define AEVUM_COMMON_SKILL_ACT_H

#include "base_types.h"

/*
 * 动作头：世界 → 油门与方向。
 *
 * 为什么它不接在核的 hidden 上：核的 16 个输入通道讲的全是身体和设备
 * （tick、链路、负载、错误），没有一个字讲树在哪、目标在哪、车多快。
 * 把动作头挂在 hidden 上，它输出的只会是"我累了"的函数，看不见世界。
 *
 * 输入宽度不是固定的：车这一套是 17 个特征，前四路讲方位、距离和目标进度，
 * 其后是左前、正前、右前三路净空——原来只有一个"前面有多空"，撞上之后它
 * 知道刚才不好，却不知道该往哪边让。方向必须在输入里，否则策略层再会算也
 * 学不出绕行。
 */
#define ACT_IN 17
#define ACT_OUT 2
/*
 * 专家表没有固定长度：act.c 里按需 malloc 翻倍，唯一的止境是内存。
 * 这里不再有"最多几个"的常数——那曾经是十六、是 128，都是帽子。
 */

struct act_out {
    mem_fx throttle; /* -1..1 */
    mem_fx steer;    /* -1..1，正为右 */
};

void act_init(void);

/* 吃一拍特征，给一拍动作；同时记下这一拍加过的探索噪声，供下一拍结算。 */
void act_step(const mem_fx *feat, struct act_out *out);

/*
 * 奖励结算：优势 = 本拍奖励 - 该状态的价值 V(s)，再乘资格迹更新权重。
 * 这是带状态基线的 REINFORCE，Δw = lr · (r - V) · e，e 是 γλ 衰减的迹。
 * V 自己也在学，学的是"站在这里大概能拿多少"。
 */
void act_credit(mem_fx reward);
/* 这一趟到头（撞死）：结算那拍时把下一状态价值记零。 */
void act_episode_end(void);
/* 段末结算开关。0（默认）：一拍一结的老账；1：延迟结算并认段末。 */
void act_set_td(mem_u32 on);

mem_u32 act_steps(void);   /* 结算过多少次 */

/* 权重与偏置（ACT_OUT×ACT_IN + ACT_OUT），Q16.16，给落盘用。 */
mem_fx *act_w(void);
mem_fx *act_b(void);

/* 价值头：ACT_IN 个权重 + 1 个偏置，单独落盘。.act 那边是全有或全无，
   多一个数旧权重就整个作废，所以价值不能塞进去。 */
mem_u32 act_experts(void);
/* 输出端宽度：车是 2，换任务就换它。加宽那一步输出一位不变。 */
mem_u32 act_width(void);
/* 输入维数：车是 17，换数据就换它。加宽时旧维原样搬、新维为零。 */
mem_u32 act_nin_of(void);
int act_set_in(mem_u32 n);
/* 整模型存取：一块字节，调用方自己写文件。 */
mem_u32 act_blob_size(void);
mem_u32 act_blob_get(void *out, mem_u32 cap);
int act_blob_set(const void *in, mem_u32 n);
int act_set_width(mem_u32 n);
/* 目标入口：给了目标，这一拍就按误差改；不给就走原来的奖励路径。 */
void act_set_target(const mem_fx *tgt, mem_u32 n);
void act_clear_target(void);
const mem_fx *act_out_vec(void);
void act_grow_to(mem_u32 n);
void act_set_units(mem_u32 n);
mem_u32 act_units(void);
mem_u32 act_unit_cap(void);
void act_set_ugrow(int on);
void act_set_batch(mem_u32 n);
mem_fx act_unit_a(mem_u32 k);
void act_set_aug(mem_u32 n);mem_u32 act_augs(void);
mem_fx act_aug_w(mem_u32 k, mem_u32 i);
/* 分类模式：输出维当类别分数，目标是类别编号。默认关，回归路径不受影响。 */
void act_set_cls(mem_u32 on);
mem_u32 act_cls_on(void);
void act_set_label(mem_u32 k);
void act_clear_label(void);
void act_set_meta(mem_u32 on);
mem_u32 act_meta_on(void);

/*
 * 局面路由：老门控学的是"这拍动作好不好"，两个专家动作头一样时学不出
 * 差别，于是互相等。这条路换成"按特征原型就近认领"——和动作头无关，
 * 分裂出来的新专家立刻在特征空间里占住一片。
 */
void act_set_route(mem_u32 on);
mem_u32 act_route_on(void);
mem_u32 act_route_cnt(mem_u32 e);

/* 自动分裂的闸门：连续多少拍负优势才算"这片学不动"，两次分裂之间隔多久。
   默认 400/4000 等于关着，跑分要它自己长时再挑小。 */
void act_set_split_gate(mem_u32 hold, mem_u32 cool);
/* 长期不被认领的专家让位给当前局面；关掉即只长不换。 */
void act_set_recycle(mem_u32 on);
/* 立刻修剪一次（跳过内部的四千拍闸门），给统一容量口用；规则是同一份。 */
void act_recycle_now(void);
/*
 * 按"这趟成了没有"决定要不要分家。优势是个相对量：价值学准了它自己就
 * 收敛到零，一个撞得很勤的专家照样"没有意外"，永远等不到分裂。成败是
 * 绝对量，撞了就是撞了。
 */
void act_set_split_fail(mem_u32 on);
void act_note_outcome(mem_u32 ok);

/*
 * 专家表整表进出。.act 只装得下"当前那一个"，增长出来的其余专家重启
 * 就没了——可增长性断在这儿。这两个函数把整张表摊平成整数序列，
 * 存到旁边一份 .exps 里，.act 的布局一个字不动。
 */
mem_u32 act_export(mem_fx *out, mem_u32 cap);
mem_u32 act_import(const mem_fx *in, mem_u32 n);
mem_u32 act_expert_rec(void);
mem_u32 act_mature(mem_u32 i, mem_u32 j);

mem_fx *act_v(void);
mem_fx *act_vbias(void);

/* 当前探索噪声幅度，0..1，供读数。 */
mem_fx act_noise_level(void);

/* 诊断用：换一条探索噪声序列。 */
void act_seed_set(mem_u32 s);

#endif
