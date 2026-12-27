/*
 * GPT-2 形状的 byte-level BPE 编解码。
 *
 * 只吃一段 tokenizer.json 的内存镜像，不碰文件、不用 printf，
 * 所以内核侧（拿到一份加载好的 blob）与主机侧都能用同一份实现。
 *
 * 数据侧要点：
 *   - vocab 的键是"字节经 GPT-2 bytes_to_unicode 映射后的字符串"，
 *     这里在加载时反解回原始字节，之后全程按字节办事；
 *   - merges 是 [a, b] 对，按出现顺序给 rank，rank 越小越优先；
 *     合并结果 (a+b) 必然也在 vocab 里，所以直接在 id 序列上做合并，
 *     不必在字符串上反复拼接。
 */
#include <stdlib.h>
#include <string.h>
#include "bpe.h"
#include "bpe_uni.h"

/* ---------------- 字节与 codepoint 的双向映射（GPT-2 约定） ---------------- */

static unsigned int b2cp[256];
static int cp2b[0x150];

static void build_byte_map(void)
{
    int used[256];
    int b;
    unsigned int n = 0;
    int i;

    /*
     * GPT-2 的约定：可打印字节（33..126、161..172、174..255）映射到自身，
     * 剩下 68 个（控制符、空格、127..160、173）顺次映射到 256+n。
     */
    for (b = 0; b < 256; b++) used[b] = 0;
    for (b = 33; b <= 126; b++) { b2cp[b] = (unsigned int)b; used[b] = 1; }
    for (b = 161; b <= 172; b++) { b2cp[b] = (unsigned int)b; used[b] = 1; }
    for (b = 174; b <= 255; b++) { b2cp[b] = (unsigned int)b; used[b] = 1; }
    for (b = 0; b < 256; b++) {
        if (!used[b]) { b2cp[b] = 256u + n; n++; }
    }
    for (i = 0; i < 0x150; i++) cp2b[i] = -1;
    for (b = 0; b < 256; b++)
        if (b2cp[b] < 0x150) cp2b[b2cp[b]] = b;
}

/* ---------------- 哈希与开放寻址 ---------------- */

