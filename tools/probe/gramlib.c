/*
 * 通用文法库的实现：Earley 分析 + 词典最长匹配。
 *
 * 不认识中文。词类名、词、文法规则全部来自文件。
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gramlib.h"

#define GL_MAXSYM 512
#define GL_MAXPROD 1024
#define GL_MAXRHS 8
#define GL_MAXLEX 20000
#define GL_MAXWORD 96

typedef struct {
    char name[64];
    int term;
} GlSym;

typedef struct {
    int lhs;
    int rhs[GL_MAXRHS];
    int n;
} GlProd;

typedef struct {
    int prod;
    int dot;
    int start;
} GlItem;

typedef struct {
    GlItem *it;
    int n;
    int cap;
} GlChart;

typedef struct {
    char word[GL_MAXWORD];
    int cls[GL_MAXCLASS];
    int ncls;
} GlLex;

static GlSym g_sym[GL_MAXSYM];
static int g_nsym;
static GlProd g_prod[GL_MAXPROD];
static int g_nprod;
static GlLex g_lex[GL_MAXLEX];
static int g_nlex;
static int g_start = -1;

static const char *g_cname[GLC_NCLASS] = {
    "", "%N", "%V", "%ADJ", "%ADV", "%PRON", "%DET", "%NUM", "%M",
    "%CONJ", "%PREP", "%PART", "%NEG", "%MOD", "%EOS", "%COMMA"
};

const char *gl_class_name(int c)
{
    return c > 0 && c < GLC_NCLASS ? g_cname[c] : "?";
}

int gl_class_of_name(const char *name)
{
    int c;

    for (c = 1; c < GLC_NCLASS; c++)
        if (!strcmp(name, g_cname[c]))
            return c;
    return GLC_NONE;
}

static int sym_id(const char *name)
{
    int i;

    for (i = 0; i < g_nsym; i++)
        if (!strcmp(g_sym[i].name, name))
            return i;
    if (g_nsym >= GL_MAXSYM)
        return -1;
    snprintf(g_sym[g_nsym].name, sizeof(g_sym[g_nsym].name), "%s", name);
    g_sym[g_nsym].term = (name[0] == '%');
    return g_nsym++;
}

static int is_term(int s)
{
    return s >= 0 && s < g_nsym && g_sym[s].term;
}

static size_t chomp(char *s)
{
    size_t n = strlen(s);

    while (n && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' ' ||
                 s[n - 1] == '\t'))
        s[--n] = 0;
    while (*s == ' ' || *s == '\t') {
        memmove(s, s + 1, n);
        n--;
    }
    return n;
}

static int load_bnf(const char *path)
{
    FILE *f = fopen(path, "rb");
    char line[1024];

    if (!f)
        return 0;
    while (fgets(line, sizeof(line), f)) {
        char *arrow;
        char *lhs;
        char *rhs;
        char *bar;
        int l;

        chomp(line);
        if (!*line || *line == '#')
            continue;
        arrow = strstr(line, "->");
        if (!arrow)
            continue;
        *arrow = 0;
        lhs = line;
        rhs = arrow + 2;
        chomp(lhs);
        chomp(rhs);
        l = sym_id(lhs);
        if (l < 0)
            continue;
        if (g_start < 0)
            g_start = l;
        for (bar = rhs; ; ) {
            char *next = strchr(bar, '|');
            char seg[256];
            char *tok;
            char *save = NULL;
            int k = 0;

            if (next)
                *next = 0;
            snprintf(seg, sizeof(seg), "%s", bar);
            chomp(seg);
            if (g_nprod < GL_MAXPROD) {
                GlProd *pr = &g_prod[g_nprod++];

                pr->lhs = l;
                for (tok = strtok_r(seg, " \t", &save); tok;
                     tok = strtok_r(NULL, " \t", &save)) {
                    int s = sym_id(tok);

                    if (s < 0 || k >= GL_MAXRHS)
                        break;
                    pr->rhs[k++] = s;
                }
                pr->n = k;
            }
            if (!next)
                break;
            bar = next + 1;
        }
    }
    fclose(f);
    return g_nprod > 0;
}

static int load_one_lex(const char *path)
{
    FILE *f = fopen(path, "rb");
    char line[256];

    if (!f)
        return 0;
    while (fgets(line, sizeof(line), f)) {
        char *tab;
        char *save = NULL;
        char *tok;

        chomp(line);
        if (!*line || *line == '#')
            continue;
        tab = strchr(line, '\t');
        if (!tab)
            continue;
        *tab = 0;
        if (!*line || g_nlex >= GL_MAXLEX)
            continue;
        {
            size_t wl = strlen(line);

            if (wl >= GL_MAXWORD)
                continue;
        }
        snprintf(g_lex[g_nlex].word, GL_MAXWORD, "%s", line);
        g_lex[g_nlex].ncls = 0;
        for (tok = strtok_r(tab + 1, ",", &save); tok;
             tok = strtok_r(NULL, ",", &save)) {
            int c;

            while (*tok == ' ' || *tok == '\t')
                tok++;
            chomp(tok);
            c = gl_class_of_name(tok);
            if (c && g_lex[g_nlex].ncls < GL_MAXCLASS)
                g_lex[g_nlex].cls[g_lex[g_nlex].ncls++] = c;
        }
        if (g_lex[g_nlex].ncls)
            g_nlex++;
    }
    fclose(f);
    return 1;
}

int gl_load(const char *bnf, const char *lexlist)
{
    char buf[1024];
    char *save = NULL;
    char *part;

    g_nsym = 0;
    g_nprod = 0;
    g_nlex = 0;
    g_start = -1;
    if (!load_bnf(bnf))
        return 0;
    snprintf(buf, sizeof(buf), "%s", lexlist);
    for (part = strtok_r(buf, ";", &save); part;
         part = strtok_r(NULL, ";", &save))
        load_one_lex(part);
    return g_nlex > 0;
}

static int utf8_step(unsigned char c)
{
    if (c < 0x80)
        return 1;
    if ((c & 0xE0) == 0xC0)
        return 2;
    if ((c & 0xF0) == 0xE0)
        return 3;
    if ((c & 0xF8) == 0xF0)
        return 4;
    return 1;
}

int gl_tokenize(const char *s, GlTok *tok, int cap)
{
    size_t bestlen;
    int off = 0;
    int n = 0;
    int i;

    while (s[off] && n < cap) {
        if (s[off] == ' ' || s[off] == '\t' || s[off] == '\n') {
            off++;
            continue;
        }
        bestlen = 0;
        for (i = 0; i < g_nlex; i++) {
            size_t wl = strlen(g_lex[i].word);

            if (wl > bestlen && !strncmp(s + off, g_lex[i].word, wl))
                bestlen = wl;
        }
        tok[n].off = off;
        if (!bestlen) {
            tok[n].len = utf8_step((unsigned char)s[off]);
            tok[n].ncls = 0;
            off += tok[n].len;
            n++;
            continue;
        }
        tok[n].len = (int)bestlen;
        tok[n].ncls = 0;
        for (i = 0; i < g_nlex; i++) {
            int c;

            if (strlen(g_lex[i].word) != bestlen ||
                strncmp(s + off, g_lex[i].word, bestlen))
                continue;
            for (c = 0; c < g_lex[i].ncls; c++) {
                int k;
                int dup = 0;

                for (k = 0; k < tok[n].ncls; k++)
                    if (tok[n].cls[k] == g_lex[i].cls[c])
                        dup = 1;
                if (!dup && tok[n].ncls < GL_MAXCLASS)
                    tok[n].cls[tok[n].ncls++] = g_lex[i].cls[c];
            }
        }
        off += tok[n].len;
        n++;
    }
    return n;
}

static void chart_add(GlChart *c, int prod, int dot, int start)
{
    int i;

    for (i = 0; i < c->n; i++)
        if (c->it[i].prod == prod && c->it[i].dot == dot &&
            c->it[i].start == start)
            return;
    if (c->n >= c->cap) {
        c->cap = c->cap ? c->cap * 2 : 32;
        c->it = (GlItem *)realloc(c->it, sizeof(GlItem) * (size_t)c->cap);
    }
    if (!c->it)
        return;
    c->it[c->n].prod = prod;
    c->it[c->n].dot = dot;
    c->it[c->n].start = start;
    c->n++;
}

int gl_parse(const GlTok *tok, int ntok, int *allow, int acap, int *completed)
{
    GlChart *ch = (GlChart *)calloc((size_t)ntok + 1, sizeof(GlChart));
    int i;
    int k;
    int nallow = 0;
    int class_sym[GLC_NCLASS];

    if (!ch)
        return 0;
    /* 词类编号和符号编号是两个空间，先对一张表。 */
    for (i = 0; i < GLC_NCLASS; i++)
        class_sym[i] = i ? sym_id(g_cname[i]) : -1;
    if (completed)
        *completed = 0;
    for (i = 0; i < g_nprod; i++)
        if (g_prod[i].lhs == g_start)
            chart_add(&ch[0], i, 0, 0);

    for (i = 0; i <= ntok; i++) {
        for (k = 0; k < ch[i].n; k++) {
            GlItem it = ch[i].it[k];
            GlProd *pr = &g_prod[it.prod];

            if (it.dot < pr->n) {
                int sym = pr->rhs[it.dot];

                if (!is_term(sym)) {
                    int p;

                    for (p = 0; p < g_nprod; p++)
                        if (g_prod[p].lhs == sym)
                            chart_add(&ch[i], p, 0, i);
                }
            } else {
                int j;

                for (j = 0; j < ch[it.start].n; j++) {
                    GlItem w = ch[it.start].it[j];
                    GlProd *wp = &g_prod[w.prod];

                    if (w.dot < wp->n && wp->rhs[w.dot] == pr->lhs)
                        chart_add(&ch[i], w.prod, w.dot + 1, w.start);
                }
            }
        }
        if (i < ntok) {
            for (k = 0; k < ch[i].n; k++) {
                GlItem it = ch[i].it[k];
                GlProd *pr = &g_prod[it.prod];
                int c;

                if (it.dot >= pr->n)
                    continue;
                for (c = 0; c < tok[i].ncls; c++)
                    if (pr->rhs[it.dot] == class_sym[tok[i].cls[c]])
                        chart_add(&ch[i + 1], it.prod, it.dot + 1, it.start);
            }
        }
    }

    /* 允许集：末表里"下一个符号是终结符"的那些类。 */
    for (i = 0; i < ch[ntok].n; i++) {
        GlProd *pr = &g_prod[ch[ntok].it[i].prod];
        int sym = ch[ntok].it[i].dot < pr->n ? pr->rhs[ch[ntok].it[i].dot] : -1;
        int c;
        int dup = 0;

        if (sym < 0 || !is_term(sym))
            continue;
        c = gl_class_of_name(g_sym[sym].name);
        if (!c)
            continue;
        for (k = 0; k < nallow; k++)
            if (allow[k] == c)
                dup = 1;
        if (!dup && nallow < acap)
            allow[nallow++] = c;
    }
    if (completed) {
        int ok = 0;

        for (i = 0; i < ch[ntok].n; i++) {
            GlProd *pr = &g_prod[ch[ntok].it[i].prod];

            if (ch[ntok].it[i].start == 0 && ch[ntok].it[i].dot >= pr->n &&
                pr->lhs == g_start)
                ok = 1;
        }
        *completed = ok;
    }

    if (getenv("GRAM_DEBUG")) {
        int p;
        int q;

        for (p = 0; p <= ntok; p++) {
            fprintf(stderr, "[%d] 共 %d 项\n", p, ch[p].n);
            for (q = 0; q < ch[p].n; q++) {
                GlProd *pr = &g_prod[ch[p].it[q].prod];

                fprintf(stderr, "    prod%d (%s) dot=%d start=%d n=%d\n",
                        ch[p].it[q].prod, g_sym[pr->lhs].name,
                        ch[p].it[q].dot, ch[p].it[q].start, pr->n);
            }
        }
    }

    for (i = 0; i <= ntok; i++)
        free(ch[i].it);
    free(ch);
    return nallow;
}
int gl_words_of_class(int cls, char *out, int outcap, int want)
{
    int i;
    int n = 0;
    size_t used = 0;

    if (!out || outcap <= 0)
        return 0;
    out[0] = 0;
    for (i = 0; i < g_nlex && n < want; i++) {
        int c;
        int hit = 0;

        for (c = 0; c < g_lex[i].ncls; c++)
            if (g_lex[i].cls[c] == cls)
                hit = 1;
        if (!hit)
            continue;
        {
            size_t wl = strlen(g_lex[i].word);

            if (used + wl + 2 >= (size_t)outcap)
                break;
            memcpy(out + used, g_lex[i].word, wl);
            used += wl;
            out[used++] = ' ';
            out[used] = 0;
            n++;
        }
    }
    return n;
}

int gl_word_count(void)
{
    return g_nlex;
}

const char *gl_word_at(int i)
{
    return i >= 0 && i < g_nlex ? g_lex[i].word : "";
}

int gl_word_class_at(int i)
{
    return i >= 0 && i < g_nlex && g_lex[i].ncls ? g_lex[i].cls[0] : GLC_NONE;
}
