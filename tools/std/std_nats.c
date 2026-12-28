/* 只算损失、不动权重：同一份权重在这一版二进制里是多少 nats。
 *
 * 用法：std_nats <state> <语料.u16> [窗数，默认 16]
 *
 * 为什么单独有这一个工具：std_train 一步要连反向和 1 GB 梯度一起走，
 * 全尺寸下 CPU 一步按分钟算；而"换个前向实现之后数值还对不对"这件事
 * 只需要前向。nats 是唯一的判据——对得上就说明权重读进来了、层序没乱、
 * softmax 与 shift 口径一致；对不上就不用谈训练。
 *
 * 取窗口与 std_train 同口径：随机 offset、ctx 长度 BP_CTX、win=1 整窗交叉熵。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lang.h"

static unsigned char *read_all(const char *p, long *n)
{
    FILE *f = fopen(p, "rb");
    unsigned char *b;
    long sz;

    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    sz = ftell(f);
    if (sz <= 0) { fclose(f); return NULL; }
    if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }
    b = (unsigned char *)malloc((size_t)sz);
    if (!b) { fclose(f); return NULL; }
    if (fread(b, 1, (size_t)sz, f) != (size_t)sz) { free(b); fclose(f); return NULL; }
    fclose(f);
    *n = sz;
    return b;
}

static unsigned rnd_s = 12345u;
static unsigned rnd(void)
{
    rnd_s = rnd_s * 1103515245u + 12345u;
    return rnd_s >> 8;
}

int main(int argc, char **argv)
{
    unsigned char *sb;
    long sn = 0, ntok;
    unsigned short ctx[BP_CTX];
    FILE *fp;
    int wins, i, got = 0;
    double sum = 0.0;

    if (argc < 3) {
        fprintf(stderr, "usage: std_nats <state> <corpus.u16> [wins]\n");
        return 2;
    }
    wins = argc > 3 ? atoi(argv[3]) : 16;
    if (wins <= 0) wins = 16;

    bp_init();
    bp_set_std(1);
    bps_set_fwd_only(1);   /* 只算损失，不建那 990 MB 的梯度块 */

    sb = read_all(argv[1], &sn);
    if (!sb) { fprintf(stderr, "cannot read state %s\n", argv[1]); return 1; }
    if (!bp_set(sb, (mem_u32)sn)) {
        fprintf(stderr, "state rejected（形状或长度对不上）: %ld bytes\n", sn);
        free(sb);
        return 1;
    }
    printf("loaded %s (%ld bytes)\n", argv[1], sn);

    fp = fopen(argv[2], "rb");
    if (!fp) { fprintf(stderr, "cannot read corpus %s\n", argv[2]); free(sb); return 1; }
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); free(sb); return 1; }
    ntok = ftell(fp) / 2;
    if (ntok <= (long)BP_CTX) {
        fprintf(stderr, "corpus too short: %ld tokens\n", ntok);
        fclose(fp);
        free(sb);
        return 1;
    }
    /*
     * 语料不整份读进来：一份 500~700 MB，读进内存光它就让工作集多出几百 MB，
     * 而每窗只要 BP_CTX 个 token。与 std_train 同法：随机 offset 直接 seek。
     */
    printf("corpus %s: %ld tokens\n", argv[2], ntok);

    for (i = 0; i < wins; i++) {
        long off = (long)(rnd() % (unsigned)(ntok - (long)BP_CTX));
        double l;

        if (fseek(fp, off * 2, SEEK_SET) != 0) break;
        if (fread(ctx, sizeof(unsigned short), BP_CTX, fp) != (size_t)BP_CTX) break;
        /* 与 std_train 逐字一致：base 取末位、win=1、target 传末位自己 */
        l = bps_loss_window(ctx, (int)BP_CTX - 1, ctx[BP_CTX - 1], 1);
        if (l != l || l > 1e30) {   /* NaN / 爆掉：不往平均里掺 */
            printf("  win %2d off %ld  损失异常 %.4f，跳过\n", i, off, l);
            continue;
        }
        sum += l;
        got++;
        if (i < 4) printf("  win %2d off %ld  %.4f\n", i, off, l);
    }

    if (!got) { printf("没有一窗算出有效损失\n"); free(sb); return 1; }
    printf("nats = %.4f   （%d 窗，每 token %.4f bits）\n",
           sum / (double)got, got, sum / (double)got / 0.6931471805599453);

    free(sb);
    return 0;
}
