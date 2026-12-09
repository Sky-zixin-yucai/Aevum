/*
 * 文法命令行：看看一句话合不合文法、下一个位置能放哪几类词。
 *
 * 引擎在 gramlib.c 里，这里只负责读写。中文全在 grammar/ 下的文件里。
 *
 * 用法：gram <gram.bnf> <dict.lex[;dict2.lex]> <句子或@文件> [--max N]
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gramlib.h"

int main(int argc, char **argv)
{
    const char *bnf;
    const char *lex;
    const char *text;
    int maxshow = 20;
    GlTok tok[GL_MAXTOK];
    int ntok;
    int allow[GLC_NCLASS];
    int nallow;
    int done = 0;
    int i;

    if (argc < 4) {
        fprintf(stderr, "usage: gram <gram.bnf> <lex[;lex2]> <句子或@文件> [--max N]\n");
        return 1;
    }
    bnf = argv[1];
    lex = argv[2];
    text = argv[3];
    for (i = 4; i < argc; i++)
        if (!strcmp(argv[i], "--max") && i + 1 < argc)
            maxshow = atoi(argv[++i]);

    /*
     * 句子写 @path 是从 UTF-8 文件读。Windows 控制台按本地代码页转
     * 命令行参数，中文到进程里已经不是 UTF-8，词典会对不上。
     */
    if (text[0] == '@') {
        static char sfile[4096];
        FILE *sf = fopen(text + 1, "rb");
        size_t got;

        if (!sf) {
            fprintf(stderr, "读不到句子文件 %s\n", text + 1);
            return 1;
        }
        got = fread(sfile, 1, sizeof(sfile) - 1, sf);
        fclose(sf);
        while (got && (sfile[got - 1] == '\n' || sfile[got - 1] == '\r' ||
                       sfile[got - 1] == ' '))
            got--;
        sfile[got] = 0;
        text = sfile;
    }

    if (!gl_load(bnf, lex)) {
        fprintf(stderr, "文法或词典载入失败\n");
        return 1;
    }

    ntok = gl_tokenize(text, tok, GL_MAXTOK);
    nallow = gl_parse(tok, ntok, allow, GLC_NCLASS, &done);

    printf("句：%s\n", text);
    printf("切出 %d 个词\n", ntok);
    for (i = 0; i < ntok; i++) {
        int c;

        printf("  [%.*s]  ", tok[i].len, text + tok[i].off);
        if (!tok[i].ncls) {
            printf("无类别");
        } else {
            for (c = 0; c < tok[i].ncls; c++)
                printf("%s ", gl_class_name(tok[i].cls[c]));
        }
        printf("\n");
    }

    printf("整句：%s\n", done ? "合文法，可以到此收尾" : "还没收尾");
    printf("下一个位置允许 %d 类：\n", nallow);
    for (i = 0; i < nallow; i++) {
        char words[2048];

        gl_words_of_class(allow[i], words, sizeof(words), maxshow);
        printf("  %-8s %s\n", gl_class_name(allow[i]), words);
    }
    return 0;
}
