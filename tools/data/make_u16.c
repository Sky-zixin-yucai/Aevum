/*  make_u16 —— 把 jsonl 的 text 字段编成 u16 id 流，词表覆盖全部字符，零未登录。
 *
 *  make_u16 vocab  <in.jsonl> <vocab.txt>              按频次降序生成全字符词表（一行一个字）
 *  make_u16 encode <vocab.txt> <in.jsonl> <out.u16>    编码
 *  make_u16 verify <vocab.txt> <in.jsonl> <out.u16>    逐字回比，必须 0 差异
 *
 *  约定:
 *    id 0        = unk（词表未覆盖时才写，正常为 0 次）
 *    id 1..N     = 词表第 1..N 行（UTF-8 一行一个字符）
 *    文档之间不加分隔符，纯拼接，与旧 part0.u16 行为一致。
 *  只读源文件，不改写任何既有数据。                                            */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <wchar.h>

#define VCAP (1u << 18)
typedef struct { uint32_t cp; uint64_t n; } vent;
static vent *vtab;
static uint64_t vtotal = 0;
static uint32_t vused = 0;

static uint32_t hash32(uint32_t x) {
    x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16;
    return x;
}

static void v_add(uint32_t cp) {
    uint32_t i = hash32(cp) & (VCAP - 1);
    while (vtab[i].n && vtab[i].cp != cp) i = (i + 1) & (VCAP - 1);
    if (!vtab[i].n) vused++;
    vtab[i].cp = cp; vtab[i].n++;
    vtotal++;
}

static int cmp_desc(const void *a, const void *b) {
    const vent *x = a, *y = b;
    if (x->n != y->n) return (x->n < y->n) ? 1 : -1;
    return (x->cp < y->cp) ? -1 : 1;
}

static void utf8_put(FILE *f, uint32_t cp) {
    if (cp < 0x80) fputc((int)cp, f);
    else if (cp < 0x800) { fputc(0xC0 | (cp >> 6), f); fputc(0x80 | (cp & 0x3F), f); }
    else if (cp < 0x10000) { fputc(0xE0 | (cp >> 12), f); fputc(0x80 | ((cp >> 6) & 0x3F), f); fputc(0x80 | (cp & 0x3F), f); }
    else { fputc(0xF0 | (cp >> 18), f); fputc(0x80 | ((cp >> 12) & 0x3F), f); fputc(0x80 | ((cp >> 6) & 0x3F), f); fputc(0x80 | (cp & 0x3F), f); }
}

/* ---------- jsonl 逐字扫描：只走 "text": "..." 的内容 ---------- */
typedef void (*cp_cb)(uint32_t cp, void *ctx);

static long long scan_text(const unsigned char *b, long long n, cp_cb cb, void *ctx) {
    const char pat[] = "\"text\": \"";
    const long long plen = 9;
    long long p = 0, docs = 0;

    while (p + plen <= n) {
        unsigned char *q = memchr(b + p, '"', (size_t)(n - p));
        if (!q) break;
        p = q - b;
        if (p + plen <= n && memcmp(b + p, pat, (size_t)plen) == 0) {
            p += plen; docs++;
            while (p < n) {
                unsigned char c = b[p];
                if (c == '"') { p++; break; }
                if (c == '\\') {
                    p++;
                    unsigned char e = b[p];
                    if (e == 'n') { cb('\n', ctx); p++; }
                    else if (e == 't') { cb('\t', ctx); p++; }
                    else if (e == 'r') { cb('\r', ctx); p++; }
                    else if (e == '"') { cb('"', ctx); p++; }
                    else if (e == '\\') { cb('\\', ctx); p++; }
                    else if (e == '/') { cb('/', ctx); p++; }
                    else if (e == 'u') {
                        uint32_t u = 0; p++;
                        for (int k = 0; k < 4 && p < n; k++) {
                            char h = (char)b[p++]; u <<= 4;
                            u |= (h >= '0' && h <= '9') ? (uint32_t)(h - '0')
                               : ((h >= 'a' && h <= 'f') ? (uint32_t)(h - 'a' + 10)
                               : ((h >= 'A' && h <= 'F') ? (uint32_t)(h - 'A' + 10) : 0u));
                        }
                        if (u >= 0xD800 && u <= 0xDBFF && p + 6 <= n && b[p] == '\\' && b[p + 1] == 'u') {
                            p += 2; uint32_t lo = 0;
                            for (int k = 0; k < 4 && p < n; k++) {
                                char h = (char)b[p++]; lo <<= 4;
                                lo |= (h >= '0' && h <= '9') ? (uint32_t)(h - '0')
                                   : ((h >= 'a' && h <= 'f') ? (uint32_t)(h - 'a' + 10)
                                   : ((h >= 'A' && h <= 'F') ? (uint32_t)(h - 'A' + 10) : 0u));
                            }
                            u = 0x10000u + ((u - 0xD800u) << 10) + (lo - 0xDC00u);
                        }
                        cb(u, ctx);
                    } else { cb(e, ctx); p++; }
                } else if (c < 0x80) { cb(c, ctx); p++; }
                else {
                    uint32_t cp; int len;
                    if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; len = 2; }
                    else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; len = 3; }
                    else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; len = 4; }
                    else { cp = c; len = 1; }
                    p++;
                    for (int k = 1; k < len && p < n; k++) { cp = (cp << 6) | (b[p] & 0x3F); p++; }
                    cb(cp, ctx);
                }
            }
            continue;
        }
        p++;
    }
    return docs;
}

