#ifndef FORTUNA_PIPE_H
#define FORTUNA_PIPE_H

#include "types.h"

#define PIPE_MAX 4u
#define PIPE_CAPACITY 64u

#define PIPE_READ 0u
#define PIPE_WRITE 1u
#define PIPE_WOULD_BLOCK (-2)
/* 无读端写返回公开 EPIPE(-32)，syscall 层据此投递 SIGPIPE。 */
#define PIPE_NO_READER (-32)

/*
 * F003.2：匿名管道对象。缓冲区是 64 字节环形队列，读写端分别计数；
 * 同一个 pipe 可以被 fork 后的多个 fd 表共享，每个端点引用一次。
 */
struct pipe {
    u8 buf[PIPE_CAPACITY];
    u32 head;
    u32 tail;
    u32 count;
    u16 readers;
    u16 writers;
    u8 used;
    u8 reserved;
};

struct pipe *pipe_alloc(void);
void pipe_acquire(struct pipe *p, u8 side);
void pipe_release(struct pipe *p, u8 side);
int pipe_read(struct pipe *p, void *buf, u32 len);
int pipe_write(struct pipe *p, const void *buf, u32 len);
u32 pipe_live_count(void);

#endif
