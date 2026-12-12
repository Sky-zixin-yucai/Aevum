/*
 * 文法合规率：把一串话按词逐个丢进 Earley 分析，看每个词是否落在
 * "这个位置允许的类"里，最后看整句能不能收尾。
 *
 * 这是给"文法当奖励源"量基线用的：先知道现在模型说的话合规率是多少，
 * 再去谈奖励该怎么给。不参与编译，不进核。
 *
 * 用法：gramrate <gram.bnf> <lex[;lex2]> <文本文件，一行一句>
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gramlib.h"

#define LN 256

int main(int argc, char **argv)
{
    const char *bnf;
    const char *lex;
    const char *path;
    FILE *f;
    char line[1024];
    long nline = 0;
    long ntok = 0;
    long nhit = 0;
    long nfin = 0;
    long nchar = 0;
    long ncharhit = 0;

    if (argc < 4) {
        fprintf(stderr, "usage: gramrate <bnf> <lex> <text>\n");
        return 1;
    }
    bnf = argv[1];
    lex = argv[2];
    path = argv[3];

    if (!gl_load(bnf, lex)) {
        fprintf(stderr, "文法或词典载入失败\n");
        return 1;
    }
    f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "读不到 %s\n", path);
        return 1;
    }

    while (fgets(line, sizeof(line), f)) {
        GlTok tok[GL_MAXTOK];
        int n;
        int k;

        while (*line && (line[strlen(line) - 1] == '\n' ||
                         line[strlen(line) - 1] == '\r'))
            line[strlen(line) - 1] = 0;
        if (!*line)
            continue;
        nline++;

        n = gl_tokenize(line, tok, GL_MAXTOK);
        if (n <= 0)
            continue;
        for (k = 0; k < n; k++) {
            int allow[GLC_NCLASS];
            int nallow;
            int done = 0;
            int hit = 0;
            int c;

            nallow = gl_parse(tok, k, allow, GLC_NCLASS, &done);
            ntok++;
            nchar += tok[k].len;
            for (c = 0; c < tok[k].ncls; c++) {
                int a;

                for (a = 0; a < nallow; a++)
                    if (allow[a] == tok[k].cls[c])
                        hit = 1;
            }
            if (hit) {
                nhit++;
                ncharhit += tok[k].len;
            }
        }
        {
            int allow[GLC_NCLASS];
            int done = 0;

            gl_parse(tok, n, allow, GLC_NCLASS, &done);
            if (done)
                nfin++;
        }
    }
    fclose(f);

    printf("行 %ld 词 %ld\n", nline, ntok);
    printf("词落在允许类 %ld（%.1f%%）\n", nhit,
           ntok ? 100.0 * (double)nhit / (double)ntok : 0.0);
    printf("字落在允许类 %ld/%ld（%.1f%%）\n", ncharhit, nchar,
           nchar ? 100.0 * (double)ncharhit / (double)nchar : 0.0);
    printf("整句能收尾 %ld 行（%.1f%%）\n", nfin,
           nline ? 100.0 * (double)nfin / (double)nline : 0.0);
    return 0;
}
