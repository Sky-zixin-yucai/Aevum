#include "block_cache.h"

#include "drivers/virtio_blk.h"

struct cache_entry {
    u32 sector;
    u8 data[BLOCK_CACHE_BLOCK_SIZE];
    u8 valid;
};

static struct cache_entry cache[BLOCK_CACHE_SLOTS];
static u32 hits;
static u32 misses;
static u32 writes;
static u32 next_slot;

void block_cache_init(void)
{
    u32 i;

    for (i = 0; i < BLOCK_CACHE_SLOTS; i++)
        cache[i].valid = 0;
    hits = 0;
    misses = 0;
    writes = 0;
    next_slot = 0;
}

static u32 find_slot(u32 sector)
{
    u32 i;

    for (i = 0; i < BLOCK_CACHE_SLOTS; i++) {
        if (cache[i].valid && cache[i].sector == sector)
            return i;
    }
    return BLOCK_CACHE_SLOTS;
}

static u32 pick_slot(void)
{
    u32 i;

    for (i = 0; i < BLOCK_CACHE_SLOTS; i++) {
        if (!cache[i].valid)
            return i;
    }
    i = next_slot;
    next_slot = (next_slot + 1u) % BLOCK_CACHE_SLOTS;
    return i;
}

static void cache_put(u32 sector, const u8 *data)
{
    u32 slot = pick_slot();
    u32 i;

    for (i = 0; i < BLOCK_CACHE_BLOCK_SIZE; i++)
        cache[slot].data[i] = data[i];
    cache[slot].sector = sector;
    cache[slot].valid = 1;
}

int block_read(u32 sector, void *buf)
{
    u32 slot;
    u32 i;

    if (buf == 0)
        return -1;

    slot = find_slot(sector);
    if (slot != BLOCK_CACHE_SLOTS) {
        for (i = 0; i < BLOCK_CACHE_BLOCK_SIZE; i++)
            ((u8 *)buf)[i] = cache[slot].data[i];
        hits++;
        return 0;
    }

    misses++;
    if (virtio_blk_read(sector, buf) != 0)
        return -2;
    cache_put(sector, (const u8 *)buf);
    return 0;
}

int block_write(u32 sector, const void *buf)
{
    u32 slot;

    if (buf == 0)
        return -1;
    if (virtio_blk_write(sector, buf) != 0) {
        slot = find_slot(sector);
        if (slot != BLOCK_CACHE_SLOTS)
            cache[slot].valid = 0;
        return -2;
    }

    slot = find_slot(sector);
    if (slot != BLOCK_CACHE_SLOTS) {
        u32 i;

        for (i = 0; i < BLOCK_CACHE_BLOCK_SIZE; i++)
            cache[slot].data[i] = ((const u8 *)buf)[i];
        writes++;
        return 0;
    }

    cache_put(sector, (const u8 *)buf);
    writes++;
    return 0;
}

u32 block_cache_hits(void)
{
    return hits;
}

u32 block_cache_misses(void)
{
    return misses;
}

u32 block_cache_writes(void)
{
    return writes;
}
