/*
 * 读取层的分片机。
 *
 * 这台机器只做一件事：把"读"的许可先发出去，字节等到真正取用那一刻才落盘读。
 * 和虚拟内存的许诺同一个形态 —— 许可先给，兑现推迟，缺页就是兑现点。
 *
 *   分片：一片一个游标、一个文件描述符、一段自己的字区间，彼此不共享任何
 *         可变状态。所以片与片之间不存在干扰，许诺再多也不会串。
 *   许诺：每片可以连续发许可，发多少由令牌桶管，令牌按"许诺额度"补充。
 *         许诺额度 = GPU 的实测结算能力（样本/秒），不是拍脑袋的数。
 *   背压：令牌不足就等，等就是唯一的限制。读端拿到的不是无限通道，
 *         是"按 GPU 能算完的速度"通道。
 *   兑现：取窗口时才 fseek + fread，一次一个窗口，读完立刻释放许可。
 *         许诺的是"可以读"，兑现的是"读到了"，两笔账分开记。
 *
 * 这里没有数学，也不碰显存：它只管读。
 */
#ifndef AE_FLOW_H
#define AE_FLOW_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
#include <chrono>
static double ae_now_s(void)
{
    static const auto t0 = std::chrono::steady_clock::now();

    return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0)
        .count();
}
#else
#include <time.h>
static double ae_now_s(void)
{
    return (double)clock() / (double)CLOCKS_PER_SEC;
}
#endif

typedef struct {
    FILE *f;
    long long base;     /* 本片第一个窗口的起点（字） */
    long long stride;   /* 本片相邻窗口间隔（字）= 全局步长 × 片数 */
    long long next;     /* 本片下一个待兑现的窗口起点（字） */
    long long end;      /* 本片窗口起点上限（字） */
    unsigned long granted;  /* 本片发出去的许可 */
    unsigned long faulted;  /* 本片真正读盘的次数（兑现点） */
} ae_shard;

typedef struct {
    ae_shard *sh;
    int nsh;
    long long off;
    long long stride;
    long long limit;    /* 窗口总数 */
    long long served;   /* 已兑现窗口总数 */
    double cap;         /* 许诺额度：样本/秒；<=0 不限 */
    double tokens;      /* 令牌桶（窗口） */
    double bucket;      /* 桶深 = cap × 1 秒 */
    double t_last;
    double t_open;
    int ring;           /* 在飞上限：发出未兑现的许可总数 */
    int in_flight;
    unsigned long wait_token;   /* 因令牌不足等待的次数 */
    unsigned long wait_ring;    /* 因在飞满了等待的次数 */
    double wait_token_s;
    double wait_ring_s;
} ae_flow;

/*
 * 片数 nsh 决定隔离粒度：一片一路游标，互不相干。
 * ring 是在飞上限（许可容量），必须 >= 调用方一个批次的窗口数。
 */
static int ae_flow_open(ae_flow *fl, const char *path, long long off,
                        long long stride, long long limit, double cap,
                        int nsh, int ring, int win_words)
{
    int i;

    memset(fl, 0, sizeof *fl);
    if (nsh < 1)
        nsh = 1;
    if (limit < 1)
        return 0;
    if (ring < 1)
        ring = 1;
    fl->sh = (ae_shard *)calloc((size_t)nsh, sizeof(ae_shard));
    if (!fl->sh)
        return 0;
    fl->nsh = nsh;
    fl->off = off;
    fl->stride = stride;
    fl->limit = limit;
    fl->cap = cap;
    fl->bucket = cap > 0.0 ? cap : 0.0;
    /* 起步给满一桶：许诺本来就有"短时可爆"的成分，桶深就是许可的幅度。 */
    fl->tokens = cap > 0.0 ? fl->bucket : 0.0;
    fl->ring = ring;
    fl->t_last = ae_now_s();
    fl->t_open = fl->t_last;

    for (i = 0; i < nsh; i++) {
        ae_shard *s = &fl->sh[i];

        s->f = fopen(path, "rb");
        if (!s->f)
            return 0;
        s->base = off + (long long)i * stride;
        s->stride = stride * (long long)nsh;
        s->next = s->base;
        s->end = off + (long long)limit * stride;
    }
    (void)win_words;
    return 1;
}

/*
 * 取下一个窗口：先过令牌（许诺额度），再过在飞上限，最后才兑现读盘。
 * 返回 1 拿到，0 到头，-1 出错。
 */
