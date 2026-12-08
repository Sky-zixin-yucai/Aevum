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
 * 编辑器不装 CUDA、也不按 nvcc 的去查头，那就用本地替身，别让编辑器替一个
 * 它根本没有的运行时发红；真编译这一路仍是原样的 cuda_runtime.h。
 */
#if defined(__INTELLISENSE__)
#include "cuda_ide.h"
#else
#include <cuda_runtime.h>
#endif

#endif /* AE_FWD_PRELUDE_H */
