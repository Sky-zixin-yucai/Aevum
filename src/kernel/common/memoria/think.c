/*
 * 无限思考环：内核后台进程一直在想的那一层。
 *
 * 这一层只做三件事，不多做：
 *   1. 把"世界这一拍的几个标量 + 上一步的想法"排成一个输入向量；
 *   2. 用 48 个带滞后的子核过一遍，得到未压平的响应；
 *   3. 把响应按滞后分成 Q/K/V 三份，交给 2 号的 LAG（V→K→Q 依次接），
 *      最后一段出来的 V 就是这一步的想法，回灌下一步。
 *
 * 为什么不压平：2 号实验的结论是"读数决定精度"——把子核响应先池化再
 * 接，等于把每格自己的滞后抹掉；这里保持每个子核一个数。
 *
 * 权重初值是随机的、量很小（±0.03），只够起势、不够成句；它靠在线
 * Hebb 一点点长。可塑性开关关掉时不改权重，只是空想。
 */
#include <stdlib.h>
#include <string.h>

#include "think.h"
#include "project_math.h"
#include "ring.h"

/* 子核不再自带一套：就是卷积池里那 1536 个外层子核的前 48 个。
   池子与语言核共用一张表（lang.c 的 bpcvk），这里只借它的响应。 */
#define TH_SUB 48u
#define TH_LAGS 6u
/* 每份取的子核数：48/6*2 = 16，Q 拿滞后 0/1，K 拿 2/3，V 拿 4/5。 */
#define TH_NS 16u
#define TH_FRAME_MAX 128u

/* 卷积池的口，定义在 lang.c。 */
void bp_conv_only_init(void);
mem_u32 bp_conv_emb(void);
int bp_conv_value(mem_u32 cell, const mem_fx *frame);
void bp_conv_learn(mem_u32 cell, const mem_fx *frame, mem_i64 gain);
mem_u32 bp_conv_size(void);
mem_u32 bp_conv_get(mem_fx *buf, mem_u32 cap);
mem_u32 bp_conv_set(const mem_fx *buf, mem_u32 n);

static mem_fx th_wq[MEM_THINK_DIM][TH_NS];
static mem_fx th_wk[MEM_THINK_DIM][TH_NS];
static mem_fx th_wv[MEM_THINK_DIM][TH_NS];
static mem_fx th_mk[MEM_THINK_DIM][MEM_THINK_DIM];
static mem_fx th_mq[MEM_THINK_DIM][MEM_THINK_DIM];
static unsigned int th_sq[TH_NS], th_sk[TH_NS], th_sv[TH_NS];

/* 输入的历史：hist[0] 是这一步，hist[l] 是往前第 l 步。 */
static mem_fx th_hist[TH_LAGS][MEM_THINK_IN];
static mem_fx th_thought[MEM_THINK_DIM];
static mem_fx th_world[MEM_THINK_WORLD];
static mem_u32 th_have_world;
static mem_u32 th_steps;
static int th_seeded;

/* ---- 读出：想法 → 字 ---- */
#define TH_TOK_MAX 1024u
static const char *th_tok[TH_TOK_MAX];              /* 表不归它所有，只借指针 */
static mem_u32 th_ntok;
/* 每个字一行，16 个数：这一行和想法的点积就是"它此刻多想说这个字"。 */
static mem_fx th_ow[TH_TOK_MAX][MEM_THINK_DIM];
static mem_u32 th_last_tok;
/* 听过的话压成的世界偏置，每步退 1/16。 */
static mem_fx th_ear[MEM_THINK_WORLD];

/* 刚说出去的那一串：奖励回来时按"说它时的想法"改这几行。
   一句能说多少个字由内容定，不是写死 3 个：上限放到 32，够装一整句话。 */
#define TH_SAY_MAX 128u    /* 一句话的上限：得装得下 MEM_THINK_SAY_MAX */
static mem_u32 th_said[TH_SAY_MAX];
static mem_fx th_said_ctx[TH_SAY_MAX][MEM_THINK_DIM];
static mem_u32 th_said_n;

/* 单次奖惩能给一行加多少的上限。量程是 ±39321（≈±0.6），
   想法 ctx 最大 65536，乘增益再除以 4096 就是放大十六倍：
   不加这个帽子，一下点击就能把一行推到顶，一分钟的文法累积能把整张表压满。
   人一下 1500（3.8% 量程），文法/收尾一下 90（0.23% 量程）——
   人一按顶十几次判定，一行要被几百次一致的判定才推到顶。 */
