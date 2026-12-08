/*  charstat —— 只做一件事：数一份 jsonl 语料里到底有多少种字符、各出现多少次。
 *  用法: charstat <corpus.jsonl> [chars.tsv]
 *  输出: 唯一字符数 / 总字数 / 频次表 / 若干词表大小下的未登录率。
 *  不参与内核，不进 bp.c，只用来决定词表该开多大。                                    */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <wchar.h>

#define CAP (1u << 22)
typedef struct { uint32_t cp; uint64_t n; } ent;
static ent *tab;
static uint64_t total = 0;
static uint32_t used = 0;

static uint32_t hash32(uint32_t x) {
    x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16;
    return x;
}

static void addcp(uint32_t cp) {
    uint32_t i = hash32(cp) & (CAP - 1);
    while (tab[i].n && tab[i].cp != cp) i = (i + 1) & (CAP - 1);
    if (!tab[i].n) used++;
    tab[i].cp = cp; tab[i].n++;
    total++;
}

static int cmp_desc(const void *a, const void *b) {
    const ent *x = a, *y = b;
    if (x->n != y->n) return (x->n < y->n) ? 1 : -1;
    return (x->cp < y->cp) ? -1 : 1;
}

static void utf8_put(FILE *f, uint32_t cp) {
    if (cp < 0x80) fputc((int)cp, f);
    else if (cp < 0x800) { fputc(0xC0 | (cp >> 6), f); fputc(0x80 | (cp & 0x3F), f); }
    else if (cp < 0x10000) { fputc(0xE0 | (cp >> 12), f); fputc(0x80 | ((cp >> 6) & 0x3F), f); fputc(0x80 | (cp & 0x3F), f); }
    else { fputc(0xF0 | (cp >> 18), f); fputc(0x80 | ((cp >> 12) & 0x3F), f); fputc(0x80 | ((cp >> 6) & 0x3F), f); fputc(0x80 | (cp & 0x3F), f); }
}

int wmain(int argc, wchar_t **argv) {
    if (argc < 2) { fwprintf(stderr, L"用法: charstat <corpus.jsonl> [chars.tsv]\n"); return 1; }
    FILE *f = _wfopen(argv[1], L"rb");
    if (!f) { fwprintf(stderr, L"打不开: %s\n", argv[1]); return 1; }
    _fseeki64(f, 0, SEEK_END); long long sz = _ftelli64(f); _fseeki64(f, 0, SEEK_SET);
    unsigned char *b = malloc((size_t)sz);
    if (!b) { fprintf(stderr, "内存不够\n"); return 1; }
    if ((long long)fread(b, 1, (size_t)sz, f) != sz) { fprintf(stderr, "读不完整\n"); return 1; }
    fclose(f);

    tab = calloc(CAP, sizeof(ent));
    if (!tab) { fprintf(stderr, "内存不够\n"); return 1; }

    const char pat[] = "\"text\": \"";
    const long long plen = 9;
    long long p = 0, n = sz;
    while (p + plen <= n) {
        unsigned char *q = memchr(b + p, '"', (size_t)(n - p));
        if (!q) break;
        p = q - b;
        if (p + plen <= n && memcmp(b + p, pat, (size_t)plen) == 0) {
            p += plen;
            while (p < n) {
                unsigned char c = b[p];
                if (c == '"') { p++; break; }
                if (c == '\\') {
                    p++;
                    unsigned char e = b[p];
                    if (e == 'n') { addcp('\n'); p++; }
                    else if (e == 't') { addcp('\t'); p++; }
                    else if (e == 'r') { addcp('\r'); p++; }
                    else if (e == '"') { addcp('"'); p++; }
                    else if (e == '\\') { addcp('\\'); p++; }
                    else if (e == '/') { addcp('/'); p++; }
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
                        addcp(u);
                    } else { addcp(e); p++; }
                } else if (c < 0x80) { addcp(c); p++; }
                else {
                    uint32_t cp; int len;
                    if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; len = 2; }
                    else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; len = 3; }
                    else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; len = 4; }
                    else { cp = c; len = 1; }
                    p++;
                    for (int k = 1; k < len && p < n; k++) { cp = (cp << 6) | (b[p] & 0x3F); p++; }
                    addcp(cp);
                }
            }
            continue;
        }
        p++;
    }
    free(b);

    ent *arr = malloc((size_t)used * sizeof(ent));
    uint32_t m = 0;
    for (uint32_t i = 0; i < CAP; i++) if (tab[i].n) arr[m++] = tab[i];
    free(tab);
    qsort(arr, m, sizeof(ent), cmp_desc);

    printf("== 语料字符集 ==\n");
    printf("唯一字符: %u\n", m);
    printf("总字数  : %llu\n", (unsigned long long)total);

    printf("\n== 前 30 个字符 ==\n");
    for (uint32_t i = 0; i < 30 && i < m; i++) {
        printf("%3u  U+%04X  %10llu  %6.3f%%  「", i, arr[i].cp,
               (unsigned long long)arr[i].n, 100.0 * (double)arr[i].n / (double)total);
        utf8_put(stdout, arr[i].cp);
        printf("」\n");
    }

    printf("\n== 词表开多大，未登录率是多少（含尾部 1 个 unk 槽）==\n");
    int sizes[] = { 2048, 4096, 8192, 16384, 32768, 65536, 131072 };
    for (int s = 0; s < 7; s++) {
        uint64_t keep = (uint64_t)(sizes[s] - 1), cov = 0, lost = 0;
        for (uint32_t i = 0; i < m; i++) {
            if ((uint64_t)i < keep) cov += arr[i].n; else lost += arr[i].n;
        }
        printf("V=%-7d 保留 %llu 种字  覆盖 %6.3f%%  未登录 %8llu 字 (%.4f%%)  丢了 %llu 种字\n",
               sizes[s], (unsigned long long)(keep < m ? keep : m),
               100.0 * (double)cov / (double)total, (unsigned long long)lost,
               100.0 * (double)lost / (double)total,
               (unsigned long long)(m > keep ? m - keep : 0));
    }

    if (argc >= 3) {
        FILE *o = _wfopen(argv[2], L"wb");
        if (o) {
            fprintf(o, "rank\tcodepoint\tcount\tchar\n");
            for (uint32_t i = 0; i < m; i++) {
                fprintf(o, "%u\tU+%04X\t%llu\t", i, arr[i].cp, (unsigned long long)arr[i].n);
                utf8_put(o, arr[i].cp);
                fputc('\n', o);
            }
            fclose(o);
            fwprintf(stderr, L"频次表已写: %s\n", argv[2]);
        }
    }
    return 0;
}
