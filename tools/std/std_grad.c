/* 梯度检查入口：小配置下跑 bpstd_gradcheck，最大相对误差超阈值就返回非零。
 *
 * 用法：std_grad [per_tbl] [eps]
 *   每张表抽 per_tbl 个元素做中心差分，eps 是差分步长。
 *
 * 只在小配置下有意义（VOCAB=16 DIM=8 LAYER=2 CTX=4）：
 * 全尺寸一次前向几百毫秒，校验要跑几百次，不现实。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lang.h"

int main(int argc, char **argv)
{
    unsigned short ctx[BP_CTX];
    int i, per = argc > 1 ? atoi(argv[1]) : 4;
    double eps = argc > 2 ? atof(argv[2]) : 1e-3;
    double worst;
    char detail[512];

    for (i = 0; i < BP_CTX; i++)
        ctx[i] = (unsigned short)((i * 3 + 1) % BP_VOCAB);
    ctx[BP_CTX - 1] = (unsigned short)(BP_VOCAB - 1);

    bp_init();
    worst = bpstd_gradcheck(ctx, BP_CTX - 1,
                            (unsigned int)((ctx[BP_CTX - 1] + 1) % BP_VOCAB),
                            per, eps, detail, sizeof(detail));

    printf("gradcheck: max_rel=%.6e  %s\n", worst, detail);
    printf("gradcheck: %s （阈值 1e-3）\n", worst < 1e-3 ? "PASS" : "FAIL");
    return worst < 1e-3 ? 0 : 1;
}