#define TH_HUMAN_DMAX 1500
#define TH_GRAM_DMAX 90
/* 每一行文字读出最近一次被奖励的方向（0 没动过，+1 正，-1 负），以及正负累计。 */
static signed char th_mark[TH_TOK_MAX];
static mem_u32 th_reward_n[2];
/* 文法奖惩的累计次数：0 是"落在允许类"，1 是"破格"。和人为奖惩分开计。 */
static mem_u32 th_gram_n[2];

/* 小随机：±0.01 的 Q16.16（约 ±660）。起势很小是有意的：留出生长空间，
   上限由 Hebb 自己的夹子（±0.6）管，不让初值一步顶到天花板。 */
static mem_fx th_rand(void)
{
    return (mem_fx)((rand() % 121) - 60) * 11;
}

void mem_think_seed(void)
{
    unsigned int i, j, u;

    if (th_seeded)
        return;
    /* 子核归卷积池管：这里只把池子立起来（同一张表、同一套初值），不自带一套。 */
    bp_conv_only_init();
    for (j = 0; j < MEM_THINK_DIM; j++) {
        for (u = 0; u < TH_NS; u++) {
            th_wq[j][u] = th_rand();
            th_wk[j][u] = th_rand();
            th_wv[j][u] = th_rand();
        }
        for (u = 0; u < MEM_THINK_DIM; u++) {
            th_mk[j][u] = th_rand();
            th_mq[j][u] = th_rand();
        }
    }
    /* 切片表：按滞后分组，Q 0/1，K 2/3，V 4/5；组内按 u 的顺序取。 */
    {
        unsigned int q = 0, k = 0, v = 0;

        for (u = 0; u < TH_SUB; u++) {
            unsigned int lag = u % TH_LAGS;

            if ((lag == 0u || lag == 1u) && q < TH_NS)
                th_sq[q++] = u;
            else if ((lag == 2u || lag == 3u) && k < TH_NS)
                th_sk[k++] = u;
            else if ((lag == 4u || lag == 5u) && v < TH_NS)
                th_sv[v++] = u;
        }
    }
    memset(th_hist, 0, sizeof th_hist);
    memset(th_thought, 0, sizeof th_thought);
    memset(th_world, 0, sizeof th_world);
    memset(th_ear, 0, sizeof th_ear);
    /* 读出的初值同样小：一开始它说不出像样的字，靠点积慢慢偏。 */
    th_last_tok = TH_TOK_MAX;
    for (i = 0; i < TH_TOK_MAX; i++)
        for (j = 0; j < MEM_THINK_DIM; j++)
            th_ow[i][j] = th_rand();
    th_seeded = 1;
}

void mem_think_feed(const mem_fx *world, mem_u32 n)
{
    mem_u32 i;

    memset(th_world, 0, sizeof th_world);
    for (i = 0; i < n && i < MEM_THINK_WORLD; i++)
        th_world[i] = world[i];
    th_have_world = 1;
}

/*
 * 一步思考。返回这一步的"想法是空的"（全零）时为 0，否则 1。
 * 权重改不改只看可塑性开关：关掉时这一步仍然算，只是不留痕。
 */
