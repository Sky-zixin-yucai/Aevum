/*
 * 分词器自测：读 tokenizer.json，把 <stdin> 里的每行文本编成 id 打印，
 * 再各自解回来，看能不能原样还原。
 *
 * 用法：bpe_test <tokenizer.json> [文本文件]
 * 不带文本文件时跑一组内置用例。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bpe.h"

static char *slurp(const char *p, long *pn)
{
    FILE *f = fopen(p, "rb");
    long n;
    char *b;

    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    rewind(f);
    b = (char *)malloc((size_t)n + 1);
    if (!b) { fclose(f); return 0; }
    if (fread(b, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(b); return 0; }
    fclose(f);
    b[n] = 0;
    *pn = n;
    return b;
}

static void one(const char *s)
{
    static unsigned short ids[4096];
    static char back[16384];
    int n = bpe_encode(s, (int)strlen(s), ids, 4096);
    int bn, i;

    if (n < 0) { printf("ENCFAIL\t%s\n", s); return; }
    printf("%d\t", n);
    for (i = 0; i < n && i < 40; i++) printf("%u ", ids[i]);
    if (n > 40) printf("...");
    bn = bpe_decode(ids, n, back, (int)sizeof back - 1);
    back[bn > 0 ? bn : 0] = 0;
    printf("\t%s\t%s\n", strcmp(back, s) == 0 ? "ok" : "DIFF", back);
}

int main(int argc, char **argv)
{
    int pairs_mode = argc > 2 && strcmp(argv[1], "pairs") == 0;
    const char *tok = pairs_mode ? argv[2] : (argc > 1 ? argv[1] : NULL);
    const char *txt = argc > 2 ? argv[2] : NULL;
    char *json;
    long jn = 0;
    int r;

    if (argc > 1 && strcmp(argv[1], "classmap") == 0) {
        const char *s = "abcdefghijklmnopqrstuvwxyz0123456789 .,!?-+";
        int i;
        for (i = 0; s[i]; i++) printf("%c=%c ", s[i], bpe_class_dbg((unsigned char)s[i]));
        printf("\n");

        return 0;
    }
    if (!tok) { printf("usage: bpe_test <tokenizer.json> [textfile]\n"); return 1; }
    json = slurp(tok, &jn);
    if (!json) { printf("cannot read %s\n", tok); return 1; }
    r = bpe_load(json, (unsigned long)jn);
    free(json);
    if (r != 0) { printf("bpe_load failed %d\n", r); return 1; }
    printf("vocab %d  merges %d\n", bpe_size(), bpe_merges());
    if (pairs_mode) {
        printf("pair(221,68)=%d pair(79,78)=%d pair(1431,79)=%d pair(68,79)=%d pair(221,79)=%d\n",
               bpe_pair_dbg(221, 68), bpe_pair_dbg(79, 78), bpe_pair_dbg(1431, 79),
               bpe_pair_dbg(68, 79), bpe_pair_dbg(221, 79));
        printf("pair(1431,1093)=%d  pair(68,1093)=%d  pair(221,1431)=%d\n",
               bpe_pair_dbg(1431, 1093), bpe_pair_dbg(68, 1093), bpe_pair_dbg(221, 1431));
        return 0;
    }

    if (!txt) {
        const char *cases[] = {
            "Hello, world.",
            "Hello, world. 我是一只羊，正在学说话。",
            "I don't know.",
            "123 456",
            "  leading spaces",
            "trailing spaces   ",
            "a\tb\nc",
            "",
            0
        };
        int i;

        for (i = 0; cases[i]; i++) one(cases[i]);
        return 0;
    }

    {
        FILE *f = fopen(txt, "rb");
        char line[8192];
        int ids_only = argc > 3 && strcmp(argv[3], "ids") == 0;

        if (!f) { printf("cannot read %s\n", txt); return 1; }
        while (fgets(line, (int)sizeof line, f)) {
            size_t L = strlen(line);
            static unsigned short ids[4096];
            int n, i;

            while (L && (line[L - 1] == '\n' || line[L - 1] == '\r')) line[--L] = 0;
            n = bpe_encode(line, (int)L, ids, 4096);
            if (ids_only) {
                if (n < 0) n = 0;
                for (i = 0; i < n; i++) printf("%u%s", ids[i], i + 1 < n ? " " : "");
                printf("\n");
                continue;
            }
            one(line);
        }
        fclose(f);
    }
    return 0;
}
