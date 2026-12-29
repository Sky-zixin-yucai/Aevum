#ifndef AEVUM_COMMON_SKILL_BP_H
#define AEVUM_COMMON_SKILL_BP_H

#include "base_types.h"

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
#include "lang_att.h"

#define BP_CTX ATT_CTX
#define BP_EMB ATT_DIM
/* 隐层宽度由形状档决定（shape.h），这里不再给默认值。 */
/*
 * 词表从 256 个字节换成 4096 个字符。
 *
 * 一个汉字三字节，模型把第一字节能猜准，第二、三字节却只能在这段
 * 续位的 64 个值里均分——均匀撒进两万多个基本区码位，生僻字本来
 * 就占多数，输出必然一片彶朰怋。这不是调温度能救的，是输出空间
 * 的形状不对：切分粒度比语义单元还细，模型永远学不到"下一个字"。
 *
 * 改成一字一格之后，一步就是一个完整的汉字，不用再拼三个字节。
 * 2048 字只覆盖语料 97.88%，2.12% 的字被压进同一个未知位；扩到 16384
 * 后全片 14839 种字符各有自己的格，未登录归零。代价是嵌入表与输出偏置
 * 各涨八倍，.act 从 2.4 MB 涨到约 6.8 MB。
 */
/* 词表大小由形状档决定（shape.h），这里不再给默认值。 */
#define BP_UNK (BP_VOCAB - 1)
#define BP_OUT BP_VOCAB

/* 输入宽度：注意力给出末位与均值两份。 */
#define BP_IN ATT_OUT

/*
 * LAG 段的形状：主机、设备、编辑器三端都从这里拿。
 * 以前它写在 lang.c 里（还重复写了两遍），凡是只解析头的地方——编辑器、
 * GPU 侧的 bp_dev_gr——都看不见，于是 glag 那一格被报成未定义。
 */
#ifndef BP_LAGD
#define BP_LAGD 16
#endif
#ifndef BP_LAGN
#define BP_LAGN (BP_HID * 2)
#endif

/*
 * 结构形状同理：lang_dev.h 里的每块状态数组要按这几个数开长度，
 * 它们原来只在 lang.c 里，头文件自立解析时全报未定义，一并收到这里。
 */
#ifndef BPCV_N
#define BPCV_N 6
#endif
#ifndef BPCV_W
#define BPCV_W 1
#endif
#ifndef BP_L1
#define BP_L1 4096
#endif
#ifndef BP_L1W
#define BP_L1W 16
#endif
#ifndef BP_L2W
#define BP_L2W 16
#endif

void bp_init(void);

/* 一步训练：ctx 是最近 BP_CTX 个字 id（越靠后越新），target 是要猜的下一个。
 * 返回交叉熵的千分比（0..33000，上限见 lang.c 的 BP_LOSS_CAP），调用方自己累计。 */
int bp_train(const unsigned short *ctx, unsigned int target);
/*
 * 蒸馏一步：目标是整条分布（已归一化），不是独热。
 * 用来让网络去学计数表的形状，而不是只学"这一个字对"。
 */
int bp_train_soft(const unsigned short *ctx, const double *tgt);
/*
 * 一窗多题：窗里末尾 span 个位置各猜一次下一位，前向一次，梯度攒齐回传一次。
 * targets[k] 是位置 BP_CTX-span+k 的下一位。返回末位那道题的损失。
 */
int bp_train_span(const unsigned short *ctx, const unsigned short *targets,
                  int span);

/* 只前向，不改权重。返回 BP_OUT 路分数，Q20。 */
const mem_fx *bp_forward(const unsigned short *ctx);

/*
 * 只前向，不改权重。返回末位隐状态（BP_HID 维，Q20），不是词表分数。
 * n 是窗口里真正有几个字，不满一窗就只算 n 位。
 */
const mem_fx *bp_forward_n(const unsigned short *ctx, int n);

/*
 * 2 号 网络层：把最近一次前向算出的子核响应按 LAG 接法压成 Q/K/V（各 16 维）。
 * 必须在 bp_forward / bp_train 之后调用，否则读到的是上一次的子核状态。
 */
void bp_lag_qkv(mem_fx *q, mem_fx *k, mem_fx *v);

/* 从分数里挑一个 id。temp_q 是温度（65536 为 1.0），topk 为 0 表示不截断。 */
unsigned int bp_pick(const mem_fx *score, int temp_q, unsigned int topk);

/* 学习率，Q16 定点；按训练步数自动衰减到下限。 */
void bp_set_lr(mem_fx lr);
mem_u32 bp_steps(void);
/* 头几步把分数与权重打出来，定位"为什么不学"用；平时不开。 */
void bp_set_diag(int on);
/* 对照开关：跳过注意力，直接把窗口里的嵌入当落点。用来分辨"注意力拖后腿"还是"W1 只认末位"。 */
void bp_set_noatt(int on);

/*
 * 外部加法偏置：softmax 之前，把别处算好的一路分数垫在输出上。
 * 偏置与 ctx/base 有关、与网络权重无关，所以梯度照旧只回给网络。
 * base 是"窗里第几位当末位"，和 bp_run 同一个口径。
 */