static int think_once(void)
{
    mem_fx sub[TH_SUB];
    mem_i64 raw[TH_SUB];
    mem_fx q[MEM_THINK_DIM], k[MEM_THINK_DIM], v[MEM_THINK_DIM];
    mem_fx in[MEM_THINK_IN];
    mem_fx frame[TH_LAGS][TH_FRAME_MAX];
    mem_fx inert;
    unsigned int emb;
    unsigned int i, j, u;

    mem_think_seed();

    /* 1. 输入 = 世界 8 个标量（含刚听见的话留下的偏置）+ 上一步的 16 维想法 */
    for (i = 0; i < MEM_THINK_WORLD; i++)
        in[i] = (mem_fx)mem_sat64((mem_i64)th_world[i] + th_ear[i]);
    for (i = 0; i < MEM_THINK_DIM; i++)
        in[MEM_THINK_WORLD + i] = th_thought[i];
    /* 听见的话只压几步：每步退 1/16，说完就散。 */
    for (i = 0; i < MEM_THINK_WORLD; i++)
        th_ear[i] = (mem_fx)((mem_i64)th_ear[i] * 15 >> 4);

    /* 记一步历史：滞后靠它，不另开环形缓冲。 */
    for (u = TH_LAGS - 1u; u > 0u; u--)
        memcpy(th_hist[u], th_hist[u - 1u], sizeof th_hist[0]);
    memcpy(th_hist[0], in, sizeof in);

    /* 2. 卷积池：48 路就是池子里那 1536 个外层子核的前 48 个。
       每一路按自己的滞后取输入那一帧（24 维铺进池子的宽度），响应不压平。 */
    emb = bp_conv_emb();
    if (emb > TH_FRAME_MAX)
        emb = TH_FRAME_MAX;
    for (u = 0; u < TH_LAGS; u++)
        for (i = 0; i < emb; i++)
            frame[u][i] = i < MEM_THINK_IN ? th_hist[u][i] : 0;
    for (u = 0; u < TH_SUB; u++)
        raw[u] = (mem_i64)bp_conv_value(u, frame[u % TH_LAGS]) * 8;
    /* 池子随训练会长，响应量级跟着变；按这一帧里最大的那一路归一，
       让子核永远落在 ±0.5 的一格里，不然池子一长、tanh 就哑了。 */
    {
        mem_i64 mx = 0;

        for (u = 0; u < TH_SUB; u++) {
            mem_i64 a = raw[u] < 0 ? -raw[u] : raw[u];

            if (a > mx) mx = a;
        }
        if (mx < 4096) mx = 4096;
        for (u = 0; u < TH_SUB; u++) {
            mem_i64 t = (raw[u] * 65536) / mx;   /* ±1 归一 */

            if (t > 65536) t = 65536;
            if (t < -65536) t = -65536;
            sub[u] = mem_tanh((mem_fx)t);
        }
    }

    /* 3. V→K→Q 依次接，末段的 V 就是想法 */
    mem_net_lag(q, k, v, sub, th_sq, th_sk, th_sv, TH_NS,
                &th_wq[0][0], &th_wk[0][0], &th_wv[0][0],
                &th_mk[0][0], &th_mq[0][0], MEM_THINK_DIM);
    /* 一道固定增益：LAG 三段串联后本身是缩的，放大 2 倍才有话可说。 */
    for (j = 0; j < MEM_THINK_DIM; j++)
        v[j] = (mem_fx)mem_sat64((mem_i64)v[j] * 2);
    memcpy(th_thought, v, sizeof th_thought);

    /* 4. 在线长一点：只动最强那一路子核，幅度按可塑性开关与老化收 */
    inert = 0;
    for (j = 0; j < MEM_THINK_DIM; j++)
        if (v[j] < 0 ? -v[j] > inert : v[j] > inert)
            inert = v[j] < 0 ? (mem_fx)-v[j] : v[j];
    {
        const struct mem_plasticity *pl = mem_plasticity_get();
        if (pl && pl->on) {
            unsigned int best = 0;
            mem_fx bv = 0;

            for (j = 0; j < MEM_THINK_DIM; j++) {
                mem_fx av = v[j] < 0 ? (mem_fx)-v[j] : v[j];
                if (av > bv) { bv = av; best = j; }
            }
            /* 只长最强那一路：把它的核权往这一帧推，池子自己长。 */
            bp_conv_learn(best, frame[best % TH_LAGS], 48);
        }
    }

    th_steps++;
    /* 读出表的慢遗忘：每步把每一行往 0 退 1/4096（半衰期约一小时）。
       没有这一条，任何一次过头的奖励都会在快照里永久钉着；有了它，
       顶到天花板的行会自己慢慢滑回来，学习才需要一直维持而不是一次到顶。 */
    for (j = 0; j < th_ntok; j++) {
        mem_u32 i2;

        for (i2 = 0; i2 < MEM_THINK_DIM; i2++) {
            mem_i64 w = th_ow[j][i2];

            w -= w >> 12;
            th_ow[j][i2] = (mem_fx)w;
        }
    }
    return inert != 0;
}

void mem_think_run(mem_u32 steps)
{
    mem_u32 s;

    for (s = 0; s < steps; s++)
        (void)think_once();
}

const mem_fx *mem_think_last(void)
{
    mem_think_seed();
    return th_thought;
}

mem_u32 mem_think_steps(void)
{
    return th_steps;
}

/* 权重件里占的字节：全部按 mem_fx 排，顺序就是声明顺序。
   48 个子核不在这里——它们是卷积池那张表（bp_conv_size 那块）。 */