static unsigned int fnv(const unsigned char *p, int n)
{
    unsigned int h = 2166136261u;
    int i;

    for (i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}

#define VSLOT 131071   /* 2^17-1，vocab 50257 项装载率约 0.38 */
#define MSLOT 131071   /* merges 50000 项 */

typedef struct { unsigned int hash; unsigned int off; unsigned short len; unsigned int id; } Vent;
typedef struct { unsigned int hash; unsigned short ida; unsigned short idb; unsigned short idc; unsigned short rank; } Ment;

static Vent *vtab;
static Ment *mtab;
static char *arena;
static unsigned int arena_n, arena_cap;
static unsigned int *id2off;      /* id -> arena 偏移（arena 有 400 KB，放不进 short） */
static unsigned short *id2len;    /* id -> 字节长度 */
static unsigned short single[256];/* 单字节 token 的 id */
static int vocab_n;
static int merge_n;

static int arena_put(const char *p, int len)
{
    unsigned int off = arena_n;

    if (arena_n + (unsigned int)len + 1 > arena_cap) {
        unsigned int ncap = arena_cap ? arena_cap * 2 : (1u << 20);
        char *q;

        while (ncap < arena_n + (unsigned int)len + 1) ncap *= 2;
        q = (char *)realloc(arena, ncap);
        if (!q) return -1;
        arena = q;
        arena_cap = ncap;
    }
    memcpy(arena + off, p, (size_t)len);
    arena[off + len] = 0;
    arena_n += (unsigned int)len + 1;
    return (int)off;
}

static unsigned int vhash(const char *p, int n) { return fnv((const unsigned char *)p, n); }

static void vput(const char *p, int len, unsigned int id)
{
    unsigned int h = vhash(p, len);
    unsigned int s = h & VSLOT;
    int off = arena_put(p, len);

    if (off < 0) return;
    for (;;) {
        Vent *e = &vtab[s];

        if (!e->len) {
            unsigned int i;

            e->hash = h;
            e->off = (unsigned int)off;
            e->len = (unsigned short)len;
            e->id = id;
            i = id + 1;
            if (i < 65536) { id2off[id] = (unsigned int)off; id2len[id] = (unsigned short)len; }
            return;
        }
        if (e->hash == h && e->len == (unsigned short)len &&
            memcmp(arena + e->off, p, (size_t)len) == 0)
            return;
        s = (s + 1) & VSLOT;
    }
}

static int vget(const char *p, int len)
{
    unsigned int h = vhash(p, len);
    unsigned int s = h & VSLOT;

    for (;;) {
        Vent *e = &vtab[s];

        if (!e->len) return -1;
        if (e->hash == h && e->len == (unsigned short)len &&
            memcmp(arena + e->off, p, (size_t)len) == 0)
            return (int)e->id;
        s = (s + 1) & VSLOT;
    }
}

static void mput(unsigned short a, unsigned short b, unsigned short c, unsigned short rank)
{
    unsigned int h = ((unsigned int)a * 2654435761u) ^ ((unsigned int)b + 0x9E3779B9u);
    unsigned int s = h & MSLOT;

    for (;;) {
        Ment *e = &mtab[s];

        if (!e->hash) {
            e->hash = h ? h : 1;
            e->ida = a;
            e->idb = b;
            e->idc = c;
            merge_n++;
            e->rank = rank;
            return;
        }
        if (e->hash == h && e->ida == a && e->idb == b) return;
        s = (s + 1) & MSLOT;
    }
}

static const Ment *mget(unsigned short a, unsigned short b)
{
    unsigned int h = ((unsigned int)a * 2654435761u) ^ ((unsigned int)b + 0x9E3779B9u);
    unsigned int s = h & MSLOT;

    for (;;) {
        Ment *e = &mtab[s];

        if (!e->hash) return 0;
        if (e->hash == h && e->ida == a && e->idb == b) return e;
        s = (s + 1) & MSLOT;
    }
}

/* ---------------- 读 tokenizer.json（只认这个结构，不做通用 JSON） ---------------- */

static int js_str(const char **pp, const char *end, char *out, int cap)
{
    const char *p = *pp;
    int n = 0;

    if (p >= end || *p != '"') return -1;
    p++;
    while (p < end && *p != '"') {
        unsigned char c = (unsigned char)*p++;
        int need = 1;

        if (c == '\\') {
            unsigned char e;

            if (p >= end) return -1;
            e = (unsigned char)*p++;
            switch (e) {
            case 'b': c = '\b'; break;
            case 'f': c = '\f'; break;
            case 'n': c = '\n'; break;
            case 'r': c = '\r'; break;
            case 't': c = '\t'; break;
            case '"': case '\\': case '/': c = e; break;
            case 'u': {
                unsigned int cp = 0, k;
                char enc[4];

                if (end - p < 4) return -1;
                for (k = 0; k < 4; k++) {
                    char h = *p++;
                    cp <<= 4;
                    if (h >= '0' && h <= '9') cp |= (unsigned int)(h - '0');
                    else if (h >= 'a' && h <= 'f') cp |= (unsigned int)(h - 'a' + 10);
                    else if (h >= 'A' && h <= 'F') cp |= (unsigned int)(h - 'A' + 10);
                    else return -1;
                }
                if (cp < 0x80) enc[0] = (char)cp, need = 1;
                else if (cp < 0x800) {
                    enc[0] = (char)(0xC0 | (cp >> 6));
                    enc[1] = (char)(0x80 | (cp & 0x3F));
                    need = 2;
                } else {
                    enc[0] = (char)(0xE0 | (cp >> 12));
                    enc[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
                    enc[2] = (char)(0x80 | (cp & 0x3F));
                    need = 3;
                }
                if (n + need >= cap) return -1;
                memcpy(out + n, enc, (size_t)need);
                n += need;
                continue;
            }
            default: return -1;
            }
        }
        if (n + need >= cap) return -1;
        out[n++] = (char)c;
    }
    if (p >= end) return -1;
    *pp = p + 1;
    out[n] = 0;
    return n;
}

static const char *find_key(const char *json, const char *end, const char *key)
{
    size_t kl = strlen(key);

    while (json < end) {
        const char *p = json;

        while (p + kl < end && memcmp(p, key, kl) != 0) p++;
        if (p + kl >= end) return 0;
        return p;
    }
    return 0;
}

/* 把一个 vocab 键（unicode 映射后的串）反解成原始字节 */
static int unmap(const char *s, int n, char *out, int cap)
{
    int i = 0, o = 0;

    while (i < n) {
        unsigned int cp;
        unsigned char c = (unsigned char)s[i];

        if (c < 0x80) { cp = c; i++; }
        else if ((c & 0xE0) == 0xC0 && i + 1 < n) {
            cp = ((unsigned int)(c & 0x1F) << 6) | ((unsigned char)s[i + 1] & 0x3F);
            i += 2;
        } else if ((c & 0xF0) == 0xE0 && i + 2 < n) {
            cp = ((unsigned int)(c & 0x0F) << 12) |
                 (((unsigned char)s[i + 1] & 0x3F) << 6) |
                 ((unsigned char)s[i + 2] & 0x3F);
            i += 3;
        } else if ((c & 0xF8) == 0xF0 && i + 3 < n) {
            cp = ((unsigned int)(c & 0x07) << 18) |
                 (((unsigned char)s[i + 1] & 0x3F) << 12) |
                 (((unsigned char)s[i + 2] & 0x3F) << 6) |
                 ((unsigned char)s[i + 3] & 0x3F);
            i += 4;
        } else return -1;

        if (cp < 0x150 && cp2b[cp] >= 0) {
            if (o >= cap) return -1;
            out[o++] = (char)cp2b[cp];
        } else return -1;
    }
    return o;
}

int bpe_loaded(void) { return vtab ? 1 : 0; }

int bpe_load(const char *json, unsigned long n)
{
    const char *end = json + n;
    const char *p;
    char key[512], kb[512];
    int kl, kbl;
    long nv = 0;

    if (!json || n < 1024) return -1;
    build_byte_map();

    vtab = (Vent *)calloc((size_t)VSLOT + 1, sizeof(Vent));
    mtab = (Ment *)calloc((size_t)MSLOT + 1, sizeof(Ment));
    id2off = (unsigned int *)calloc(65536, sizeof(unsigned int));
    id2len = (unsigned short *)calloc(65536, sizeof(unsigned short));
    if (!vtab || !mtab || !id2off || !id2len) return -2;
    arena = 0;
    arena_n = 0;
    arena_cap = 0;

    /* ---- vocab ---- */
    p = find_key(json, end, "\"vocab\"");
    if (!p) return -3;
    while (p < end && *p != '{') p++;
    if (p >= end) return -3;
    p++;
    for (;;) {
        while (p < end && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t' || *p == ',')) p++;
        if (p >= end || *p == '}') break;
        kl = js_str(&p, end, key, (int)sizeof key);
        if (kl < 0) return -3;
        while (p < end && *p != ':') p++;
        if (p >= end) return -3;
        p++;
        while (p < end && *p == ' ') p++;
        {
            unsigned int id = 0;

            while (p < end && *p >= '0' && *p <= '9') { id = id * 10u + (unsigned int)(*p - '0'); p++; }
            kbl = unmap(key, kl, kb, (int)sizeof kb);
            if (kbl > 0) vput(kb, kbl, id);
            nv++;
        }
    }
    vocab_n = (int)nv;

    /* ---- merges ---- */
    p = find_key(json, end, "\"merges\"");
    if (p) {
        unsigned short rank = 0;

        while (p < end && *p != '[') p++;
        if (p < end) p++;
        for (;;) {
            char a[512], b[512], ab[1024];
            int al, bl;

            while (p < end && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t' || *p == ',')) p++;
            if (p >= end || *p == ']') break;
            if (*p == '"') {
                /*
                 * 官方 tokenizer.json 的 merges 是 "左边 右边" 这种单字符串，
                 * 只有自己导出的那种才是 ["左边","右边"] 二元素数组。两种都要认。
                 */
                char s[1024];
                int sl = js_str(&p, end, s, (int)sizeof s);
                int cut = -1, t;

                for (t = 0; t < sl; t++)
                    if (s[t] == ' ') { cut = t; break; }
                if (cut <= 0 || cut >= sl - 1) { rank++; continue; }
                al = cut;
                memcpy(a, s, (size_t)cut);
                bl = sl - cut - 1;
                memcpy(b, s + cut + 1, (size_t)bl);
                a[al] = 0;
                b[bl] = 0;
                while (p < end && *p != ',' && *p != ']') p++;
            } else {
                while (p < end && *p != '[') p++;
                if (p >= end) break;
                p++;
                while (p < end && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) p++;
                al = js_str(&p, end, a, (int)sizeof a);
                while (p < end && (*p == ' ' || *p == ',' || *p == '\n' ||
                                   *p == '\r' || *p == '\t')) p++;
                bl = js_str(&p, end, b, (int)sizeof b);
                while (p < end && *p != ']') p++;
                if (p < end) p++;
            }
            if (al < 1 || bl < 1) break;
            al = unmap(a, al, ab, 256);
            bl = unmap(b, bl, ab + al, 256);
            if (al < 1 || bl < 1) break;
            {
                int ia = vget(ab, al);
                int ib = vget(ab + al, bl);
                int ic = vget(ab, al + bl);

                if (ia >= 0 && ib >= 0 && ic >= 0)
                    mput((unsigned short)ia, (unsigned short)ib, (unsigned short)ic, rank);
                rank++;
            }
            if (rank >= 65535) break;
        }
    }

    /* ---- 单字节 token ---- */
    {
        int b;

        for (b = 0; b < 256; b++) {
            char one = (char)b;
            int id = vget(&one, 1);

            single[b] = (unsigned short)(id < 0 ? 0 : id);
        }
    }
    return 0;
}

/* ---------------- 预分割：GPT-2 的 Split 正则 ---------------- */

static int in_ranges(unsigned int cp, const unsigned int tab[][2], int n)
{
    int lo = 0, hi = n - 1;

    while (lo <= hi) {
        int mid = (lo + hi) / 2;

        if (cp < tab[mid][0]) hi = mid - 1;
        else if (cp > tab[mid][1]) lo = mid + 1;
        else return 1;
    }
    return 0;
}

static int cp_alpha(unsigned int c) { return in_ranges(c, BP_UNI_L, BP_UNI_L_N); }
static int cp_num(unsigned int c)   { return in_ranges(c, BP_UNI_N, BP_UNI_N_N); }
static int cp_space(unsigned int c) { return in_ranges(c, BP_UNI_S, BP_UNI_S_N); }

/* 在 cp[] 上从 i 起按 GPT-2 alternation 顺序试分支，返回块末（不含） */
static int pre_split(const unsigned int *cp, int n, int i)
{
    int j;

    /* 1) 's 't 're 've 'm 'll 'd */
    if (cp[i] == '\'') {
        if (i + 1 < n && cp[i + 1] == 's') return i + 2;
        if (i + 1 < n && cp[i + 1] == 't') return i + 2;
        if (i + 1 < n && cp[i + 1] == 'm') return i + 2;
        if (i + 1 < n && cp[i + 1] == 'd') return i + 2;
        if (i + 2 < n && cp[i + 1] == 'r' && cp[i + 2] == 'e') return i + 3;
        if (i + 2 < n && cp[i + 1] == 'v' && cp[i + 2] == 'e') return i + 3;
        if (i + 2 < n && cp[i + 1] == 'l' && cp[i + 2] == 'l') return i + 3;
    }

    /* 2) " ?\p{L}+" */
    j = i;
    if (cp[j] == ' ' && j + 1 < n && cp_alpha(cp[j + 1])) j++;
    if (cp_alpha(cp[j])) {
        while (j < n && cp_alpha(cp[j])) j++;
        return j;
    }
    j = i;

    /* 3) " ?\p{N}+" */
    if (cp[j] == ' ' && j + 1 < n && cp_num(cp[j + 1])) j++;
    if (cp_num(cp[j])) {
        while (j < n && cp_num(cp[j])) j++;
        return j;
    }
    j = i;

    /* 4) " ?[^\s\p{L}\p{N}]+" */
    if (cp[j] == ' ' && j + 1 < n && !cp_space(cp[j + 1]) &&
        !cp_alpha(cp[j + 1]) && !cp_num(cp[j + 1])) j++;
    if (!cp_space(cp[j]) && !cp_alpha(cp[j]) && !cp_num(cp[j])) {
        while (j < n && !cp_space(cp[j]) && !cp_alpha(cp[j]) && !cp_num(cp[j])) j++;
        return j;
    }

    /* 5) \s+(?!\S)：贪婪吃空白，若后面还有非空白则吐回一个 */
    if (cp_space(cp[i])) {
        int k = i;

        while (k < n && cp_space(cp[k])) k++;
        if (k >= n) return k;          /* 吃到结尾，合法 */
        if (k - 1 > i) return k - 1;   /* 吐回最后一个，留给下一轮 */
    }

    /* 6) \s+ */
    if (cp_space(cp[i])) {
        while (i < n && cp_space(cp[i])) i++;
        return i;
    }
    return i + 1;  /* 兜底，正常走不到 */
}

/* ---------------- 编码 ---------------- */

static int encode_block(const unsigned char *s, int n, unsigned short *out, int cap)
{
    unsigned short ids[1024];
    int m = 0, i;

    if (n > (int)(sizeof ids / sizeof ids[0])) n = (int)(sizeof ids / sizeof ids[0]);
    for (i = 0; i < n; i++) ids[m++] = single[s[i]];

    for (;;) {
        int best = -1, bestr = 1 << 30, k;

        for (k = 0; k + 1 < m; k++) {
            const Ment *e = mget(ids[k], ids[k + 1]);

            if (e && (int)e->rank < bestr) { bestr = (int)e->rank; best = k; }
        }
        if (best < 0) break;
        {
            const Ment *e = mget(ids[best], ids[best + 1]);

            ids[best] = e->idc;
            memmove(&ids[best + 1], &ids[best + 2], (size_t)(m - best - 2) * sizeof(ids[0]));
            m--;
        }
    }
    if (m > cap) return -1;
    for (i = 0; i < m; i++) out[i] = ids[i];
    return m;
}

int bpe_encode(const char *utf8, int n, unsigned short *out, int cap)
{
    unsigned int *cp;
    int *boff;
    int ncp = 0, i = 0, total = 0;

    if (!vtab || n <= 0) return 0;
    cp = (unsigned int *)malloc(sizeof(unsigned int) * (size_t)(n + 4));
    boff = (int *)malloc(sizeof(int) * (size_t)(n + 4));
    if (!cp || !boff) { free(cp); free(boff); return -1; }

    while (i < n) {
        unsigned char c = (unsigned char)utf8[i];
        unsigned int v;

        if (c < 0x80) { v = c; i += 1; }
        else if ((c & 0xE0) == 0xC0 && i + 1 < n) {
            v = ((unsigned int)(c & 0x1F) << 6) | ((unsigned char)utf8[i + 1] & 0x3F);
            i += 2;
        } else if ((c & 0xF0) == 0xE0 && i + 2 < n) {
            v = ((unsigned int)(c & 0x0F) << 12) |
                (((unsigned char)utf8[i + 1] & 0x3F) << 6) |
                ((unsigned char)utf8[i + 2] & 0x3F);
            i += 3;
        } else if ((c & 0xF8) == 0xF0 && i + 3 < n) {
            v = ((unsigned int)(c & 0x07) << 18) |
                (((unsigned char)utf8[i + 1] & 0x3F) << 12) |
                (((unsigned char)utf8[i + 2] & 0x3F) << 6) |
                ((unsigned char)utf8[i + 3] & 0x3F);
            i += 4;
        } else { v = 0xFFFD; i += 1; }
        cp[ncp] = v;
        ncp++;
    }
    /* 重新算每个 codepoint 的字节起点 */
    {
        int k = 0, b = 0;

        while (b < n && k < ncp) {
            unsigned char c = (unsigned char)utf8[b];
            int w = 1;

            if ((c & 0xE0) == 0xC0) w = 2;
            else if ((c & 0xF0) == 0xE0) w = 3;
            else if ((c & 0xF8) == 0xF0) w = 4;
            boff[k] = b;
            b += w;
            k++;
        }
        boff[ncp] = n;
    }

    {
        int ci = 0;

        while (ci < ncp) {
            int cj = pre_split(cp, ncp, ci);
            int b0 = boff[ci], b1 = boff[cj];
            int got = encode_block((const unsigned char *)utf8 + b0, b1 - b0,
                                  out + total, cap - total);

            if (got < 0) { free(cp); free(boff); return -1; }
            total += got;
            ci = cj;
        }
    }
    free(cp);
    free(boff);
    return total;
}

/* ---------------- 解码 ---------------- */

int bpe_decode(const unsigned short *ids, int n, char *out, int cap)
{
    int i, o = 0;

    if (!vtab) return 0;
    for (i = 0; i < n; i++) {
        unsigned int id = ids[i];
        unsigned int off;
        int len;

        if (id >= 65536) return o;
        len = id2len[id];
        off = id2off[id];
        if (!len) continue;
        if (o + len > cap) return o;
        memcpy(out + o, arena + off, (size_t)len);
        o += len;
    }
    return o;
}

int bpe_size(void) { return vocab_n; }

/* 诊断用：返回 L/N/S/O 之一 */
int bpe_pair_dbg(unsigned short a, unsigned short b)
{ const Ment *e = mtab ? mget(a, b) : 0; return e ? (int)e->rank : -1; }

int bpe_class_dbg(unsigned int c)
{ return cp_alpha(c) ? 'L' : cp_num(c) ? 'N' : cp_space(c) ? 'S' : 'O'; }
int bpe_merges(void) { return merge_n; }

void bpe_free(void)
{
    free(vtab); vtab = 0;
    free(mtab); mtab = 0;
    free(arena); arena = 0;
    arena_n = arena_cap = 0;
    free(id2off); id2off = 0;
    free(id2len); id2len = 0;
    vocab_n = 0;
    merge_n = 0;
}
