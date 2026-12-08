/*
 * 编辑器替身：CUDA 运行时的一小片声明面。
 *
 * 这份头只在 IntelliSense 里生效（nvcc 从不定义 __INTELLISENSE__，所以真编译
 * 完全看不到它）。放它有两个原因：
 *
 *   一、本机 CUDA 头按宿主编译器版本做检查，编辑器若不是用 nvcc 那一路的去
 *        查头，会一路红到根上；这份替身把用到的名字声明齐，红线就没了根。
 *   二、换机器、换编辑器都不必再依赖 CUDA 装在哪，读代码的人不装 CUDA 也
 *        能正常跳转。
 *
 * 这里没有实现：全部返回 0 / 空。它只为了让编辑器认出名字。
 */
#ifndef AE_CUDA_IDE_H
#define AE_CUDA_IDE_H

#if defined(__INTELLISENSE__)

#define AE_CUDA_IDE 1

/* 内核修饰符与栅栏：编辑器里退化成空。 */
#define __device__
#define __host__
#define __global__
#define __shared__
#define __constant__
#define __managed__
#define __launch_bounds__(...)
#define __syncthreads() ((void)0)
#define __syncwarp() ((void)0)
#define __threadfence() ((void)0)

/* 内建下标：三维，给 x/y/z 三个成员就够跳转了。 */
struct ae_ide_dim3 {
    unsigned x;
    unsigned y;
    unsigned z;
};

static const struct ae_ide_dim3 threadIdx = { 0u, 0u, 0u };
static const struct ae_ide_dim3 blockIdx = { 0u, 0u, 0u };
static const struct ae_ide_dim3 blockDim = { 256u, 1u, 1u };
static const struct ae_ide_dim3 gridDim = { 1u, 1u, 1u };

/* 原子：只声明实际用到的两种。 */
static unsigned long long atomicAdd(unsigned long long *p, unsigned long long v)
{
    (void)p;
    return v;
}

static int atomicMax(int *p, int v)
{
    (void)p;
    return v;
}

/* 运行时调用：只声明签名。 */
typedef int cudaError_t;

#define cudaSuccess ((cudaError_t)0)
#define cudaMemcpyHostToDevice 1
#define cudaMemcpyDeviceToHost 2
#define cudaMemcpyDeviceToDevice 3

struct cudaDeviceProp {
    char name[256];
    int multiProcessorCount;
    int maxThreadsPerMultiProcessor;
    int maxThreadsPerBlock;
    int sharedMemPerBlock;
};

struct cudaEvent_st { int unused; };
typedef struct cudaEvent_st *cudaEvent_t;

static cudaError_t cudaGetDeviceProperties(struct cudaDeviceProp *p, int dev)
{
    (void)p;
    (void)dev;
    return cudaSuccess;
}

static cudaError_t cudaMalloc(void **p, unsigned long long n)
{
    (void)p;
    (void)n;
    return cudaSuccess;
}

static cudaError_t cudaMemcpy(void *d, const void *s, unsigned long long n,
                              int kind)
{
    (void)d;
    (void)s;
    (void)n;
    (void)kind;
    return cudaSuccess;
}

static cudaError_t cudaMemset(void *d, int v, unsigned long long n)
{
    (void)d;
    (void)v;
    (void)n;
    return cudaSuccess;
}

static cudaError_t cudaFree(void *p)
{
    (void)p;
    return cudaSuccess;
}

static cudaError_t cudaDeviceSynchronize(void)
{
    return cudaSuccess;
}

static cudaError_t cudaGetLastError(void)
{
    return cudaSuccess;
}

static const char *cudaGetErrorString(cudaError_t e)
{
    (void)e;
    return "";
}

static cudaError_t cudaEventCreate(cudaEvent_t *e)
{
    (void)e;
    return cudaSuccess;
}

static cudaError_t cudaEventRecord(cudaEvent_t e)
{
    (void)e;
    return cudaSuccess;
}

static cudaError_t cudaEventSynchronize(cudaEvent_t e)
{
    (void)e;
    return cudaSuccess;
}

static cudaError_t cudaEventElapsedTime(float *ms, cudaEvent_t a, cudaEvent_t b)
{
    (void)ms;
    (void)a;
    (void)b;
    return cudaSuccess;
}

#endif /* __INTELLISENSE__ */

#endif /* AE_CUDA_IDE_H */