mem_u32 mem_think_size(void)
{
    return (mem_u32)(sizeof th_wq + sizeof th_wk + sizeof th_wv +
                     sizeof th_mk + sizeof th_mq + sizeof th_ow + bp_conv_size());
}

mem_u32 mem_think_get(mem_fx *buf, mem_u32 cap)
{
    mem_u32 need = mem_think_size();
    unsigned char *p = (unsigned char *)buf;

    if (!buf || cap < need)
        return 0;
    /* 没起势就起势再导：训练器不跑思考环，表一直是静态零；
       直接导出会写一整段零，读侧装回去就成了"想法恒零、读出恒零"死的卡。
       这里先种一遍小初值，落盘的就是可用的起点。 */
    mem_think_seed();
    memcpy(p, th_wq, sizeof th_wq);     p += sizeof th_wq;
    memcpy(p, th_wk, sizeof th_wk);     p += sizeof th_wk;
    memcpy(p, th_wv, sizeof th_wv);     p += sizeof th_wv;
    memcpy(p, th_mk, sizeof th_mk);     p += sizeof th_mk;
    memcpy(p, th_mq, sizeof th_mq);     p += sizeof th_mq;
    memcpy(p, th_ow, sizeof th_ow);     p += sizeof th_ow;
    if (!bp_conv_get((mem_fx *)p, need - (mem_u32)((unsigned char *)p - (unsigned char *)buf)))
        return 0;
    return need;
}

/**
 * 装回思考环。
 *
 * 一整段全零的件不是"学成了空白"，是"从来没起势"（训练器不跑思考环时导出的就是这样）。
 * 装它等于把想法钉在零上：读出表里每一行点积都是 0，卡片取前五个字永远不变。
 * 这种件当没有装过处理，让调用方走"缺段就按自己的小初值重新起势"那条路。
 */
mem_u32 mem_think_set(const mem_fx *buf, mem_u32 n)
{
    mem_u32 need = mem_think_size();
    const unsigned char *p = (const unsigned char *)buf;

    if (!buf || n < need)
        return 0;
    /* 读出表整段是零 = 从来没起势（训练器不跑思考环时导出的就是这种件）。
       别拿它盖掉初值，交回调用方按"缺段"处理：想法为零、表为零，
       两侧点积恒为零，卡片只能取词表前五个字，一动不动。 */
    {
        const unsigned char *ow = p + sizeof th_wq + sizeof th_wk + sizeof th_wv +
                                  sizeof th_mk + sizeof th_mq;
        mem_u32 k;

        for (k = 0; k < (mem_u32)sizeof th_ow; k++)
            if (ow[k])
                break;
        if (k >= (mem_u32)sizeof th_ow)
            return 0;
    }
    memcpy(th_wq, p, sizeof th_wq);     p += sizeof th_wq;
    memcpy(th_wk, p, sizeof th_wk);     p += sizeof th_wk;
    memcpy(th_wv, p, sizeof th_wv);     p += sizeof th_wv;
    memcpy(th_mk, p, sizeof th_mk);     p += sizeof th_mk;
    memcpy(th_mq, p, sizeof th_mq);     p += sizeof th_mq;
    memcpy(th_ow, p, sizeof th_ow);     p += sizeof th_ow;
    if (!bp_conv_set((const mem_fx *)p, need - (mem_u32)(p - (const unsigned char *)buf)))
        return 0;
    th_seeded = 1;
    (void)th_have_world;
    return need;
}

/* ---------------- 读出：想法 → 字 ---------------- */

void mem_think_vocab(const char **tok, mem_u32 n){
    mem_u32 i;

    mem_think_seed();
    if (n > TH_TOK_MAX)
        n = TH_TOK_MAX;
    for (i = 0; i < n; i++)
        th_tok[i] = tok[i];
    th_ntok = n;
}

mem_u32 mem_think_ntok(void)
{
    return th_ntok;
}

/* 表里第 j 个字此刻的分数：想法与那一行的点积。 */
static mem_i64 th_score(mem_u32 j)
{
    mem_i64 acc = 0;
    mem_u32 i;

    for (i = 0; i < MEM_THINK_DIM; i++)
        acc += mem_mul64(th_thought[i], th_ow[j][i]);
    return acc;
}

