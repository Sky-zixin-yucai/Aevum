#ifndef AEVUM_COMMON_SKILL_ACT_H
#define AEVUM_COMMON_SKILL_ACT_H

#include "mem_types.h"

/*
 * 动作头：世界 → 油门与方向。
 *
 * 为什么它不接在核的 hidden 上：核的 16 个输入通道讲的全是身体和设备
 * （tick、链路、负载、错误），没有一个字讲树在哪、目标在哪、车多快。
 * 把动作头挂在 hidden 上，它输出的只会是"我累了"的函数，看不见世界。
 *
 * 十一个特征，前四个之后是左前、正前、右前三路净空——原来只有一个
 * "前面有多空"，撞上之后它知道刚才不好，却不知道该往哪边让。方向必须
 * 在输入里，否则策略层再会算也学不出绕行。
 */
#define ACT_IN 15
#define ACT_OUT 2

struct act_out {
    mem_fx throttle; /* -1..1 */
    mem_fx steer;    /* -1..1，正为右 */
};

void act_init(void);

/* 吃一拍特征，给一拍动作；同时记下这一拍加过的探索噪声，供下一拍结算。 */
void act_step(const mem_fx feat[ACT_IN], struct act_out *out);

/*
 * 奖励结算：优势 = 本拍奖励 - 该状态的价值 V(s)，再乘资格迹更新权重。
 * 这是带状态基线的 REINFORCE，Δw = lr · (r - V) · e，e 是 γλ 衰减的迹。
 * V 自己也在学，学的是"站在这里大概能拿多少"。
 */
void act_credit(mem_fx reward);

mem_u32 act_steps(void);   /* 结算过多少次 */

/* 权重与偏置（2×11 + 2），Q16.16，给落盘用。 */
mem_fx *act_w(void);
mem_fx *act_b(void);

/* 价值头：11 个权重 + 1 个偏置，单独落盘。.act 那边是全有或全无，
   多一个数旧权重就整个作废，所以价值不能塞进去。 */
mem_u32 act_experts(void);
void act_grow_to(mem_u32 n);

mem_fx *act_v(void);
mem_fx *act_vbias(void);

/* 当前探索噪声幅度，0..1，供读数。 */
mem_fx act_noise_level(void);

/* 诊断用：换一条探索噪声序列。 */
void act_seed_set(mem_u32 s);

#endif
