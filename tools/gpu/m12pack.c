/*
 * 12M 权重的散开与合拢。
 *
 * 落盘历来是一个 .act，十三张表按固定次序排在一处；这个工具把它们按器官
 * 切成同名前缀的散文件，同目录留一份 manifest 记长度和次序，再能原样拼回。
 *
 *   pack split <m12.act> <dir>     切开
 *   pack join  <dir> <m12.act>     拼回
 *
 * 切与拼都只搬字节，不做任何数值处理；拼回的 .act 与源逐字节相同。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

typedef int32_t fx;

#define OUT   16384u
#define EMB   128u
#define HID   3328u
#define IN    1024u
#define N     6u
#define W     1u
#define CTX   64u
#define L2W   16u

#define MAGIC 0x42505252u

struct seg {
    const char *name;
    uint64_t bytes;
    uint64_t count;      /* 参数个数（m 区为字节数） */
    int is_meta;         /* 1 表示一字节一参的成熟度 */
};

static struct seg SEGS[] = {
    { "bpe", (uint64_t)OUT * EMB * 4,          (uint64_t)OUT * EMB,          0 },
    { "w1",  (uint64_t)HID * IN * 4,           (uint64_t)HID * IN,           0 },
    { "cfw", (uint64_t)HID * IN * 4,           (uint64_t)HID * IN,           0 },
    { "cvk", (uint64_t)HID * N * W * EMB * 4,  (uint64_t)HID * N * W * EMB,  0 },
    { "cn",  (uint64_t)HID * N * 4,            (uint64_t)HID * N,            0 },
    { "cs",  (uint64_t)HID * 4,                HID,                          0 },
    { "w2",  (uint64_t)HID * L2W * 4,          (uint64_t)HID * L2W,          0 },
    { "b1",  (uint64_t)HID * 4,                HID,                          0 },
    { "wp",  (uint64_t)HID * EMB * 4,          (uint64_t)HID * EMB,          0 },
    { "b2",  (uint64_t)OUT * 4,                OUT,                          0 },
    { "me",  (uint64_t)OUT * EMB,              (uint64_t)OUT * EMB,          1 },
    { "m1",  (uint64_t)HID * IN,               (uint64_t)HID * IN,           1 },
    { "m2",  (uint64_t)HID * EMB,              (uint64_t)HID * EMB,          1 },
    { "pos", (uint64_t)CTX * EMB * 4,          (uint64_t)CTX * EMB,          2 },
    { "att", (uint64_t)(4 + 4 * 4 * EMB * EMB), (uint64_t)(4 * EMB * EMB),    2 },
};
#define NSEG (sizeof(SEGS) / sizeof(SEGS[0]))

static uint64_t total(void)
{
    uint64_t t = 8;
    unsigned int i;
    for (i = 0; i < NSEG; i++) t += SEGS[i].bytes;
    return t;
}

static unsigned char *slurp(const char *p, long *n)
{
    FILE *f = fopen(p, "rb");
    unsigned char *b;
    if (!f) return 0;
    fseek(f, 0, SEEK_END); *n = ftell(f); fseek(f, 0, SEEK_SET);
    b = (unsigned char *)malloc((size_t)*n);
    if (!b) { fclose(f); return 0; }
    if (fread(b, 1, (size_t)*n, f) != (size_t)*n) { fclose(f); free(b); return 0; }
    fclose(f);
    return b;
}