static unsigned char *slurp(wchar_t *path, long long *psz) {
    FILE *f = _wfopen(path, L"rb");
    if (!f) { fwprintf(stderr, L"打不开: %s\n", path); return NULL; }
    _fseeki64(f, 0, SEEK_END); long long sz = _ftelli64(f); _fseeki64(f, 0, SEEK_SET);
    unsigned char *b = malloc((size_t)sz);
    if (!b) { fprintf(stderr, "内存不够\n"); fclose(f); return NULL; }
    if ((long long)fread(b, 1, (size_t)sz, f) != sz) { fprintf(stderr, "读不完整\n"); free(b); fclose(f); return NULL; }
    fclose(f);
    *psz = sz;
    return b;
}

static void cb_stat(uint32_t cp, void *ctx) { (void)ctx; v_add(cp); }
/* ---------- 词表装载 ---------- */
#define MCAP (1u << 19)
typedef struct { uint32_t cp; uint32_t id1; } ment;   /* id1 = id+1，0 表示空槽 */
static ment *mtab;

static uint32_t load_vocab(wchar_t *path, uint32_t *plines) {
    FILE *vf = _wfopen(path, L"rb");
    if (!vf) { fwprintf(stderr, L"打不开词表: %s\n", path); return 1; }
    mtab = calloc(MCAP, sizeof(ment));
    if (!mtab) { fprintf(stderr, "内存不够\n"); return 1; }
    uint32_t id = 0;
    char line[64];
    while (fgets(line, sizeof line, vf)) {
        size_t L = strlen(line);
        while (L && (line[L - 1] == '\n' || line[L - 1] == '\r')) line[--L] = 0;
        if (!L) continue;
        id++;
        uint32_t cp;
        if (L == 2 && line[0] == '\\') {
            char e = line[1];
            if (e == 'n') cp = 10;
            else if (e == 'r') cp = 13;
            else if (e == '\\') cp = '\\';
            else cp = (unsigned char)e;
        } else {
            unsigned char c = (unsigned char)line[0];
            if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; for (int k = 1; k < 2 && k < (int)L; k++) cp = (cp << 6) | (line[k] & 0x3F); }
            else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; for (int k = 1; k < 3 && k < (int)L; k++) cp = (cp << 6) | (line[k] & 0x3F); }
            else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; for (int k = 1; k < 4 && k < (int)L; k++) cp = (cp << 6) | (line[k] & 0x3F); }
            else cp = c;
        }
        uint32_t i = hash32(cp) & (MCAP - 1);
        while (mtab[i].id1 && mtab[i].cp != cp) i = (i + 1) & (MCAP - 1);
        if (mtab[i].id1) { fwprintf(stderr, L"词表里有重复字符，第 %u 行\n", id); return 1; }
        mtab[i].cp = cp; mtab[i].id1 = id;
    }
    fclose(vf);
    if (id >= 65535) { fprintf(stderr, "词表超过 65534，u16 装不下\n"); return 1; }
    *plines = id;
    return 0;
}

/* 返回词表行号（1 起），0 表示未在表 */
static int map_id(uint32_t cp) {
    uint32_t i = hash32(cp) & (MCAP - 1);
    while (mtab[i].id1 && mtab[i].cp != cp) i = (i + 1) & (MCAP - 1);
    return (int)mtab[i].id1;
}

