/*
 * 扫整个 .act，把 |均值| 最大的那几段找出来。
 *
 *   wscan <file> [blockItems=1048576]
 *
 * 崩了以后 logits 打满，总有一张表先撞夹子。逐块看 |mean| 就知道是哪一段。
 */
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
    FILE *f;
    long blk = argc > 2 ? atol(argv[2]) : 1048576;
    long total, off = 0, i;
    int *buf;

    if (argc < 2) {
        fprintf(stderr, "usage: wscan <act> [block]\n");
        return 2;
    }
    f = fopen(argv[1], "rb");
    if (!f) {
        fprintf(stderr, "open failed\n");
        return 1;
    }
    fseek(f, 0, SEEK_END);
    total = (ftell(f) - 8) / 4;
    fseek(f, 8, SEEK_SET);
    buf = (int *)malloc((size_t)blk * sizeof(int));
    if (!buf)
        return 1;
    while (off < total) {
        long n = total - off < blk ? total - off : blk;
        double sum = 0, sa = 0;
        long cap = 0, j;
        int mn, mx;

        if ((long)fread(buf, sizeof(int), (size_t)n, f) != n)
            break;
        mn = mx = buf[0];
        for (j = 0; j < n; j++) {
            int v = buf[j];
            long a = v < 0 ? -(long)v : (long)v;

            if (v < mn) mn = v;
            if (v > mx) mx = v;
            sum += (double)v;
            sa += (double)a;
            if (a >= (1 << 20) - 8) cap++;
        }
        printf("%8ld  n=%8ld  mean %10.0f  |mean| %9.0f  cap %7ld (%.2f%%)  [%d, %d]\n",
               off, n, sum / (double)n, sa / (double)n, cap,
               100.0 * (double)cap / (double)n, mn, mx);
        off += n;
    }
    return 0;
}