/* 说一个字之后：把那一行往想法方向推一点，让它的常用字越来越顺手。 */
static void th_reinforce(mem_u32 j)
{
    mem_u32 i;

    for (i = 0; i < MEM_THINK_DIM; i++) {
        mem_i64 acc = (mem_i64)th_ow[j][i] + ((mem_i64)th_thought[i] * 20 >> 12);
        if (acc > 39321) acc = 39321;
        if (acc < -39321) acc = -39321;
        th_ow[j][i] = (mem_fx)acc;
    }
}

/* 句末符号：说到这些就停，一句话算说完。 */
static int th_is_stop(const char *s)
{
    static const char *const stop[] = { "。", "！", "？", "…", ".", "!", "?" };
    mem_u32 i;

    if (!s || !*s)
        return 0;
    for (i = 0; i < sizeof stop / sizeof stop[0]; i++)
        if (strcmp(s, stop[i]) == 0)
            return 1;
    return 0;
}

mem_u32 mem_think_say(char *out, mem_u32 cap, mem_u32 ntok)
{
    mem_u32 k, written = 0;

    if (!out || cap < 2)
        return 0;
    out[0] = 0;
    mem_think_seed();
    th_said_n = 0;                       /* 这一串从头记：奖励回来打的是这一串 */
    if (!th_ntok)
        return 0;

    for (k = 0; k < ntok && written + 8 < cap; k++) {
        mem_u32 j, best = 0;
        mem_i64 bv = 0;
        int have = 0;

        for (j = 0; j < th_ntok; j++) {
            mem_i64 sc;
            const char *s = th_tok[j];

            if (!s || !*s)
                continue;
            if (strlen(s) >= 8)
                continue;
            sc = th_score(j);
            sc += (mem_i64)(rand() % 401) - 200;        /* 一点噪声：同一想法不必每次同一个字 */
            if (j == th_last_tok) sc -= 800;            /* 上一句的尾字别立刻再说一遍 */
            /* 说了几个字之后，给句末符号一点探索偏置。
               不这样做，它一辈子也挑不到"。"，收尾奖励就永远发不出去，
               学不到"把话说完"。只在这一句够长时给，句首不会被它带偏。 */
            if (k >= MEM_THINK_SAY_MIN && th_is_stop(s))
                sc += 1500;
            if (!have || sc > bv) { bv = sc; best = j; have = 1; }
        }
        if (!have)
            break;
        /* 想说完就说完：说了两三个之后，若已经没有一个字的分是正的，
           再往下挑就是凑数，收住。句长因此由想法决定，不是由调用方写死。 */
        if (k >= MEM_THINK_SAY_MIN && bv < 0)
            break;
        {
            const char *s = th_tok[best];
            char last = written ? out[written - 1] : 0;
            int a = (unsigned char)*s < 128;
            int b = (unsigned char)last < 128 && last != 0;

            if (a && b) { out[written++] = ' '; out[written] = 0; }
            while (*s && written + 2 < cap)
                out[written++] = *s++;
            out[written] = 0;
        }
        th_last_tok = best;
        th_reinforce(best);
        /* 记下"说这个字时的想法"：奖励回来时按它改这一行，不按事后想法。 */
        if (th_said_n < TH_SAY_MAX) {
            th_said[th_said_n] = best;
            memcpy(th_said_ctx[th_said_n], th_thought, sizeof th_thought);
            th_said_n++;
        }
        /* 说出句末符号、且已够下限，这句才收口。不够下限时"。"只当普通字用。 */
        if (k + 1u >= MEM_THINK_SAY_MIN && th_is_stop(th_tok[best]))
            break;
    }
    return written;
}

/*
 * 奖励选字：刚说出去的那一串，按这次的分数改它的行。
 *
 *   sign > 0  拍了一下：把这几行往"说它时的想法"推，这个字下次更容易被挑中；
 *   sign < 0  撞了/被扣分：往反方向推，同样的想法下次不再往它那儿走。
 * 这不是语料统计，改的是它自己的分数表；学多少由每一步的增益决定。
 */