/* extend 用：只统计现词表里没有的字。 */
static void cb_new(uint32_t cp, void *ctx) { (void)ctx; if (!map_id(cp)) v_add(cp); }

/* ---------- 编码 ---------- */
static FILE *g_out;
static uint16_t g_buf[65536];
static int g_bn = 0;
static uint64_t g_out_chars = 0, g_unk = 0;

static void cb_enc(uint32_t cp, void *ctx) {
    (void)ctx;
    int id = map_id(cp);
    uint16_t v = (uint16_t)id;
    if (!id) g_unk++;
    g_buf[g_bn++] = v;
    g_out_chars++;
    if (g_bn == 65536) { fwrite(g_buf, 2, 65536, g_out); g_bn = 0; }
}

/* ---------- 校验 ---------- */
static uint16_t *g_enc;
static long long g_n16, g_pos, g_diff, g_short;
static unsigned char *g_b;
static long long g_bytepos;

static void cb_verify(uint32_t cp, void *ctx) {
    (void)ctx;
    int id = map_id(cp);
    uint16_t want = (uint16_t)id;
    if (g_pos >= g_n16) { g_short++; g_pos++; return; }
    if (g_enc[g_pos] != want) {
        if (g_diff < 12) {
            /* 只报前若干处，定位到原文字节 */
            fwprintf(stderr, L"差异 #%lld: 第 %lld 字，源码位按 utf8 解出 U+%04X，期望 id %u，实存 id %u\n",
                     g_diff + 1, g_pos, cp, (unsigned)want, (unsigned)g_enc[g_pos]);
        }
        g_diff++;
    }
    g_pos++;
}

