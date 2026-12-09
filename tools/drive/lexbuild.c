/*
 * 把一份现成的词性词典 + 语料，摊成字级词典：每个字它常当什么词类。
 *
 * 输入：jieba 的 dict.txt（词 词频 词性）、词表 vocab_full.txt（行号就是 id）、
 *       语料 id 流（u16）。
 * 输出：gram/zh.lex 那种格式，一行一个字，后面跟它站得住的词类。
 *
 * 这里也没有中文字面：类别是从 jieba 的词性推出来的，字是从语料里数出来的。
 * 人工特批（不/没/能/会/标点）放 gram/zh.force，本程序只负责合并，不写死。
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BP_VOCAB 16384
#define MAXCLASS 8
#define MAXWLEN 16
#define MAXWORD 400000

/* 我们这边的类别编号，和 gram/zh.bnf 的终结符一一对应。 */
enum {
    C_NONE = 0,
    C_N,
    C_V,
    C_ADJ,
    C_ADV,
    C_PRON,
    C_DET,
    C_NUM,
    C_M,
    C_CONJ,
    C_PREP,
    C_PART,
    C_NEG,
    C_MOD,
    C_EOS,
    C_COMMA,
    C_NCLASS
};

static const char *g_cname[C_NCLASS] = {
    "", "%N", "%V", "%ADJ", "%ADV", "%PRON", "%DET", "%NUM", "%M",
    "%CONJ", "%PREP", "%PART", "%NEG", "%MOD", "%EOS", "%COMMA"
};

/* 字 id -> UTF-8 字节串 */
static char g_char[BP_VOCAB][8];
/* UTF-8 字节串 -> 字 id */
static int *g_hash;
static int g_hcap;

typedef struct {
    int ids[MAXWLEN];
    int n;
    int cls;
} Word;

static Word g_word[MAXWORD];
static int g_nword;

/* 按首 id 分桶的索引 */
static int **g_bucket;
static int *g_bcount;
static int *g_bcap;

static unsigned int hash_str(const char *s)
{
    unsigned int h = 2166136261u;

    while (*s)
        h = (h ^ (unsigned char)*s++) * 16777619u;
    return h;
}

static int char_id(const char *s)
{
    unsigned int h;
    int i;

    if (!g_hcap)
        return -1;
    h = hash_str(s) & (unsigned int)(g_hcap - 1);
    for (i = 0; i < 64; i++) {
        int slot = (int)((h + (unsigned int)i) & (unsigned int)(g_hcap - 1));

        if (g_hash[slot] < 0)
            return -1;
        if (!strcmp(g_char[g_hash[slot]], s))
            return g_hash[slot];
    }
    return -1;
}

static int load_vocab(const char *path)
{
    FILE *f = fopen(path, "rb");
    char line[256];
    int n = 0;
    int i;

    if (!f) {
        fprintf(stderr, "读不到词表 %s\n", path);
        return 0;
    }
    g_hcap = 1 << 15;
    g_hash = (int *)malloc(sizeof(int) * (size_t)g_hcap);
    for (i = 0; i < g_hcap; i++)
        g_hash[i] = -1;

    while (fgets(line, sizeof(line), f) && n < BP_VOCAB) {
        size_t len = strlen(line);
        unsigned int h;
        int k;

        while (len && (line[len - 1] == '\n' || line[len - 1] == '\r'))
            line[--len] = 0;
        if (!len)
            continue;
        snprintf(g_char[n], sizeof(g_char[n]), "%s", line);
        h = hash_str(g_char[n]) & (unsigned int)(g_hcap - 1);
        for (k = 0; k < 64; k++) {
            int slot = (int)((h + (unsigned int)k) & (unsigned int)(g_hcap - 1));

            if (g_hash[slot] < 0) {
                g_hash[slot] = n;
                break;
            }
        }
        n++;
    }
    fclose(f);
    return n;
}

/* jieba 词性 -> 我们的类别。不认识的返回 C_NONE。 */
static int pos_to_class(const char *pos)
{
    if (!strcmp(pos, "n") || !strcmp(pos, "nr") || !strcmp(pos, "ns") ||
        !strcmp(pos, "nt") || !strcmp(pos, "nz") || !strcmp(pos, "ng") ||
        !strcmp(pos, "nl") || !strcmp(pos, "t") || !strcmp(pos, "tg") ||
        !strcmp(pos, "s") || !strcmp(pos, "f") || !strcmp(pos, "j") ||
        !strcmp(pos, "g"))
        return C_N;
    if (!strncmp(pos, "v", 1))
        return C_V;
    if (!strncmp(pos, "a", 1))
        return C_ADJ;
    if (!strncmp(pos, "d", 1))
        return C_ADV;
    if (!strncmp(pos, "r", 1))
        return C_PRON;
    if (!strcmp(pos, "m") || !strcmp(pos, "mq"))
        return C_NUM;
    if (!strcmp(pos, "q") || !strcmp(pos, "qv") || !strcmp(pos, "qt"))
        return C_M;
    if (!strncmp(pos, "c", 1))
        return C_CONJ;
    if (!strncmp(pos, "p", 1))
        return C_PREP;
    if (!strncmp(pos, "u", 1) || !strncmp(pos, "y", 1))
        return C_PART;
    return C_NONE;
}

