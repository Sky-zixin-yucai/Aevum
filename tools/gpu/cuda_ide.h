/*
 * 编辑器替身：CUDA 运行时的一小片声明面。
 *
 * 只在编辑器那一侧生效：`.vscode` 的 GPU 配置定义 AE_CUDA_IDE，IntelliSense
 * 自带 __INTELLISENSE__；nvcc 两个都没有，走真头。两边不并存，否则会出现
 * 两份 cudaDeviceProp、两份 atomicAdd，补一个成员反而多一处红。
 *
 * 这里没有实现：全部返回 0 / 空。它只为了让编辑器认出名字。
 */
#ifndef AE_CUDA_IDE_H
#define AE_CUDA_IDE_H

#if !defined(__CUDACC__) && (defined(AE_CUDA_IDE) || defined(__INTELLISENSE__))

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

/* 原子：照实际用到的类型各给一个。少一个就会出现"没有与参数列表匹配的
 * 重载函数 atomicAdd"，而且只在主机侧编时出现——设备侧由 CUDA 头提供。 */
static unsigned long long atomicAdd(unsigned long long *p, unsigned long long v)
{
    (void)p;
    return v;
}

static unsigned int atomicAdd(unsigned int *p, unsigned int v)
{
    (void)p;
    return v;
}

static int atomicAdd(int *p, int v)
{
    (void)p;
    return v;
}

static long long atomicAdd(long long *p, long long v)
{
    (void)p;
    return v;
}

static unsigned int atomicOr(unsigned int *p, unsigned int v)
{
    (void)p;
    return v;
}

static int atomicOr(int *p, int v)
{
    (void)p;
    return v;
}

static unsigned int atomicAnd(unsigned int *p, unsigned int v)
{
    (void)p;
    return v;
}

static int atomicExch(int *p, int v)
{
    (void)p;
    return v;
}

static int atomicMax(int *p, int v)
{
    (void)p;
    return v;
}

static unsigned int atomicMax(unsigned int *p, unsigned int v)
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

/* 字段按 CUDA 12 的 cudaDeviceProp 常见面铺开：编辑器里只认名字，
 * 少一个就会报“类没有成员 ...”，而真编译用的是 CUDA 自己的头。 */
struct cudaDeviceProp {
    char name[256];
    unsigned long long totalGlobalMem;
    unsigned long long sharedMemPerBlock;
    int regsPerBlock;
    int warpSize;
    unsigned long long memPitch;
    int maxThreadsPerBlock;
    int maxThreadsDim[3];
    int maxGridSize[3];
    int clockRate;                  /* kHz，老字段，CUDA 12 仍保留 */
    unsigned long long totalConstMem;
    int major;
    int minor;
    unsigned long long textureAlignment;
    int deviceOverlap;
    int multiProcessorCount;
    int kernelExecTimeoutEnabled;
    int integrated;
    int canMapHostMemory;
    int computeMode;
    int maxThreadsPerMultiProcessor;
    unsigned long long sharedMemPerMultiprocessor;
    int regsPerMultiprocessor;
    int managedMemory;
    int concurrentManagedAccess;
    int memoryClockRate;
    int memoryBusWidth;
    int l2CacheSize;
    int persistingL2CacheMaxSize;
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

/*
 * 洗牌、时钟、按符号名传参的几个。真 CUDA 用模板收符号名，这里照做：
 * 写成 void* 会让 cudaMemcpyToSymbol(<符号>, ...) 在编辑器里报类型不匹配，
 * 而真编译（nvcc）走的是 CUDA 自带的头，看不到这一份。
 */
template <class T>
static T __shfl_down_sync(unsigned mask, T v, unsigned d, int w = 32)
{
    (void)mask;
    (void)d;
    (void)w;
    return v;
}

template <class T>
static T __shfl_xor_sync(unsigned mask, T v, int lane)
{
    (void)mask;
    (void)lane;
    return v;
}

static long long clock64(void)
{
    return 0;
}

#define cudaFuncAttributeMaxDynamicSharedMemorySize 8

template <class T>
static cudaError_t cudaFuncSetAttribute(T *entry, int attr, int v)
{
    (void)entry;
    (void)attr;
    (void)v;
    return cudaSuccess;
}

template <class T>
static cudaError_t cudaMemcpyToSymbol(T &sym, const void *src,
                                      unsigned long long n,
                                      unsigned long long off = 0, int kind = 0)
{
    (void)sym;
    (void)src;
    (void)n;
    (void)off;
    (void)kind;
    return cudaSuccess;
}

template <class T>
static cudaError_t cudaMemcpyFromSymbol(void *dst, const T &sym,
                                        unsigned long long n,
                                        unsigned long long off = 0, int kind = 0)
{
    (void)dst;
    (void)sym;
    (void)n;
    (void)off;
    (void)kind;
    return cudaSuccess;
}

template <class T>
static cudaError_t cudaGetSymbolAddress(void **p, T &sym)
{
    (void)p;
    (void)sym;
    return cudaSuccess;
}

static cudaError_t cudaMemsetAsync(void *d, int v, unsigned long long n,
                                   void *stream = 0)
{
    (void)d;
    (void)v;
    (void)n;
    (void)stream;
    return cudaSuccess;
}

#endif /* AE_CUDA_IDE || __INTELLISENSE__ */

#endif /* AE_CUDA_IDE_H */
