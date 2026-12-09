/*
 * 搬运探针：同一份权重，两种喂法。
 *
 *   naive：一个窗一块，每块把整张 B 扫一遍——现状 k_run 的喂法。
 *   tile ：窗成组，权重按块驻留，一块权重喂满 TM 个窗。
 *
 * 只做最重的那一层（输出层 e：K=BP_EMB，N=BP_OUT），定点 Q20 累加，
 * k 维顺序累加，两种喂法结果必须逐位相同。目的不是模型，是量搬运。
 */
#include <cuda_runtime.h>
#include <stdio.h>
#include <stdlib.h>

#define K 128
#define N 16384
#define M 4096
#define TM 64
#define TN 16
#define BSHIFT 20

/* 现状：一窗一块，整张 B 全扫。 */
__global__ void naive(const int *A, const int *B, int *C)
{
    int s = blockIdx.x;
    const int *a = A + (size_t)s * K;
    int i;

    for (i = threadIdx.x; i < N; i += blockDim.x) {
        long acc = 0;
        int k;

        for (k = 0; k < K; k++)
            acc += ((long)a[k] * B[(size_t)i * K + k]) >> BSHIFT;
        C[(size_t)s * N + i] = (int)acc;
    }
}

/* 改进：块内驻留 B 的 TN 行与 A 的 TM 行，一份权重喂 TM 个窗。 */
__global__ void tile(const int *A, const int *B, int *C, int mt)
{
    __shared__ int sa[TM][K];
    __shared__ int sb[TN][K];
    int tm = blockIdx.y;
    int tn = blockIdx.x;
    int row = threadIdx.x / TN;   /* 0..15，每线程再摊四行 */
    int col = threadIdx.x % TN;   /* 0..TN-1 */
    long acc[4];
    int k, q;

    for (q = 0; q < 4; q++)
        acc[q] = 0;
    for (k = threadIdx.x; k < TM * K; k += blockDim.x)
        sa[k / K][k % K] = (tm * TM + k / K < mt) ? A[(size_t)(tm * TM + k / K) * K + k % K] : 0;
    for (k = threadIdx.x; k < TN * K; k += blockDim.x)
        sb[k / K][k % K] = B[(size_t)(tn * TN + k / K) * K + k % K];
    __syncthreads();

    for (k = 0; k < K; k++) {
        int b = sb[col][k];

        for (q = 0; q < 4; q++)
            acc[q] += ((long)sa[row + q * 16][k] * b) >> BSHIFT;
    }

    for (q = 0; q < 4; q++) {
        int mi = tm * TM + row + q * 16;

        if (mi < mt)
            C[(size_t)mi * N + tn * TN + col] = (int)acc[q];
    }
}

static int *alloc_w(size_t n)
{
    int *p = NULL;

    cudaMalloc((void **)&p, n * sizeof(int));
    return p;
}

int main(void)
{
    int *ha, *hb, *hc1, *hc2;
    int *da, *db, *dc1, *dc2;
    cudaEvent_t e0, e1;
    float ms_naive, ms_tile;
    size_t mt = M;
    int i;

    ha = (int *)malloc((size_t)M * K * sizeof(int));
    hb = (int *)malloc((size_t)N * K * sizeof(int));
    hc1 = (int *)malloc((size_t)M * N * sizeof(int));
    hc2 = (int *)malloc((size_t)M * N * sizeof(int));
    for (i = 0; i < M * K; i++)
        ha[i] = (i * 37 % 1000) - 500;
    for (i = 0; i < N * K; i++)
        hb[i] = (i * 17 % 1000) - 500;

    da = alloc_w((size_t)M * K);
    db = alloc_w((size_t)N * K);
    dc1 = alloc_w((size_t)M * N);
    dc2 = alloc_w((size_t)M * N);
    cudaMemcpy(da, ha, (size_t)M * K * 4, cudaMemcpyHostToDevice);
    cudaMemcpy(db, hb, (size_t)N * K * 4, cudaMemcpyHostToDevice);

    cudaEventCreate(&e0);
    cudaEventCreate(&e1);

    cudaEventRecord(e0);
    naive<<<M, 256>>>(da, db, dc1);
    cudaEventRecord(e1);
    cudaEventSynchronize(e1);
    cudaEventElapsedTime(&ms_naive, e0, e1);

    cudaEventRecord(e0);
    tile<<<dim3((N + TN - 1) / TN, (M + TM - 1) / TM), 256>>>(da, db, dc2, (int)mt);
    cudaEventRecord(e1);
    cudaEventSynchronize(e1);
    cudaEventElapsedTime(&ms_tile, e0, e1);

    cudaMemcpy(hc1, dc1, (size_t)M * N * 4, cudaMemcpyDeviceToHost);
    cudaMemcpy(hc2, dc2, (size_t)M * N * 4, cudaMemcpyDeviceToHost);
    {
        int diff = 0, q;

        for (q = 0; q < M * N; q++)
            if (hc1[q] != hc2[q]) {
                diff++;
                if (diff < 4)
                    fprintf(stderr, "差 %d: %d vs %d\n", q, hc1[q], hc2[q]);
            }
        fprintf(stderr, "逐位比对：%d 个元素，差 %d 个\n", M * N, diff);
    }
    fprintf(stderr, "naive %.3f ms = %.0f 窗/秒\n", ms_naive, M / (ms_naive / 1000.0));
    fprintf(stderr, "tile  %.3f ms = %.0f 窗/秒\n", ms_tile, M / (ms_tile / 1000.0));
    fprintf(stderr, "权重体积 %.2f MB，naive 每窗读一遍 = %.1f GB，tile 摊 %.0f 倍\n",
            (double)N * K * 4 / 1048576.0,
            (double)M * N * K * 4 / 1e9, (double)TM);
    return 0;
}
