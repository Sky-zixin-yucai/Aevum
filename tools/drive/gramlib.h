#ifndef AEVUM_GRAMLIB_H
#define AEVUM_GRAMLIB_H

/*
 * 通用文法库：载入 BNF + 词典，做增量分析，回答"这句合不合文法"
 * 和"下一个位置能放哪几类词"。
 *
 * 库里一个汉字也不认识，中文全在 BNF 和词典文件里。
 * gram（命令行查看）和 gen（生成时垫分数）都从这一个库拿结果。
 */

#define GL_MAXCLASS 8
#define GL_MAXTOK 512

typedef struct {
    int off;                       /* 在原串里的字节偏移 */
    int len;                       /* 字节长度 */
    int cls[GL_MAXCLASS];          /* 这个词允许的词类 */
    int ncls;
} GlTok;

/* 词类编号与 gramlib.c 的 g_cname 一一对应。 */
enum {
    GLC_NONE = 0,
    GLC_N,      /* 名词 */
    GLC_V,      /* 动词 */
    GLC_ADJ,    /* 形容词 */
    GLC_ADV,    /* 副词 */
    GLC_PRON,   /* 代词 */
    GLC_DET,    /* 限定词 */
    GLC_NUM,    /* 数词 */
    GLC_M,      /* 量词 */
    GLC_CONJ,   /* 连词 */
    GLC_PREP,   /* 介词 */
    GLC_PART,   /* 助词 */
    GLC_NEG,    /* 否定 */
    GLC_MOD,    /* 情态 */
    GLC_EOS,    /* 句末标点 */
    GLC_COMMA,  /* 句中标点 */
    GLC_NCLASS
};

/* lexlist 用分号隔开多个文件；bnf 只有一份。 */
int gl_load(const char *bnf, const char *lexlist);

/* 把一段 UTF-8 文本切成词，返回词数。 */
int gl_tokenize(const char *s, GlTok *tok, int cap);

/*
 * 分析一串词。allow 里写回"下一个位置允许的类别"（最多 acap 条），
 * completed 写回整句是否已归约到起始符。返回允许类别数。
 */
int gl_parse(const GlTok *tok, int n, int *allow, int acap, int *completed);

/* 类别名，如 "%N"。 */
const char *gl_class_name(int c);
/* 名字 -> 编号，认不出返回 GLC_NONE。 */
int gl_class_of_name(const char *name);

/* 某一类下有哪些词（原样的字节串），返回条数。 */
int gl_words_of_class(int cls, char *out, int outcap, int want);

/* 词典里一共有多少条，按序号取一条（给"前缀续写"用）。 */
int gl_word_count(void);
const char *gl_word_at(int i);
int gl_word_class_at(int i);

#endif
