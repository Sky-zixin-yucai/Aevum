/*
 * 读 .act 里某一段权重，报它的形状。
 *
 *   wstat <file> <off项> <项数>
 *
 * 只回答一个问题：这段权重是不是贴到夹子上去了。崩掉以后 logits 打满，
 * 得先知道是哪张表先撞墙，而不是接着猜学习率。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
    FILE *f;
    long off, cnt, i;
    int *buf;
    long at_cap = 0, over_half = 0;
    double sum = 0, sum_abs = 0;
    int mn = 0, mx = 0;
    const int BONE = 1 << 20;

    if (argc < 4) {
        fprintf(stderr, "usage: wstat <act> <offitems> <count>\n");
        return 2;
    }
    f = fopen(argv[1], "rb");
    if (!f) {
        fprintf(stderr, "open failed: %s\n", argv[1]);
        return 1;
    }
    off = atol(argv[2]);
    cnt = atol(argv[3]);
    buf = (int *)malloc((size_t)cnt * sizeof(int));
    if (!buf)
        return 1;
    if (fseek(f, 8 + off * 4, SEEK_SET) != 0) {
        fprintf(stderr, "seek failed\n");
        return 1;
    }
    if ((long)fread(buf, sizeof(int), (size_t)cnt, f) != cnt) {
        fprintf(stderr, "read short\n");
        return 1;
    }
    fclose(f);
    mn = mx = buf[0];
    for (i = 0; i < cnt; i++) {
        int v = buf[i];
        long a = v < 0 ? -(long)v : (long)v;

        if (v < mn)
            mn = v;
        if (v > mx)
            mx = v;
        sum += (double)v;
        sum_abs += (double)a;
        if (a >= BONE - 8)
            at_cap++;
        if (a > BONE / 2)
            over_half++;
    }
    printf("%s off=%ld n=%ld\n", argv[1], off, cnt);
    printf("  min %d  max %d  mean %.1f  |mean| %.1f\n", mn, mx,
           sum / (double)cnt, sum_abs / (double)cnt);
    printf("  |v|>=BONE %ld (%.2f%%)   |v|>BONE/2 %ld (%.2f%%)\n", at_cap,
           100.0 * (double)at_cap / (double)cnt, over_half,
           100.0 * (double)over_half / (double)cnt);
    return 0;
}
