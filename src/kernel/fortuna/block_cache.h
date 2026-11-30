#ifndef FORTUNA_BLOCK_CACHE_H
#define FORTUNA_BLOCK_CACHE_H

#include "types.h"

#define BLOCK_CACHE_BLOCK_SIZE 512u
#define BLOCK_CACHE_SLOTS 8u

void block_cache_init(void);
int block_read(u32 sector, void *buf);
int block_write(u32 sector, const void *buf);
u32 block_cache_hits(void);
u32 block_cache_misses(void);
u32 block_cache_writes(void);

#endif