void mem_think_reward(mem_i32 sign)
{
    mem_u32 k, i;

    mem_think_seed();
    if (!th_said_n || !sign)
        return;
    for (k = 0; k < th_said_n; k++) {
        mem_u32 j = th_said[k];
        mem_i64 g = sign > 0 ? 1200 : -900;

        if (j >= TH_TOK_MAX)
            continue;
        for (i = 0; i < MEM_THINK_DIM; i++) {
            mem_i64 d = ((mem_i64)th_said_ctx[k][i] * g) >> 12;
            mem_i64 acc;

            /* 一次动作不能把一行推到天花板。
               th_said_ctx 是 0..65536 的想法，乘增益再除以 4096 等于先放大十几倍，
               照原样一下点击就能把一行钉死在 ±0.6 上——那不是学，是锁死。
               夹住单次增量：人一下最多动 2.3% 量程。 */
            if (d > TH_HUMAN_DMAX) d = TH_HUMAN_DMAX;
            if (d < -TH_HUMAN_DMAX) d = -TH_HUMAN_DMAX;
            acc = (mem_i64)th_ow[j][i] + d;
            if (acc > 39321) acc = 39321;
            if (acc < -39321) acc = -39321;
            th_ow[j][i] = (mem_fx)acc;
        }
        th_mark[j] = sign;                  /* 这一行刚被奖励动过：计分卡上标出来 */
        th_reward_n[(sign > 0) ? 0 : 1]++;
    }
}

/*
 * 文法奖惩：一句里每个位置判一次。
 *   kind[k] = 1  这个字落在文法允许的词类里 → 推（+250）
 *   kind[k] = 2  第一个破格处 → 罚（−600），一句话只罚这一次
 *   kind[k] = 0  破格之后不再判：允许集已经空了，再罚就是重复开单
 *   finish = 1   整句能收尾 → 每个判过的行再加一份 900/ok
 * 和 mem_think_reward 打的是同一张表、同一串 th_said_ctx，只是增益分开算，
 * 这样人为点击（±1200）永远压得住文法。
 */
void mem_think_gram_reward(const unsigned char *kind, mem_u32 n, mem_i32 finish)
{
    mem_u32 k, i, ok = 0;

    mem_think_seed();
    if (!kind || !n || !th_said_n)
        return;
    if (n > th_said_n)
        n = th_said_n;
    for (k = 0; k < n; k++)
        if (kind[k] == 1u || kind[k] == 2u)
            ok++;
    for (k = 0; k < n; k++) {
        mem_u32 j = th_said[k];
        mem_u32 b;
        mem_i64 g = 0;
        int sign;

        if (kind[k] == 1u)
            g = 60;
        else if (kind[k] == 2u)
            g = -600;
        if (!g)
            continue;
        /* 一句里同一个字只领一次奖：不然它把"此此此此"念一遍就把表推一遍，
           越常说的字越吃奖，最后整句话只剩那五个字在打转。 */
        for (b = 0; b < k; b++)
            if (th_said[b] == j)
                break;
        if (b < k && kind[k] == 1u)
            continue;
        /* 收尾的钱给得重：要让"把一句话说完"成为最划算的事，
           而不是"多吐几个合规的字"。 */
        if (finish && ok >= 4u)
            g += (mem_i64)(1800 / (mem_i64)ok);
        if (j >= TH_TOK_MAX)
            continue;
        for (i = 0; i < MEM_THINK_DIM; i++) {
            mem_i64 d = ((mem_i64)th_said_ctx[k][i] * g) >> 12;
            mem_i64 acc;

            /* 文法一次只许轻轻推：同样是 ctx 放大十几倍的老问题，
               不加上限的话每分钟几十次判定就把整张表压到 ±0.6，奖励就变成噪声。
               夹到 0.23% 量程：一行要几百次一致的判定才会走到顶。 */
            if (d > TH_GRAM_DMAX) d = TH_GRAM_DMAX;
            if (d < -TH_GRAM_DMAX) d = -TH_GRAM_DMAX;
            acc = (mem_i64)th_ow[j][i] + d;
            if (acc > 39321) acc = 39321;
            if (acc < -39321) acc = -39321;
            th_ow[j][i] = (mem_fx)acc;
        }
        sign = g > 0 ? 1 : -1;
        /* 记成 ±2：这张表被"文法"动过，和人为 ±1 分开，卡片上标得出是谁推的。 */
        th_mark[j] = (signed char)(sign > 0 ? 2 : -2);
        th_gram_n[(sign > 0) ? 0 : 1]++;
    }
}

/* 文法奖惩的累计次数，卡片上单独一排。 */
void mem_think_gram_tally(mem_u32 *pos, mem_u32 *neg)
{
    if (pos)
        *pos = th_gram_n[0];
    if (neg)
        *neg = th_gram_n[1];
}

