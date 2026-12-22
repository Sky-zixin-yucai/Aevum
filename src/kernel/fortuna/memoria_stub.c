/*
 * 语言核与思考环在内核里的"没有"。
 *
 * 主干统一之后，ring.c 一件东西就兼了快照这件事：mem_checkpoint 里要问
 * bp_size() / bp_get() 拿语言网那一段，mem_checkpoint_bytes 与 restore
 * 还要问 mem_think_size() 拿思考环那一段。可内核镜像本来就不带语言核
 * （Makefile 的 MEMORIA_SRCS 只有 ring、project_math、score_predict），
 * 板子上也没有思考环的位置——于是这几个口没人给实现，整条链就链不上。
 *
 * 这里把"没有"写成确定的实现，而不是靠链接器沉默：
 *   bp_*        语言网尺寸恒 0 → 快照里段 1 只有行为网，不写语言那段；
 *   mem_think_* 思考环尺寸恒 0 → 快照里干脆没有段 6，读老件时那段被跳过。
 *
 * 这样内核自己写出来的件与主机侧生成的行为件是同一个结构：
 *   头 + 段1(行为网) + 段2(工作记忆) + 段3(可塑性) + 段5(学习参数)
 * 也说明一件事：想把语言搬进来，要动的不是这里，是往 MEMORIA_SRCS 里
 * 真编 lang.c —— 这个文件替不了那个决定，只是把当前决定写清楚。
 */
#include "base_types.h"

/* 语言网的三个口：定义在 lang.c，内核不编它。 */
mem_u32 bp_size(void)
{
    return 0u;
}

mem_u32 bp_get(void *out, mem_u32 cap)
{
    (void)out;
    (void)cap;
    return 0u;
}

/* 思考环的三个口：定义在 think.c，板子不编它。
   尺寸归零的连带效果是 mem_checkpoint_bytes() 里也不再为它留位置。 */
mem_u32 mem_think_size(void)
{
    return 0u;
}

mem_u32 mem_think_get(mem_fx *buf, mem_u32 cap)
{
    (void)buf;
    (void)cap;
    return 0u;
}

mem_u32 mem_think_set(const mem_fx *buf, mem_u32 n)
{
    (void)buf;
    (void)n;
    return 0u;
}
