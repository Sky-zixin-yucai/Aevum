#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "stream.h"

/*
 * 文件偏移用 64 位：语料上 G 是两千兆字节，long 在 Windows 上只有 32 位，
 * 超两 G 直接翻负，而且不报错，读到的是别的段。
 */
#if defined(_WIN32)
#include <io.h>
#define ST_SEEK(f, off) _fseeki64((f), (off), SEEK_SET)
#define ST_TELL(f) _ftelli64(f)
#else
#define ST_SEEK(f, off) fseeko((f), (off_t)(off), SEEK_SET)
#define ST_TELL(f) ftello(f)
#endif

static int st_fill(stream *s, size_t pos)
{
    size_t want = s->cap;

    if (pos >= s->total)
        return 0;
    if (pos + want > s->total)
        want = s->total - pos;
    if (!want)
        return 0;
    if (ST_SEEK((FILE *)s->f, (long long)pos * 2))
        return 0;
    s->len = fread(s->buf, sizeof(unsigned short), want, (FILE *)s->f);
    s->pos = pos;
    return s->len > 0;
}

int st_open(stream *s, const char *path, size_t cap)
{
    FILE *f;
    long long sz;

    if (!s || !path || cap < 1)
        return 0;
    memset(s, 0, sizeof *s);
    f = fopen(path, "rb");
    if (!f)
        return 0;
    s->buf = (unsigned short *)malloc(cap * sizeof(unsigned short));
    if (!s->buf) {
        fclose(f);
        return 0;
    }
    if (fseek(f, 0, SEEK_END) || (sz = ST_TELL(f)) < 0) {
        free(s->buf);
        s->buf = NULL;
        fclose(f);
        return 0;
    }
    s->f = f;
    s->cap = cap;
    s->total = (size_t)(sz / 2);
    return 1;
}

void st_close(stream *s)
{
    if (!s)
        return;
    if (s->f)
        fclose((FILE *)s->f);
    free(s->buf);
    s->f = NULL;
    s->buf = NULL;
    s->cap = 0;
    s->len = 0;
}

int st_take(stream *s, size_t pos, unsigned short *out, size_t n)
{
    if (!s || !s->buf || !out || n < 1)
        return 0;
    if (pos > s->total || pos + n > s->total)
        return 0;
    if (pos < s->pos || pos + n > s->pos + s->len) {
        if (!st_fill(s, pos))
            return 0;
    }
    memcpy(out, s->buf + (pos - s->pos), n * sizeof(unsigned short));
    return 1;
}

size_t st_total(const stream *s)
{
    return s ? s->total : 0;
}