/*
 * 清空读出表：这张表是从快照里带过来的。它要是被失控的增益顶满了，
 * 光靠慢遗忘得一小时才滑回来。--fresh 让它从零开始，用现在夹过的增益重学。
 * 只动读出表和它的记账；想法、世界偏置、卷积池一概不动。
 */
void mem_think_fresh(void)
{
    mem_think_seed();
    memset(th_ow, 0, sizeof th_ow);
    memset(th_mark, 0, sizeof th_mark);
    th_reward_n[0] = th_reward_n[1] = 0;
    th_gram_n[0] = th_gram_n[1] = 0;
    th_said_n = 0;
}

/* 计分卡片要的那张表：这一拍分数最高的 k 个字，外加它们最近一次被奖励的方向。分数就是选字用的那个点积，不是别的层算出来的。 */
mem_u32 mem_think_top(mem_u32 *idx, mem_i64 *sc, mem_i32 *mk, mem_u32 k)
{
    static unsigned char used[TH_TOK_MAX];
    mem_u32 m, j;

    mem_think_seed();
    if (!th_ntok || !idx || !sc || k == 0u)
        return 0u;
    for (j = 0; j < th_ntok; j++)
        used[j] = 0;
    for (m = 0; m < k; m++) {
        mem_u32 best = 0u;
        mem_i64 bv = 0;
        int have = 0;

        for (j = 0; j < th_ntok; j++) {
            mem_i64 v;

            if (used[j])
                continue;
            v = th_score(j);
            if (!have || v > bv) {
                bv = v;
                best = j;
                have = 1;
            }
        }
        if (!have)
            break;
        used[best] = 1;
        idx[m] = best;
        sc[m] = bv;
        if (mk)
            mk[m] = (mem_i32)th_mark[best];
    }
    return m;
}

/* 奖励累计次数：正把第 0 格加一，负把第 1 格加一。 */
void mem_think_reward_tally(mem_u32 *pos, mem_u32 *neg)
{
    if (pos)
        *pos = th_reward_n[0];
    if (neg)
        *neg = th_reward_n[1];
}

/* 一本总账：人为 + 文法都改同一张读出表，合计在这里。 */
void mem_think_reward_all(mem_u32 *pos, mem_u32 *neg)
{
    if (pos)
        *pos = th_reward_n[0] + th_gram_n[0];
    if (neg)
        *neg = th_reward_n[1] + th_gram_n[1];
}

/* 刚说出去的那一串：奖励打的就是这几行，卡片上要看得见。 */
mem_u32 mem_think_said(mem_u32 *idx, mem_i32 *mk, mem_u32 k)
{
    mem_u32 i, n = th_said_n < k ? th_said_n : k;

    if (!idx)
        return 0u;
    for (i = 0; i < n; i++) {
        idx[i] = th_said[i];
        if (mk)
            mk[i] = (mem_i32)th_mark[th_said[i] < TH_TOK_MAX ? th_said[i] : 0];
    }
    return n;
}

void mem_think_heard(const char *text)
{
    mem_u32 i, j;

    mem_think_seed();
    if (!text || !*text || !th_ntok)
        return;
    for (j = 0; j < th_ntok; j++) {
        const char *t = th_tok[j];
        mem_u32 h = 2166136261u;
        const char *p;

        if (!t || !*t)
            continue;
        if (!strstr(text, t))
            continue;
        for (p = t; *p; p++)
            h = (h ^ (unsigned char)*p) * 16777619u;
        for (i = 0; i < MEM_THINK_WORLD; i++) {
            mem_i64 acc;

            h = h * 1664525u + 1013904223u;
            acc = (mem_i64)th_ear[i] + (mem_i64)((int)((h >> 16) % 2001) - 1000) * 33;
            if (acc > 39321) acc = 39321;
            if (acc < -39321) acc = -39321;
            th_ear[i] = (mem_fx)acc;
        }
    }
}

/* 语言核跑完一拍，把它的隐层签名接进同一组耳偏置：听得懂的那部分进想法。 */
void mem_think_lang(const mem_fx *sig, mem_u32 n)
{
    mem_u32 i;

    if (!sig || n == 0u)
        return;
    mem_think_seed();
    for (i = 0; i < MEM_THINK_WORLD; i++) {
        mem_i64 acc = (mem_i64)th_ear[i] + (mem_i64)sig[i % n] * 2;

        if (acc > 39321) acc = 39321;
        if (acc < -39321) acc = -39321;
        th_ear[i] = (mem_fx)acc;
    }
}
