/*
 * 用训练好的 .act 逐字往下写，看它到底学到了什么。
 *
 * 不走 GPU，只调 bp_forward 与 bp_pick：同一套权重、同一套定点，
 * 差别只在"这个字要不要真的落到纸上"。
 *
 * 给了 --bnf 时，每一步先问文法库"这个位置能放哪几类词"，
 * 把允许的字在分数上加一份偏置，再挑。文法关掉就是纯模型。
 *
 * 用法：
 *   gen <model.act> <vocab.txt> <seed|@file> <n> [选项]
 *   --temp Q20    温度，65536 = 1.0，默认 0.8
 *   --topk K      top-k 截断，0 不截，默认 20
 *   --bnf PATH    文法文件
 *   --lex LIST    词典，分号分隔多份
 *   --alpha F     偏置强度（nats），默认 3.0
 *   --trace       每步把允许类别打到 stderr
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lang.h"
#include "gramlib.h"

#define MAXV 32768
#define Q20D 1048576.0
#define TEXTMAX 4096

static char *voc[MAXV];
static int vn;
static int *g_vhash;
static int g_vcap;

static mem_fx g_score[BP_OUT];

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

static unsigned int hash_str(const char *s)
{
    unsigned int h = 2166136261u;

    while (*s)
        h = (h ^ (unsigned char)*s++) * 16777619u;
    return h;
}

static int load_vocab(const char *path)
{
    FILE *f = fopen(path, "rb");
    char line[256];
    int n = 0;
    int i;

    if (!f)
        return 0;
    while (n < MAXV && fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);

        while (len && (line[len - 1] == '\n' || line[len - 1] == '\r'))
            line[--len] = 0;
        if (!len)
            continue;
        voc[n] = (char *)malloc(len + 1);
        if (!voc[n])
            break;
        memcpy(voc[n], line, len + 1);
        n++;
    }
    fclose(f);
    vn = n;

    g_vcap = 1 << 15;
    g_vhash = (int *)malloc(sizeof(int) * (size_t)g_vcap);
    for (i = 0; i < g_vcap; i++)
        g_vhash[i] = -1;
    for (i = 0; i < n; i++) {
        unsigned int h = hash_str(voc[i]) & (unsigned int)(g_vcap - 1);
        int k;

        for (k = 0; k < 64; k++) {
            int slot = (int)((h + (unsigned int)k) & (unsigned int)(g_vcap - 1));

            if (g_vhash[slot] < 0) {
                g_vhash[slot] = i;
                break;
            }
        }
    }
    return n > 0;
}

/* 字节串 -> 词表 id；查不到返回 -1。 */
static int id_of(const char *s)
{
    unsigned int h;
    int i;

    if (!g_vcap || !*s)
        return -1;
    h = hash_str(s) & (unsigned int)(g_vcap - 1);
    for (i = 0; i < 64; i++) {
        int slot = (int)((h + (unsigned int)i) & (unsigned int)(g_vcap - 1));

        if (g_vhash[slot] < 0)
            return -1;
        if (!strcmp(voc[g_vhash[slot]], s))
            return g_vhash[slot];
    }
    return -1;
}

/* 从 s 取第一个字符，写到 one 里，返回字节数。 */
static int first_char(const char *s, char *one, size_t cap)
{
    int step = utf8_step((unsigned char)s[0]);

    if (step >= (int)cap)
        step = (int)cap - 1;
    if (s[0] == 0)
        return 0;
    memcpy(one, s, (size_t)step);
    one[step] = 0;
    return step;
}

/* 从 s 的第 off 字节起取一个字符的字节串。 */
static int char_at(const char *s, size_t off, char *one, size_t cap)
{
    int step;

    if (!s[off])
        return 0;
    step = utf8_step((unsigned char)s[off]);
    if ((size_t)step >= cap)
        step = (int)cap - 1;
    memcpy(one, s + off, (size_t)step);
    one[step] = 0;
    return step;
}

static unsigned int g_allow[BP_OUT];
static int g_nallow;