static int ae_flow_take(ae_flow *fl, unsigned short *ctx, unsigned int *tgt,
                        int win_words)
{
    long long w;
    int idx;
    ae_shard *s;

    if (fl->served >= fl->limit)
        return 0;

    /* 在飞满了：等调用方 ack。单线程调用时不会走到这儿（ring 已 >= 批量）。 */
    while (fl->ring > 0 && fl->in_flight >= fl->ring) {
        double t = ae_now_s();

        while (ae_now_s() - t < 1e-5)
            ;
        fl->wait_ring++;
        fl->wait_ring_s += ae_now_s() - t;
    }

    /* 令牌桶：许诺额度就是补充速度。这里等的是 GPU 结算能力的差额。 */
    if (fl->cap > 0.0) {
        double now = ae_now_s();
        double need;

        fl->tokens += (now - fl->t_last) * fl->cap;
        fl->t_last = now;
        if (fl->tokens > fl->bucket)
            fl->tokens = fl->bucket;
        if (fl->tokens < 1.0) {
            need = (1.0 - fl->tokens) / fl->cap;
            {
                double t = ae_now_s();

                while (ae_now_s() - t < need)
                    ;
            }
            fl->wait_token++;
            fl->wait_token_s += need;
            fl->tokens += need * fl->cap;
            fl->t_last = ae_now_s();
        }
        fl->tokens -= 1.0;
    }

    /*
     * 兑现：窗口 w 归第 (w % nsh) 片，该片用自己的游标和文件描述符读，
     * 其它片看不见它的游标，也不需要任何锁。
     */
    w = fl->served;
    idx = (int)(w % (long long)fl->nsh);
    s = &fl->sh[idx];
    if (s->next >= s->end)
        return -1;
    if (fseek(s->f, s->next * 2, SEEK_SET) != 0)
        return -1;
    /*
     * 窗口是 win_words 个字：前 win_words-1 个是上下文，最后一个是要预测的字。
     * 上下文字数就是调用方的槽距，不能用 win_words 当槽距写进去。
     */
    if (fread(ctx, 2, (size_t)(win_words - 1), s->f) != (size_t)(win_words - 1))
        return -1;
    {
        unsigned short tv;

        if (fread(&tv, 2, 1, s->f) != 1)
            return -1;
        *tgt = tv;
    }
    s->next += s->stride;
    s->granted++;
    s->faulted++;
    fl->in_flight++;
    fl->served++;
    return 1;
}

/* 一批算完，回收许可（只回收已兑现的，不回收许诺的）。 */
static void ae_flow_ack(ae_flow *fl, int k)
{
    fl->in_flight -= k;
    if (fl->in_flight < 0)
        fl->in_flight = 0;
}

static void ae_flow_report(ae_flow *fl, const char *tag)
{
    double el = ae_now_s() - fl->t_open;
    double rate = el > 1e-9 ? (double)fl->served / el : 0.0;

    fprintf(stderr,
            "[%s] 片 %d，许诺 %.0f 样本/秒，兑现 %lld 窗，实测 %.0f 样本/秒；"
            "令牌等待 %lu 次/%.1f ms，环满等待 %lu 次/%.1f ms，在飞 %d/%d\n",
            tag, fl->nsh, fl->cap, fl->served, rate, fl->wait_token,
            fl->wait_token_s * 1e3, fl->wait_ring, fl->wait_ring_s * 1e3,
            fl->in_flight, fl->ring);
}

static void ae_flow_close(ae_flow *fl)
{
    int i;

    for (i = 0; i < fl->nsh; i++)
        if (fl->sh[i].f)
            fclose(fl->sh[i].f);
    free(fl->sh);
    fl->sh = NULL;
}

/* ================= 多线程版：一片一线程，抢跑入环 ================= */
#ifdef __cplusplus
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

/*
 * 环 = 抢跑深度。片线程只管往里灌，灌到环满就停（这是读端唯一的物理上限）；
 * 消费端（主线程）按批取走，取走即腾位，片线程立刻继续读下一段。
 * 许诺额度仍然由令牌桶管，位置在"入环之前"：额度先给，字节后读。
 */
