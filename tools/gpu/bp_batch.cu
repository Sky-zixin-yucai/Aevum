/*
 * 四层搬运对照：每层两种喂法，逐位比，再比吞吐。
 *
 *   naive：一个窗一块，每块把整张权重扫一遍——现状 pp_run 的喂法。
 *   tile ：窗成组（TM 窗一块），权重驻留，一块权重喂满 TM 个窗。
 *
 * 四层取的是 12M 档真实形状（K 小、N 大）：
 *   cfw  K=1024  N=3328        每窗 13.6 MB
 *   cvk  K=128   N=19968       每窗 10.2 MB
 *   w1   K=16    N=131072      每窗 8.4 MB
 *   e    K=128   N=16384       每窗 8.4 MB
 */
#include <cuda_runtime.h>
#include <stdio.h>
#include <stdlib.h>

#define BSHIFT 20
#define M 256
#define TM 32
#define TN 32
#define NT 256

__global__ void naive(const int *A, const int *B, int *C, int n, int k)
{
    int s = blockIdx.x;
    const int *a = A + (size_t)s * k;
    int i;

    for (i = threadIdx.x; i < n; i += blockDim.x) {
        long acc = 0;
        int j;

        for (j = 0; j < k; j++)
            acc += ((long)a[j] * B[(size_t)i * k + j]) >> BSHIFT;
        C[(size_t)s * n + i] = (int)acc;
    }
}

template <int TM_, int TN_, int KB_>
__global__ void tile(const int *A, const int *B, int *C, int n, int k, int mt)
{
    extern __shared__ int sm[];
    int *sa = sm;                 /* TM x KB */
    int *sb = sm + TM_ * KB_;     /* TN x KB */
    int tm = blockIdx.y;
    int tn = blockIdx.x;
    int col = threadIdx.x % TN_;
    int row = threadIdx.x / TN_;
    long acc[TM_ / (NT / TN_)];
    int kb, i, j, q;

    for (q = 0; q < TM_ / (NT / TN_); q++)
        acc[q] = 0;
    for (kb = 0; kb < k; kb += KB_) {
        int km = (k - kb) < KB_ ? (k - kb) : KB_;

        for (i = threadIdx.x; i < TM_ * KB_; i += blockDim.x) {
            int r = i / KB_;
            int c = i % KB_;

            sa[i] = (c < km && tm * TM_ + r < mt)
                        ? A[(size_t)(tm * TM_ + r) * k + kb + c] : 0;
        }
        for (i = threadIdx.x; i < TN_ * KB_; i += blockDim.x) {
            int r = i / KB_;
            int c = i % KB_;

            sb[i] = (c < km) ? B[(size_t)(tn * TN_ + r) * k + kb + c] : 0;
        }
        __syncthreads();
        for (j = 0; j < km; j++) {
            int b = sb[col * KB_ + j];

            for (q = 0; q < TM_ / (NT / TN_); q++)
                acc[q] += ((long)sa[(row + q * (NT / TN_)) * KB_ + j] * b) >> BSHIFT;
        }
        __syncthreads();
    }
    for (q = 0; q < TM_ / (NT / TN_); q++) {
        int mi = tm * TM_ + row + q * (NT / TN_);

        if (mi < mt)
            C[(size_t)mi * n + tn * TN_ + col] = (int)acc[q];
    }
}

static int run(const char *name, int n, int k, int wide)
{
    int *ha, *hb, *hc1, *hc2, *da, *db, *dc1, *dc2;
    cudaEvent_t e0, e1;
    float ms_a, ms_b;
    long cnt = (long)n * k;
    int tm0 = wide ? 32 : 16;
    int tn0 = wide ? 32 : 16;
    size_t smb = (size_t)(tm0 + tn0) * k * 4;

    if ((long)M * n > 400000000L) {
        printf("%-5s 跳过：C 太大\n", name);
        return 0;
    }
    ha = (int *)malloc((size_t)M * k * 4);
    hb = (int *)malloc((size_t)n * k * 4);
    hc1 = (int *)malloc((size_t)M * n * 4);
    hc2 = (int *)malloc((size_t)M * n * 4);
    for (long i = 0; i < (long)M * k; i++)
        ha[i] = (int)((i * 37 % 2001) - 1000);
    for (long i = 0; i < cnt; i++)
        hb[i] = (int)((i * 17 % 2001) - 1000);
    cudaMalloc((void **)&da, (size_t)M * k * 4);
    cudaMalloc((void **)&db, (size_t)n * k * 4);
    cudaMalloc((void **)&dc1, (size_t)M * n * 4);
    cudaMalloc((void **)&dc2, (size_t)M * n * 4);
    cudaMemcpy(da, ha, (size_t)M * k * 4, cudaMemcpyHostToDevice);
    cudaMemcpy(db, hb, (size_t)cnt * 4, cudaMemcpyHostToDevice);
    cudaEventCreate(&e0);
    cudaEventCreate(&e1);

    cudaEventRecord(e0);
    naive<<<M, NT>>>(da, db, dc1, n, k);
    cudaEventRecord(e1);
    cudaEventSynchronize(e1);
    cudaEventElapsedTime(&ms_a, e0, e1);

    cudaGetLastError();
    cudaEventRecord(e0);
    if (wide) {
        tile<32, 32, 128><<<dim3((n + 31) / 32, (M + 31) / 32), NT, 32 * 1024>>>(da, db, dc2, n, k, M);
    } else {
        tile<16, 16, 128><<<dim3((n + 15) / 16, (M + 15) / 16), NT, 32 * 1024>>>(da, db, dc2, n, k, M);
    }
    cudaEventRecord(e1);
    cudaEventSynchronize(e1);
    cudaEventElapsedTime(&ms_b, e0, e1);
    {
        cudaError_t be = cudaGetLastError();

        if (be != cudaSuccess) {
            printf("%-5s tile launch fail: %s (smem %.0f KB)\n", name,
                   cudaGetErrorString(be), smb / 1024.0);
            return 1;
        }
    }

    cudaMemcpy(hc1, dc1, (size_t)M * n * 4, cudaMemcpyDeviceToHost);
    cudaMemcpy(hc2, dc2, (size_t)M * n * 4, cudaMemcpyDeviceToHost);
    {
        long diff = 0;

        for (long i = 0; i < (long)M * n; i++)
            if (hc1[i] != hc2[i])
                diff++;
        printf("%-5s K=%-6d N=%-7d 每窗 %5.1f MB  差 %ld  naive %8.1f 窗/秒  tile %9.1f 窗/秒  快 %.1f 倍\n",
               name, k, n, (double)n * k * 4 / 1048576.0, diff,
               M / (ms_a / 1000.0), M / (ms_b / 1000.0),
               (M / (ms_b / 1000.0)) / (M / (ms_a / 1000.0)));
    }
    cudaFree(da);
    cudaFree(db);
    cudaFree(dc1);
    cudaFree(dc2);
    free(ha);
    free(hb);
    free(hc1);
    free(hc2);
    return 0;
}

int main(void)
{
    printf("窗数 M=%d，块 %d 线程；宽层 32x32，窄层 16x16\n", M, NT);
    run("cfw", 3328, 1024, 0);
    run("cvk", 19968, 128, 1);
    run("w1", 131072, 16, 1);
    run("e", 16384, 128, 1);
    return 0;
}