static void add_allow(int id)
{
    int i;

    if (id < 0 || id >= BP_OUT)
        return;
    for (i = 0; i < g_nallow; i++)
        if ((int)g_allow[i] == id)
            return;
    if (g_nallow < BP_OUT)
        g_allow[g_nallow++] = (unsigned int)id;
}

/*
 * 算这一步允许哪些 id。
 *
 * 先看尾巴是不是某个词的前半截（生成到一半），是就只许补这个词的下一字；
 * 否则按文法给出的类别，把这一类下的词整词铺上去。
 */
static int allow_ids(const char *buf, size_t buflen, int use_gram)
{
    GlTok tok[GL_MAXTOK];
    int allow[GLC_NCLASS];
    int nallow;
    int done = 0;
    int i;
    size_t best = 0;
    int besti = -1;

    g_nallow = 0;
    if (!use_gram)
        return 0;
    /* 空串也要分析：那是句首，文法自己会预测出主语能放哪些类。 */

    /* 尾巴在词中间吗？找能对上的最长前缀。 */
    for (i = 0; i < gl_word_count(); i++) {
        const char *w = gl_word_at(i);
        size_t wl = strlen(w);
        size_t k;

        if (wl < 2 || wl > buflen)
            continue;
        for (k = 1; k < wl; k++) {
            if (k > buflen)
                break;
            if (memcmp(buf + buflen - k, w, k))
                continue;
            if (k > best) {
                best = k;
                besti = i;
            }
        }
    }
    if (besti >= 0) {
        const char *w = gl_word_at(besti);
        char one[8];
        int id;

        if (char_at(w, best, one, sizeof(one)) > 0) {
            id = id_of(one);
            if (id >= 0) {
                add_allow(id);
                return g_nallow;
            }
        }
    }

    {
        int ntok = gl_tokenize(buf, tok, GL_MAXTOK);

        nallow = gl_parse(tok, ntok, allow, GLC_NCLASS, &done);
    }
    for (i = 0; i < nallow; i++) {
        char words[4096];
        char *p;

        gl_words_of_class(allow[i], words, sizeof(words), 400);
        p = words;
        while (*p && *p != ' ') {
            char one[8];

            if (!first_char(p, one, sizeof(one)))
                break;
            /* 一个词只给它的首字加偏置，后面的字交给前缀续写。 */
            add_allow(id_of(one));
            while (*p && *p != ' ')
                p++;
            while (*p == ' ')
                p++;
        }
    }
    return g_nallow;
}