int wmain(int argc, wchar_t **argv) {
    if (argc < 4) {
        fwprintf(stderr, L"用法:\n  make_u16 vocab  <in.jsonl> <vocab.txt>\n  make_u16 encode <vocab.txt> <in.jsonl> <out.u16>\n  make_u16 verify <vocab.txt> <in.jsonl> <out.u16>\n");
        return 1;
    }

    if (wcscmp(argv[1], L"extend") == 0) {
        /* extend <vocab.txt> <out_vocab.txt> <in.jsonl>...  —— 只读旧表，往空槽里补新字 */
        uint32_t vlines = 0;
        uint32_t cap = 16384;          /* u16 上限 */
        uint32_t room;
        uint64_t kinds = 0;
        int a;

        if (argc < 5) {
            fwprintf(stderr, L"用法: make_u16 extend <vocab.txt> <out_vocab.txt> <in.jsonl>...\n");
            return 1;
        }
        if (load_vocab(argv[2], &vlines)) return 1;
        vtab = calloc(VCAP, sizeof(vent));
        if (!vtab) { fprintf(stderr, "内存不够\n"); return 1; }
        for (a = 4; a < argc; a++) {
            long long sz = 0;
            unsigned char *b = slurp(argv[a], &sz);
            if (!b) return 1;
            scan_text(b, sz, cb_new, NULL);
            free(b);
        }

        {
            vent *arr = malloc((size_t)(vused ? vused : 1) * sizeof(vent));
            uint32_t m = 0;
            uint32_t i;
            uint32_t wrote = 0;
            uint64_t newchars = 0;
            FILE *o;
            FILE *vf;

            for (i = 0; i < VCAP; i++) if (vtab[i].n) arr[m++] = vtab[i];
            qsort(arr, m, sizeof(vent), cmp_desc);
            kinds = m;

            room = cap - 2 - vlines;   /* id 16383 留给 BP_UNK，能用到的最后一行是 16382 */
            /* 先把旧表原样抄过去，保 id 不变。 */
            o = _wfopen(argv[3], L"wb");
            vf = _wfopen(argv[2], L"rb");
            if (!o || !vf) { fprintf(stderr, "文件打不开\n"); return 1; }
            {
                char line[64];
                while (fgets(line, sizeof line, vf)) fputs(line, o);
            }
            fclose(vf);
            for (i = 0; i < m && wrote < room; i++, wrote++) {
                if (arr[i].cp == 10) fputs("\\n", o);
                else if (arr[i].cp == 13) fputs("\\r", o);
                else if (arr[i].cp == '\\') fputs("\\\\", o);
                else utf8_put(o, arr[i].cp);
                fputc('\n', o);
                newchars += arr[i].n;
            }
            fclose(o);
            printf("old=%u kinds=%llu room=%u added=%u left_out=%llu covered_chars=%llu\n",
                   vlines, (unsigned long long)kinds, room, wrote,
                   (unsigned long long)(m - wrote),
                   (unsigned long long)newchars);
            printf("新词表行数 %u，最后一行的 id 是 %u\n", vlines + wrote, vlines + wrote);
            free(arr);
        }
        return 0;
    }

    if (wcscmp(argv[1], L"vocab") == 0) {
        long long sz = 0;
        unsigned char *b = slurp(argv[2], &sz);
        if (!b) return 1;
        vtab = calloc(VCAP, sizeof(vent));
        if (!vtab) { fprintf(stderr, "内存不够\n"); return 1; }
        long long docs = scan_text(b, sz, cb_stat, NULL);
        free(b);
        vent *arr = malloc((size_t)vused * sizeof(vent));
        uint32_t m = 0;
        for (uint32_t i = 0; i < VCAP; i++) if (vtab[i].n) arr[m++] = vtab[i];
        qsort(arr, m, sizeof(vent), cmp_desc);
        FILE *o = _wfopen(argv[3], L"wb");
        if (!o) { fwprintf(stderr, L"写不了: %s\n", argv[3]); return 1; }
        for (uint32_t i = 0; i < m; i++) {
            /* 会断行的码点写成转义，保证「第 k 行 = id k」成立 */
            if (arr[i].cp == 10) fputs("\\n", o);
            else if (arr[i].cp == 13) fputs("\\r", o);
            else if (arr[i].cp == '\\') fputs("\\\\", o);
            else utf8_put(o, arr[i].cp);
            fputc('\n', o);
        }
        fclose(o);
        printf("docs=%lld chars=%llu unique=%u lowest=%llu\n", docs,
               (unsigned long long)vtotal, m, (unsigned long long)arr[m - 1].n);
        return 0;
    }

    if (wcscmp(argv[1], L"encode") == 0) {
        uint32_t vlines = 0;
        if (load_vocab(argv[2], &vlines)) return 1;
        long long sz = 0;
        unsigned char *b = slurp(argv[3], &sz);
        if (!b) return 1;
        g_out = _wfopen(argv[4], L"wb");
        if (!g_out) { fwprintf(stderr, L"写不了: %s\n", argv[4]); return 1; }
        long long docs = scan_text(b, sz, cb_enc, NULL);
        if (g_bn) fwrite(g_buf, 2, (size_t)g_bn, g_out);
        fclose(g_out);
        free(b);
        printf("vocab=%u docs=%lld chars=%llu unk=%llu bytes=%llu\n",
               vlines, docs, (unsigned long long)g_out_chars,
               (unsigned long long)g_unk, (unsigned long long)(g_out_chars * 2));
        return g_unk ? 2 : 0;
    }

    if (wcscmp(argv[1], L"verify") == 0) {
        uint32_t vlines = 0;
        if (load_vocab(argv[2], &vlines)) return 1;
        long long sz = 0;
        unsigned char *b = slurp(argv[3], &sz);
        if (!b) return 1;
        FILE *ef = _wfopen(argv[4], L"rb");
        if (!ef) { fwprintf(stderr, L"打不开编码文件: %s\n", argv[4]); return 1; }
        _fseeki64(ef, 0, SEEK_END); long long esz = _ftelli64(ef); _fseeki64(ef, 0, SEEK_SET);
        g_n16 = esz / 2;
        g_enc = malloc((size_t)esz);
        if (!g_enc) { fprintf(stderr, "内存不够\n"); return 1; }
        if ((long long)fread(g_enc, 2, (size_t)g_n16, ef) != g_n16) { fprintf(stderr, "编码文件读不完整\n"); return 1; }
        fclose(ef);

        g_pos = 0;
        long long docs = scan_text(b, sz, cb_verify, NULL);
        free(b);
        printf("vocab=%u docs=%lld src_chars=%lld enc_ids=%lld diff=%lld short=%lld head_ok=%d\n",
               vlines, docs, g_pos, g_n16, g_diff, g_short, (g_diff == 0 && g_short == 0) ? 1 : 0);
        return (g_diff || g_short) ? 3 : 0;
    }

    fwprintf(stderr, L"未知子命令: %s\n", argv[1]);
    return 1;
}
