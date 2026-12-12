#ifndef AEVUM_DRIVE_STREAM_H
#define AEVUM_DRIVE_STREAM_H

#include <stddef.h>

/*
 * 顺序读一个 u16 语料文件，不一次性进内存。
 *
 * 训练是顺序前进一个窗口，所以缓冲只要比窗口大得多就够了：读一块、
 * 用完、到边界再读下一块。文件多大都行，内存恒定。
 */
typedef struct {
    void *f;              /* FILE *，这里不暴露 stdio 头 */
    unsigned short *buf;
    size_t cap;           /* 缓冲容量（字数） */
    size_t len;           /* 缓冲里当前有效字数 */
    size_t pos;           /* 缓冲起点在文件里的位置（字） */
    size_t total;         /* 文件总字数 */
} stream;

/* 打开；cap 是缓冲字数（建议 1<<20），失败返回 0。 */
int st_open(stream *s, const char *path, size_t cap);
void st_close(stream *s);

/* 取文件里从 pos 起的 n 个字。pos+n 越界返回 0。 */
int st_take(stream *s, size_t pos, unsigned short *out, size_t n);

/* 文件总字数。 */
size_t st_total(const stream *s);

#endif