int main(int argc, char **argv)
{
    const char *mp;
    const char *vp;
    const char *seed;
    int want = 40;
    int temp_q = 52429;   /* 0.8 */
    unsigned int topk = 20u;
    const char *bnf = NULL;
    const char *lex = NULL;
    double alpha = 3.0;
    int trace = 0;
    FILE *f;
    long sz;
    unsigned char *buf;
    unsigned short ctx[BP_CTX];
    static char text[TEXTMAX];
    size_t tlen = 0;
    int have = 0;
    size_t i;
    int k;
    int a;

    if (argc < 5) {
        fprintf(stderr,
                "usage: gen <model.act> <vocab.txt> <seed|@file> <n> [--temp Q] [--topk K] [--bnf P] [--lex L] [--alpha F] [--trace]\n");
        return 1;
    }
    mp = argv[1];
    vp = argv[2];
    seed = argv[3];
    want = atoi(argv[4]);
    for (a = 5; a < argc; a++) {
        if (!strcmp(argv[a], "--temp") && a + 1 < argc)
            temp_q = atoi(argv[++a]);
        else if (!strcmp(argv[a], "--topk") && a + 1 < argc)
            topk = (unsigned int)atoi(argv[++a]);
        else if (!strcmp(argv[a], "--bnf") && a + 1 < argc)
            bnf = argv[++a];
        else if (!strcmp(argv[a], "--lex") && a + 1 < argc)
            lex = argv[++a];
        else if (!strcmp(argv[a], "--alpha") && a + 1 < argc)
            alpha = atof(argv[++a]);
        else if (!strcmp(argv[a], "--trace"))
            trace = 1;
    }

    /*
     * 种子写 @path 时从 UTF-8 文件读。Windows 控制台按本地代码页转
     * 命令行参数，中文到进程里已经不是 UTF-8，直接对词表认不出。
     */
    if (seed[0] == '@') {
        static char sfile[1024];
        FILE *sf = fopen(seed + 1, "rb");
        size_t got;

        if (!sf) {
            fprintf(stderr, "读不到种子文件 %s\n", seed + 1);
            return 1;
        }
        got = fread(sfile, 1, sizeof(sfile) - 1, sf);
        fclose(sf);
        while (got && (sfile[got - 1] == '\n' || sfile[got - 1] == '\r' ||
                       sfile[got - 1] == ' '))
            got--;
        sfile[got] = 0;
        seed = sfile;
    }

    if (!load_vocab(vp)) {
        fprintf(stderr, "读不到词表 %s\n", vp);
        return 1;
    }
    if (bnf && lex && !gl_load(bnf, lex)) {
        fprintf(stderr, "文法或词典载入失败\n");
        return 1;
    }
    if (bnf && !lex)
        bnf = NULL;

    f = fopen(mp, "rb");
    if (!f) {
        fprintf(stderr, "读不到模型 %s\n", mp);
        return 1;
    }
    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = (unsigned char *)malloc((size_t)sz);
    if (!buf || fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        fclose(f);
        fprintf(stderr, "模型读不完整\n");
        return 1;
    }
    fclose(f);

    bp_init();
    if (!bp_set(buf, (mem_u32)sz)) {
        fprintf(stderr, "bp_set 拒绝了这个 .act（%ld 字节，期望 %u）\n", sz,
                (unsigned)bp_size());
        return 1;
    }
    fprintf(stderr, "模型 %s，%ld 字节，步 %u，词表 %d，文法 %s\n", mp, sz,
            (unsigned)bp_steps(), vn, bnf ? "开" : "关");

    /* 种子先喂进上下文，超出窗口的只留最近 BP_CTX 个。 */
    for (i = 0; seed[i]; ) {
        char one[8];
        int step = first_char(seed + i, one, sizeof(one));
        int id = id_of(one);

        if (id < 0)
            id = BP_UNK;
        if (have < BP_CTX) {
            ctx[have++] = (unsigned short)id;
        } else {
            for (k = 1; k < BP_CTX; k++)
                ctx[k - 1] = ctx[k];
            ctx[BP_CTX - 1] = (unsigned short)id;
        }
        i += (size_t)step;
    }
    while (have < BP_CTX) {
        for (k = have; k > 0; k--)
            ctx[k] = ctx[k - 1];
        ctx[0] = 0;
        have++;
    }

    /*
     * 生成用的文本缓冲，只装模型自己写出来的字。
     * 种子是提示，可能是任意一句话，不参与文法分析——
     * 否则一个不在词典里的提示词会把文法状态一开始就卡死。
     */
    text[0] = 0;
    tlen = 0;

    fputs(seed, stdout);
    for (k = 0; k < want; k++) {
        const mem_fx *sc = bp_forward(ctx);
        unsigned int id;
        mem_fx bump;
        int nid;

        memcpy(g_score, sc, sizeof(mem_fx) * (size_t)BP_OUT);
        nid = allow_ids(text, tlen, bnf != NULL);
        if (trace)
            fprintf(stderr, "步 %d 允许 %d 字\n", k, nid);
        if (nid > 0) {
            bump = (mem_fx)(alpha * Q20D);
            for (i = 0; i < (unsigned int)nid; i++)
                g_score[g_allow[i]] += bump;
        }
        id = bp_pick(g_score, temp_q, topk);
        if (id >= (unsigned int)vn)
            id = (unsigned int)BP_UNK;
        if (id < (unsigned int)vn) {
            const char *ch = voc[id];
            size_t cl = strlen(ch);

            if (tlen + cl < TEXTMAX) {
                memcpy(text + tlen, ch, cl);
                tlen += cl;
                text[tlen] = 0;
            }
            fputs(ch, stdout);
        }
        for (i = 1; i < (unsigned int)BP_CTX; i++)
            ctx[i - 1] = ctx[i];
        ctx[BP_CTX - 1] = (unsigned short)id;
    }
    fputc('\n', stdout);
    return 0;
}