typedef struct {
    unsigned short *ctx;
    unsigned int *tgt;
    int R;
    int win_words;
    int cw;      /* 上下文占用几个字 = win_words - 1，也是槽距 */
    /*
     * 分三步走：占位（锁内，秒级）、读盘（锁外，各片并行）、填好（锁内）。
     * 占位和填好必须分开记，否则"等空位"与"真读盘"之间环会被别人填满。
     */
    char *filled;   /* 每槽一个字节：1 = 已经填好，可以取 */
    int n_ready;    /* 已填好、还没被取走的槽数 */
    int claims;     /* 已占位、还在读盘的槽数 */
    int head;
    int tail;
    long long limit;
    long long produced;
    long long consumed;
    unsigned long wait_room;
    unsigned long wait_token;
    double wait_room_s;
    double wait_token_s;
    double cap;
    double bucket;
    double tokens;
    double t_last;
    double t_open;
    int done;
    int alive;   /* 还在跑的片线程数：到 0 才是真的没数据了 */
    std::mutex m;
    std::condition_variable cv;
} ae_ring;

typedef struct {
    ae_ring rg;
    std::vector<std::thread> th;
    int nsh;
} ae_flow_mt;

static void ae_prod(ae_ring *rg, const char *path, long long off,
                    long long stride, int shard, int nsh)
{
    FILE *f = fopen(path, "rb");
    unsigned short *tmp = NULL;
    long long w = shard;
    long long cursor = off + (long long)shard * stride;

    if (f)
        tmp = (unsigned short *)malloc((size_t)rg->win_words *
                                       sizeof(unsigned short));
    while (f && tmp) {
        int slot;
        double t;

        /* 一、先占一个空位：占位与读盘分开，读盘才能在锁外并行。 */
        {
            std::unique_lock<std::mutex> lk(rg->m);

            while (rg->n_ready + rg->claims >= rg->R && !rg->done) {
                t = ae_now_s();
                rg->cv.wait_for(lk, std::chrono::microseconds(200));
                rg->wait_room_s += ae_now_s() - t;
                rg->wait_room++;
            }
            if (rg->done)
                break;
            if (w >= rg->limit)
                break;
            slot = rg->tail;
            rg->tail = (rg->tail + 1) % rg->R;
            rg->claims++;
            rg->filled[slot] = 0;
        }

        /* 二、过令牌：许诺额度就是这里的补充速率。 */
        if (rg->cap > 0.0) {
            while (1) {
                int ok = 0;

                {
                    std::unique_lock<std::mutex> lk(rg->m);
                    double now = ae_now_s();
                    double need;

                    rg->tokens += (now - rg->t_last) * rg->cap;
                    rg->t_last = now;
                    if (rg->tokens > rg->bucket)
                        rg->tokens = rg->bucket;
                    if (rg->tokens >= 1.0) {
                        rg->tokens -= 1.0;
                        ok = 1;
                    } else {
                        need = (1.0 - rg->tokens) / rg->cap;
                        rg->wait_token++;
                        rg->wait_token_s += need;
                    }
                }
                if (ok)
                    break;
                if (rg->done)
                    break;
                std::this_thread::sleep_for(std::chrono::microseconds(100));
            }
            if (rg->done)
                break;
        }

        /* 三、兑现：才真的读盘。各片自己的游标、自己的描述符，互不相干。 */
        if (fseek(f, cursor * 2, SEEK_SET) != 0 ||
            fread(tmp, 2, (size_t)rg->win_words, f) != (size_t)rg->win_words) {
            std::unique_lock<std::mutex> lk(rg->m);

            rg->claims--;
            rg->cv.notify_all();
            break;
        }

        /* 四、填好占住的那一格，交还给消费端。 */
        {
            std::unique_lock<std::mutex> lk(rg->m);

            if (rg->done) {
                rg->claims--;
                break;
            }
            memcpy(rg->ctx + (size_t)slot * rg->cw, tmp,
                   (size_t)rg->cw * sizeof(unsigned short));
            rg->tgt[slot] = tmp[rg->cw];
            rg->filled[slot] = 1;
            rg->claims--;
            rg->n_ready++;
            rg->produced++;
            rg->cv.notify_all();
        }
        w += nsh;
        cursor += stride * (long long)nsh;
    }
    free(tmp);
    if (f)
        fclose(f);
    /*
     * 退环：本片读完了。消费端靠这个计数判断"环空是暂时还是终局"，
     * 不靠推测自己的窗口数对没对上。
     */
    {
        std::unique_lock<std::mutex> lk(rg->m);

        rg->alive--;
        rg->cv.notify_all();
    }
}

