/*
 * 两份 .cu 的第一层头。
 *
 * 编辑器给 CUDA 文件建 IntelliSense 预编译头时，停止点压在第一个 include
 * 的末尾；如果那份头里带 extern "C" 链接块（cuda_runtime.h 就是），它会
 * 拒绝生成并抛 "头停止点不能位于链接块中"。这里把系统头统一收在一份纯声明
 * 的头里，停止点落在本文件的末尾（顶层、无链接块），告警就没有由头了。
 */
#ifndef AE_FWD_PRELUDE_H
#define AE_FWD_PRELUDE_H

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * 三路判据，保证任何时刻只有一份 cudaDeviceProp、一份 atomicAdd：
 *
 *   __CUDACC__        真编译（nvcc）或编辑器把 .cu 按 cuda-cpp 处理。这一路
 *                     已经带了 CUDA 的 includePath 和 intrinsics，直接真头。
 *   AE_CUDA_IDE       显式要替身（配置里开关打开，没装 CUDA 的机器读代码）。
 *   __INTELLISENSE__  别的编辑器默认走替身。
 *
 * 优先级必须先判 __CUDACC__。cuda-cpp 模式下扩展自己就把 CUDA 内建声明灌
 * 进来了，此时再 include 替身就是两份，成员表落在替身那份上，clockRate 这类
 * 只会越补越红。
 */
#if defined(__CUDACC__)
#include <cuda_runtime.h>
#elif defined(AE_CUDA_IDE) || defined(__INTELLISENSE__)
#include "cuda_ide.h"
#else
#include <cuda_runtime.h>
#endif

#endif /* AE_FWD_PRELUDE_H */