void bp_set_bias(void (*fn)(const unsigned short *ctx, int base, mem_fx *out));

/* 网络这一路的份量，1.0 是不动；调小就是让外部偏置说话。 */
void bp_set_oscale(double s);

/* 诊断用：给非零值就锁住学习率，不再按步数衰减。 */
void bp_set_lrfix(mem_fx lr);

/*
 * 批累积：n > 1 时反向只记账，每 n 步结算一次。1 是每步都更新（老路子）。
 * 单步的方向被单样本噪声压住时，攒一批再动。
 */
void bp_set_batch(int n);

/* 阶段性考试：只有落在 [lo,hi]（千分比交叉熵）的样本才回传。0 表示不限。 */
void bp_set_exam(int on);
double bp_score_mean(void);

/* 追加支路的活口统计：只看均值，判断它是否真的在动。 */
void bp_stats(void);

/*
 * 一批样本并行跑：ctxs 是 n 段窗口首尾相接（每段 BP_CTX 个 id），
 * targets 是各段的下一个字。返回这一批的损失累加（千分比）。
 * 多线程编译时自动分流，单线程编译时就是普通的一批。
 */
int bp_train_par(const unsigned short *ctxs, const unsigned short *targets,
                 int n);

/* 整模型存取：一块字节，调用方自己写文件。 */
mem_u32 bp_size(void);
/* 权重段 / 成熟度段各自的字节数：容器头要记的两个数。 */
mem_u32 bp_wbytes(void);
mem_u32 bp_matbytes_n(void);
mem_u32 bp_get(void *out, mem_u32 cap);
/* 谱系名：这份件基于谁的权重。空串 = 自训（写回时记 aevum-std）。 */
void bp_fam_set(const char *s);
int bp_set(const void *in, mem_u32 n);

/*
 * 标准主路径（gpt2 同构）。冲突一律按 gpt2：
 *   LayerNorm、绝对位置表、单头注意力、tied 词嵌入、
 *   c_attn / c_fc / c_proj 的 (in, out) 形状。
 * 切片、卷积子核、阀门、成熟度是"我们的"，语义包装成私有旁路，不占标准键。
 */
/* 层数、前馈宽度、头数也由形状档决定（shape.h），这里不再给默认值。 */


/* 1 = 走标准稠密路径（默认），0 = 走老的切片路径。 */
void bp_set_std(int on);
int bp_std_on(void);

/* 把标准权重写成 dir/model.safetensors + dir/config.json，命名按 gpt2。 */
int bpstd_export(const char *dir);
int bpstd_copy_tok(const char *dir, const char *tokdir);

/* 反过来：读别人的 dir/model.safetensors，按 gpt2 命名灌进标准层与嵌入表。 */
int bp_std_load(const char *dir);

/*
 * 标准层的训练（主机侧，双精度）。
 * bp 走的是切片路径，标准层要自己一套反向：前向 + 反向一步，梯度累加不覆盖，
 * 调用方按批自己清零。返回自然对数交叉熵。
 */
void   bps_grad_zero(void);
double bps_back_step(const unsigned short *ctx, int base, unsigned int target,
                     int win);
/* 只前向算损失，不动权重：win=1 与训练同口径（整窗、内部 shift）。 */
double bps_loss_window(const unsigned short *ctx, int base,
                       unsigned int target, int win);
/* 只前向的分配模式：不建梯度块（全尺寸 990 MB）。
 * 开了之后 bps_back / bps_apply 会直接报错返回，不会静默算错。 */
void bps_set_fwd_only(int on);

/* 只前向：第 base 位的 logits（float，未量化）。返回写入个数，失败 0。 */
int    bps_forward(const unsigned short *ctx, int base, float *out, int cap);

/*
 * 标准层的只前向入口，给 driver 的 --lang 用。
 * 老路径（bp_forward_init/tick/sig/top）走的是切片那套，隐层只有 BP_HID 维，
 * 到不了 gpt2 的 12 层；这一组的前向就是 bps_run，与 std_nats 同一份实现。
 */
void bp_forward_init_std(void);
void bps_last_h(int base, float *out, int cap);
/*
 * adv = 这一批比基线好还是差，喂给成熟度记账：
 *   >0 有改进（被推过的格变硬），<0 退步（退一半，错的还改得动），0 不动账。
 * 传 0 与改造前逐位相同（更新量仍按当时读到的成熟度缩放，全零起步时就是原式）。
 */
double bps_apply(double lr, double clip, int adv);

/* 成熟度整表填一个值：0 最软（全量更新），255 全部定型（这一步不动）。 */
void bps_mat_fill(unsigned char v);
void   bpstd_print_grad(const unsigned short *ctx);

/* 数值梯度校验，只在小配置下用；返回最大相对误差。 */
double bpstd_gradcheck(const unsigned short *ctx, int base, unsigned int target,
                       int per_tbl, double eps, char *detail, int dcap);

#endif