static int putf(const char *dir, const char *name, const unsigned char *p, uint64_t n)
{
    char path[512];
    FILE *f;
    snprintf(path, sizeof path, "%s\\m12.%s", dir, name);
    f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "写不开 %s\n", path); return -1; }
    if (fwrite(p, 1, (size_t)n, f) != (size_t)n) { fclose(f); return -1; }
    fclose(f);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 4) {
        fprintf(stderr, "用法: pack split <m12.act> <dir>\n      pack join <dir> <m12.act>\n");
        return 1;
    }

    if (strcmp(argv[1], "split") == 0) {
        unsigned char *b;
        long n = 0;
        uint32_t magic, step;
        uint64_t off = 8, i;
        char path[512];
        FILE *lg;

        b = slurp(argv[2], &n);
        if (!b) { fprintf(stderr, "读不到 %s\n", argv[2]); return 1; }
        if ((uint64_t)n != total()) {
            fprintf(stderr, "大小不符：%ld，应为 %llu\n", n, (unsigned long long)total());
            return 1;
        }
        memcpy(&magic, b, 4);
        memcpy(&step, b + 4, 4);
        if (magic != MAGIC) { fprintf(stderr, "魔数不符 %08x\n", magic); return 1; }

        for (i = 0; i < NSEG; i++) {
            if (putf(argv[3], SEGS[i].name, b + off, SEGS[i].bytes)) return 1;
            off += SEGS[i].bytes;
        }

        snprintf(path, sizeof path, "%s\\m12.manifest", argv[3]);
        lg = fopen(path, "w");
        if (!lg) { fprintf(stderr, "写不开 manifest\n"); return 1; }
        fprintf(lg, "model=m12\n");
        fprintf(lg, "magic=%08x\n", magic);
        fprintf(lg, "step=%u\n", step);
        fprintf(lg, "bytes=%llu\n", (unsigned long long)total());
        {
            uint64_t params = 0;
            for (i = 0; i < NSEG; i++)
                if (SEGS[i].is_meta == 0) params += SEGS[i].count;
            fprintf(lg, "params=%llu\n", (unsigned long long)params);
        }
        fprintf(lg, "segments=%u\n", (unsigned int)NSEG);
        for (i = 0; i < NSEG; i++)
            fprintf(lg, "seg %u %s %llu %llu %s\n", (unsigned int)i, SEGS[i].name,
                    (unsigned long long)SEGS[i].bytes,
                    (unsigned long long)SEGS[i].count,
                    SEGS[i].is_meta == 1 ? "byte" : (SEGS[i].is_meta == 2 ? "aux" : "fx"));
        fclose(lg);

        free(b);
        printf("split ok: %llu 字节切成 %u 个器官\n",
               (unsigned long long)total(), (unsigned int)NSEG);
        return 0;
    }

    if (strcmp(argv[1], "join") == 0) {
        unsigned char *b;
        uint64_t off = 8, i;
        char path[512];
        FILE *lg;
        uint32_t magic = MAGIC, step = 0;
        long sn = 0;

        snprintf(path, sizeof path, "%s\\m12.manifest", argv[2]);
        lg = fopen(path, "r");
        if (lg) {
            char line[256];
            while (fgets(line, sizeof line, lg)) {
                unsigned int v;
                if (sscanf(line, "magic=%x", &v) == 1) magic = v;
                if (sscanf(line, "step=%u", &v) == 1) step = v;
            }
            fclose(lg);
        }

        b = (unsigned char *)calloc(1, (size_t)total());
        if (!b) { fprintf(stderr, "内存不够\n"); return 1; }
        memcpy(b, &magic, 4);
        memcpy(b + 4, &step, 4);

        for (i = 0; i < NSEG; i++) {
            unsigned char *seg;
            snprintf(path, sizeof path, "%s\\m12.%s", argv[2], SEGS[i].name);
            seg = slurp(path, &sn);
            if (!seg || (uint64_t)sn != SEGS[i].bytes) {
                fprintf(stderr, "缺或多：%s（%ld / %llu）\n", path, sn,
                        (unsigned long long)SEGS[i].bytes);
                return 1;
            }
            memcpy(b + off, seg, (size_t)SEGS[i].bytes);
            off += SEGS[i].bytes;
            free(seg);
        }

        {
            FILE *o = fopen(argv[3], "wb");
            if (!o) { fprintf(stderr, "写不开 %s\n", argv[3]); return 1; }
            if (fwrite(b, 1, (size_t)total(), o) != (size_t)total()) {
                fclose(o); fprintf(stderr, "写入不完整\n"); return 1;
            }
            fclose(o);
        }
        free(b);
        printf("join ok: %llu 字节\n", (unsigned long long)total());
        return 0;
    }

    fprintf(stderr, "未知动作 %s\n", argv[1]);
    return 1;
}