static int load_dict(const char *path)
{
    FILE *f = fopen(path, "rb");
    char line[512];
    int i;

    if (!f) {
        fprintf(stderr, "读不到词性词典 %s\n", path);
        return 0;
    }
    while (fgets(line, sizeof(line), f)) {
        char *sp1;
        char *sp2;
        char *pos;
        int cls;
        int n = 0;
        size_t off = 0;

        while (*line == ' ' || *line == '\t')
            memmove(line, line + 1, strlen(line));
        sp1 = strchr(line, ' ');
        if (!sp1)
            continue;
        *sp1 = 0;
        sp2 = strchr(sp1 + 1, ' ');
        if (!sp2)
            continue;
        *sp2 = 0;
        pos = sp2 + 1;
        {
            size_t pl = strlen(pos);

            while (pl && (pos[pl - 1] == '\n' || pos[pl - 1] == '\r' ||
                          pos[pl - 1] == ' '))
                pos[--pl] = 0;
        }
        cls = pos_to_class(pos);
        if (cls == C_NONE || g_nword >= MAXWORD)
            continue;

        /* 词 -> id 序列。有一个字不在词表里，整个词丢掉。 */
        while (line[off] && n < MAXWLEN) {
            char one[8];
            size_t step = 1;
            unsigned char c = (unsigned char)line[off];
            int id;

            if (c >= 0xF0)
                step = 4;
            else if (c >= 0xE0)
                step = 3;
            else if (c >= 0xC0)
                step = 2;
            if (off + step > strlen(line))
                step = strlen(line) - off;
            if (step >= sizeof(one))
                step = sizeof(one) - 1;
            memcpy(one, line + off, step);
            one[step] = 0;
            id = char_id(one);
            if (id < 0) {
                n = -1;
                break;
            }
            g_word[g_nword].ids[n++] = id;
            off += step;
        }
        if (n <= 0)
            continue;
        g_word[g_nword].n = n;
        g_word[g_nword].cls = cls;
        g_nword++;
    }
    fclose(f);

    g_bucket = (int **)calloc(BP_VOCAB, sizeof(int *));
    g_bcount = (int *)calloc(BP_VOCAB, sizeof(int));
    g_bcap = (int *)calloc(BP_VOCAB, sizeof(int));
    if (!g_bucket || !g_bcount || !g_bcap)
        return 0;
    for (i = 0; i < g_nword; i++) {
        int h = g_word[i].ids[0];

        if (g_bcount[h] >= g_bcap[h]) {
            g_bcap[h] = g_bcap[h] ? g_bcap[h] * 2 : 4;
            g_bucket[h] = (int *)realloc(g_bucket[h],
                                         sizeof(int) * (size_t)g_bcap[h]);
        }
        if (!g_bucket[h])
            return 0;
        g_bucket[h][g_bcount[h]++] = i;
    }
    return g_nword;
}

/* 每个字在各类里出现的次数 */
static unsigned int g_cnt[BP_VOCAB][C_NCLASS];
static unsigned int g_tot[BP_VOCAB];

