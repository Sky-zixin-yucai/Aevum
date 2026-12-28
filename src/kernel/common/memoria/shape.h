#ifndef AEVUM_COMMON_SHAPE_H
#define AEVUM_COMMON_SHAPE_H

/*
 * 形状的唯一来源。
 *
 * 以前这里不是一处。lang_att.h 有 ATT_DIM/ATT_CTX，lang.h 有 BP_HID/
 * BP_VOCAB/BP_LAYER/BP_HEAD，build.ps1 又用 -D 传一遍。三处的默认值
 * 没有一个是 gpt2：默认是 64 宽 / 256 隐层 / 9 层 / 1 头 / 16384 词表。
 *
 * 于是形状不靠"写"决定，靠"这一次编译有没有记得传 -D"决定。漏传不会
 * 报错，编出来照样能跑，只是它悄悄退回了老形状：加载 gpt2 权重时被
 * bp_set 判形状不符；更坏的是那一步要是没判住，就按 128 宽去切
 * 768 宽的字节目，静默读进一份错的权重，然后在语料上算出 10.2 的 nats。
 *
 * 所以改成：形状不许用 -D 传数值，只能报档名。
 *   -DAEVUM_SHAPE_GPT2   gpt2-small，能直接吃官方权重
 *   -DAEVUM_SHAPE_STD    256 宽那套，自己从零训的
 *   -DAEVUM_SHAPE_TINY   128 宽 / 3328 隐层那个 12M 小车
 *
 * 不报档名就编译失败。要改形状，改这一个文件、升版本号，别处不碰。
 * 版本号同时写进 .state 头（BPOH_ver 与各形状字段），落盘的件自己说清
 * 自己是哪一档，跨进程也不用猜。
 */

#if defined(ATT_DIM) || defined(ATT_CTX) || defined(BP_HID) || \
    defined(BP_VOCAB) || defined(BP_LAYER) || defined(BP_HEAD) || defined(BP_FF)
#error "形状不许用 -D 传数值，只能报档名：-DAEVUM_SHAPE_GPT2 / -DAEVUM_SHAPE_STD / -DAEVUM_SHAPE_TINY（见 shape.h）"
#endif

#if defined(AEVUM_SHAPE_GPT2)

/*
 * gpt2-small 原样。判据是可测的：按这一档导出的权重段 sha 必须等于
 * 官方 model.safetensors 里对应的那几张表。
 * wpe 只有 64 行，扩位置编码属于改形状，改这里并升版本号。
 */
#define AEVUM_SHAPE_VER   3u
#define AEVUM_SHAPE_NAME  "gpt2"
#define ATT_DIM           768
#define ATT_CTX           64
#define BP_HID            1024
#define BP_VOCAB          50257
#define BP_LAYER          12
#define BP_HEAD           12
#define BP_FF             (4 * ATT_DIM)

#elif defined(AEVUM_SHAPE_STD)

/* 自己从零训的那套：256 宽、9 层、单头整宽、前馈 4 倍。 */
#define AEVUM_SHAPE_VER   2u
#define AEVUM_SHAPE_NAME  "std256"
#define ATT_DIM           256
#define ATT_CTX           64
#define BP_HID            1024
#define BP_VOCAB          50257
#define BP_LAYER          9
#define BP_HEAD           1
#define BP_FF             (4 * ATT_DIM)

#elif defined(AEVUM_SHAPE_TINY)

/*
 * 12M 小车：128 宽、3328 隐层、9 层（3 单元 x 3 子网）、卷积子核那套。
 * train12m 与 driver 的行为网走这一档。它和 gpt2 不是同一个形状，
 * 也不能互读 .state——这点别指望，两档就是两档。
 */
#define AEVUM_SHAPE_VER   1u
#define AEVUM_SHAPE_NAME  "tiny12m"
#define ATT_DIM           128
#define ATT_CTX           64
#define BP_HID            3328
#define BP_VOCAB          50257
#define BP_LAYER          9
#define BP_HEAD           1
#define BP_FF             (4 * ATT_DIM)

#elif defined(AEVUM_SHAPE_LEGACY)

/*
 * 老核与桥沿用的那一档：64 宽、256 隐层、9 层、单头，词表 50257。
 * 这是 shape.h 出现之前的"默认值"——以前靠 -DBP_VOCAB=50257 在命令行
 * 补上词表，其余全吃默认。现在把那个组合也收成有名字的一档，
 * 免得 board/driver 的形状随默认值改动而悄悄换掉。
 */
#define AEVUM_SHAPE_VER   4u
#define AEVUM_SHAPE_NAME  "legacy"
#define ATT_DIM           64
#define ATT_CTX           64
#define BP_HID            256
#define BP_VOCAB          50257
#define BP_LAYER          9
#define BP_HEAD           1
#define BP_FF             (4 * ATT_DIM)

#elif defined(AEVUM_SHAPE_SELFTEST)

/*
 * 只给落盘容器自检用：8 宽 / 2 层 / 16 词表 / 4 窗口。
 * 这么小是为了让 27 项自检在几百毫秒内跑完，不是给人用的模型。
 * 隐层沿用老的 256——自检不碰老路径，改它只会让基准变。
 */
#define AEVUM_SHAPE_VER   0u
#define AEVUM_SHAPE_NAME  "selftest"
#define ATT_DIM           8
#define ATT_CTX           4
#define BP_HID            256
#define BP_VOCAB          16
#define BP_LAYER          2
#define BP_HEAD           1
#define BP_FF             (4 * ATT_DIM)

#else

#error "必须选一个形状档：-DAEVUM_SHAPE_GPT2 / -DAEVUM_SHAPE_STD / -DAEVUM_SHAPE_TINY（见 shape.h）"

#endif

#endif /* AEVUM_COMMON_SHAPE_H */