static int ae_flow_mt_open(ae_flow_mt *mt, const char *path, long long off,
                           long long stride, int limit, double cap, int nsh,
                           int ring, int win_words)
{
    ae_ring *rg = &mt->rg;
    int i;

    if (nsh < 1)
        nsh = 1;
    if (ring < 1)
        ring = 1;
    /*
     * 这里逐个写字段，不 memset 整个结构：环里放着互斥量和条件变量，
     * 把它们当字节清掉就是把已构造的对象踩坏。
     */
    rg->R = ring;
    rg->win_words = win_words;
    rg->cw = win_words > 1 ? win_words - 1 : 1;
    rg->n_ready = 0;
    rg->claims = 0;
    rg->head = 0;
    rg->tail = 0;
    rg->limit = limit;
    rg->produced = 0;
    rg->consumed = 0;
    rg->wait_room = 0;
    rg->wait_token = 0;
    rg->wait_room_s = 0.0;
    rg->wait_token_s = 0.0;
    rg->cap = cap;
    rg->bucket = cap > 0.0 ? cap : 0.0;
    rg->tokens = cap > 0.0 ? rg->bucket : 0.0;
    rg->t_last = ae_now_s();
    rg->t_open = rg->t_last;
    rg->done = 0;
    rg->alive = nsh;
    rg->ctx = (unsigned short *)calloc((size_t)ring * rg->cw,
                                       sizeof(unsigned short));
    rg->tgt = (unsigned int *)calloc((size_t)ring, sizeof(unsigned int));
    rg->filled = (char *)calloc((size_t)ring, sizeof(char));
    if (!rg->ctx || !rg->tgt || !rg->filled)
        return 0;
    mt->nsh = nsh;
    for (i = 0; i < nsh; i++)
        mt->th.emplace_back(ae_prod, rg, path, off, stride, i, nsh);
    return 1;
}

/* 主线程按批取：取走即腾位，片线程立刻继续读。 */
static int ae_flow_mt_take(ae_flow_mt *mt, unsigned short *ctx, unsigned int *tgt,
                           int want)
{
    ae_ring *rg = &mt->rg;
    int k = 0;
    std::unique_lock<std::mutex> lk(rg->m);

    while (k < want) {
        int slot = rg->head;

        if (!rg->filled[slot]) {
            /* 这一格还没填好：等片线程，或者等到确定没人再填了 */
            if (rg->done || rg->alive == 0)
                break;
            rg->cv.wait_for(lk, std::chrono::microseconds(200));
            continue;
        }
        memcpy(ctx + (size_t)k * rg->cw, rg->ctx + (size_t)slot * rg->cw,
               (size_t)rg->cw * sizeof(unsigned short));
        tgt[k] = rg->tgt[slot];
        rg->filled[slot] = 0;
        rg->head = (slot + 1) % rg->R;
        rg->n_ready--;
        k++;
    }
    rg->consumed += k;
    rg->cv.notify_all();
    return k;
}

static void ae_flow_mt_report(ae_flow_mt *mt, const char *tag)
{
    ae_ring *rg = &mt->rg;
    double el = ae_now_s() - rg->t_open;
    double rate = el > 1e-9 ? (double)rg->consumed / el : 0.0;

    fprintf(stderr,
            "[%s] 片 %d 线程，环深 %d，许诺 %.0f 样本/秒，兑现 %lld 窗，"
            "实测 %.0f 样本/秒；环满等待 %lu 次/%.1f ms，令牌等待 %lu 次/%.1f ms\n",
            tag, mt->nsh, rg->R, rg->cap, rg->consumed, rate, rg->wait_room,
            rg->wait_room_s * 1e3, rg->wait_token, rg->wait_token_s * 1e3);
}

static void ae_flow_mt_close(ae_flow_mt *mt)
{
    {
        std::unique_lock<std::mutex> lk(mt->rg.m);

        mt->rg.done = 1;
        mt->rg.cv.notify_all();
    }
    for (size_t i = 0; i < mt->th.size(); i++)
        if (mt->th[i].joinable())
            mt->th[i].join();
    free(mt->rg.ctx);
    free(mt->rg.tgt);
    free(mt->rg.filled);
}
#endif /* __cplusplus */

#endif /* AE_FLOW_H */