int main(int argc, char **argv)
{
    const char *vocab;
    const char *dict;
    const char *corpus;
    const char *force;
    const char *out;
    long limit = 0;
    FILE *f;
    unsigned short *buf;
    size_t cap = 1 << 20;
    long done = 0;
    int i;

    if (argc < 6) {
        fprintf(stderr,
                "usage: lexbuild <vocab.txt> <dict.txt> <corpus.u16> <out.lex> <force.txt> [limit_ids]\n");
        return 1;
    }
    vocab = argv[1];
    dict = argv[2];
    corpus = argv[3];
    out = argv[4];
    force = argv[5];
    if (argc > 6)
        limit = atol(argv[6]);

    if (!load_vocab(vocab)) {
        fprintf(stderr, "词表读不出来\n");
        return 1;
    }
    if (!load_dict(dict)) {
        fprintf(stderr, "词典读不出来\n");
        return 1;
    }
    fprintf(stderr, "词表与词典就绪，切词条 %d\n", g_nword);

    f = fopen(corpus, "rb");
    if (!f) {
        fprintf(stderr, "读不到语料 %s\n", corpus);
        return 1;
    }
    buf = (unsigned short *)malloc(sizeof(unsigned short) * cap);
    while (buf && !feof(f)) {
        size_t got = fread(buf, sizeof(unsigned short), cap, f);
        size_t pos = 0;

        while (pos < got) {
            int best = -1;
            int bl = 0;
            int h = buf[pos];
            int k;

            for (k = 0; k < g_bcount[h]; k++) {
                Word *w = &g_word[g_bucket[h][k]];
                int j;

                if (w->n <= bl || (size_t)pos + (size_t)w->n > got)
                    continue;
                for (j = 1; j < w->n; j++)
                    if (buf[pos + j] != (unsigned short)w->ids[j])
                        break;
                if (j == w->n) {
                    best = g_bucket[h][k];
                    bl = w->n;
                }
            }
            if (best >= 0) {
                Word *w = &g_word[best];
                int j;

                for (j = 0; j < w->n; j++) {
                    if (w->ids[j] < BP_VOCAB) {
                        g_cnt[w->ids[j]][w->cls]++;
                        g_tot[w->ids[j]]++;
                    }
                }
                pos += (size_t)w->n;
            } else {
                if (buf[pos] < BP_VOCAB) {
                    g_cnt[buf[pos]][C_N]++;
                    g_tot[buf[pos]]++;
                }
                pos++;
            }
            done++;
            if (limit && done >= limit)
                break;
        }
        if (limit && done >= limit)
            break;
    }
    fclose(f);
    free(buf);
    fprintf(stderr, "扫了 %ld 个字\n", done);

    {
        unsigned short forced[BP_VOCAB];
        FILE *ff;

        memset(forced, 0, sizeof(forced));
        ff = fopen(force, "rb");
        if (ff) {
            char line[128];

            while (fgets(line, sizeof(line), ff)) {
                char *tab;
                char *save = NULL;
                char *tok;
                size_t len;
                int id;

                while (*line == ' ' || *line == '\t')
                    memmove(line, line + 1, strlen(line));
                if (!*line || *line == '#')
                    continue;
                tab = strchr(line, '\t');
                if (!tab)
                    continue;
                *tab = 0;
                len = strlen(line);
                while (len && (line[len - 1] == '\r' || line[len - 1] == '\n'))
                    line[--len] = 0;
                id = char_id(line);
                if (id < 0)
                    continue;
                for (tok = strtok_r(tab + 1, ",", &save); tok;
                     tok = strtok_r(NULL, ",", &save)) {
                    int c;

                    while (*tok == ' ' || *tok == '\t')
                        tok++;
                    len = strlen(tok);
                    while (len && (tok[len - 1] == '\r' || tok[len - 1] == '\n' ||
                                   tok[len - 1] == ' '))
                        tok[--len] = 0;
                    for (c = 1; c < C_NCLASS; c++)
                        if (!strcmp(tok, g_cname[c]))
                            forced[id] |= (unsigned short)(1u << c);
                }
            }
            fclose(ff);
        }

        {
            FILE *fo = fopen(out, "wb");

            if (!fo) {
                fprintf(stderr, "写不出 %s\n", out);
                return 1;
            }
            fprintf(fo, "# 字级词典，由 lexbuild 从语料统计生成；一个字可归多类。\n");
            fprintf(fo, "# 格式：字<TAB>类[,类]\n");
            for (i = 0; i < BP_VOCAB; i++) {
                int top[C_NCLASS];
                unsigned int cnt[C_NCLASS];
                int ntop = 0;
                int c;
                int k;

                if (!g_char[i][0])
                    continue;
                /* 空格、制表符、换行这类字符本身不能当词典条目。 */
                if (g_char[i][0] == ' ' || g_char[i][0] == '\t' ||
                    g_char[i][0] == '\r' || g_char[i][0] == '\n')
                    continue;
                if (forced[i]) {
                    /* 人工特批优先，统计结果不参与。 */
                    for (c = 1; c < C_NCLASS; c++)
                        if (forced[i] & (1u << c))
                            top[ntop++] = c;
                    fprintf(fo, "%s\t", g_char[i]);
                    for (k = 0; k < ntop; k++)
                        fprintf(fo, "%s%s", k ? "," : "", g_cname[top[k]]);
                    fprintf(fo, "\n");
                    continue;
                }
                if (!g_tot[i])
                    continue;
                for (c = 1; c < C_NCLASS; c++)
                    cnt[c] = g_cnt[i][c];
                /* 取前几名，够一定份额才行。 */
                for (c = 1; c < C_NCLASS; c++) {
                    int ins = -1;

                    if (((double)cnt[c] / (double)g_tot[i]) < 0.10)
                        continue;
                    for (k = 0; k < ntop; k++) {
                        if (cnt[c] > cnt[top[k]]) {
                            ins = k;
                            break;
                        }
                    }
                    if (ins < 0 && ntop < 3)
                        ins = ntop;
                    if (ins < 0)
                        continue;
                    for (k = ntop; k > ins; k--)
                        top[k] = top[k - 1];
                    top[ins] = c;
                    if (ntop < 3)
                        ntop++;
                }
                if (!ntop)
                    top[ntop++] = C_N;
                fprintf(fo, "%s\t", g_char[i]);
                for (k = 0; k < ntop; k++)
                    fprintf(fo, "%s%s", k ? "," : "", g_cname[top[k]]);
                fprintf(fo, "\n");
            }
            fclose(fo);
        }
    }
    fprintf(stderr, "写出 %s\n", out);
    return 0;
}
