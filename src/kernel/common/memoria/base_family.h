#ifndef AEVUM_COMMON_MEMORIA_MEM_FAMILY_H
#define AEVUM_COMMON_MEMORIA_MEM_FAMILY_H

/*
 * 权重文件族的命名单点。
 *
 * 一个个体 = 一份主件 + 若干旁注，旁注接在主件全名后面：
 *
 *   <id>.state           主件，MCPK 二进制，段 1 是权重
 *   <id>.state.act       动作头（纯文本定点，全有或全无）
 *   <id>.state.rig       位置、行程、rewards（纯文本）
 *   <id>.state.v         价值头（纯文本）
 *   <id>.state.w         心情评分（纯文本）
 *   <id>.state.exps      整张专家表（首行条数）
 *   <id>.state.vocab     词表（tokenizer.json 原文，BPE 解析器直接吃）
 *
 * 后缀分两类：act/rig/v/w/exps 是数值旁注，宽度由加载端约定；vocab 是
 * 数据器官，内容就是那份 JSON，没有定长宽度。两者都外放在主件之外，
 * 都不占权重段。
 *
 * 名字只在这里生成。不许在落盘、加载、训练、归档任何一处手写
 * "%s.rig"——那会把主件名的 .state 丢掉，生出 x.rig 这种不同族的
 * 文件，读侧认不出、写侧也接不上。
 *
 * 后缀给的是角色，不是模型：换成 12M、换成别的器官，还是这套后缀；
 * 器官多了就多一份主件，写成 <id>.<器官>.state，后缀仍是 .state。
 */

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#define MEM_MAIN_SUFFIX ".state"

#define MEM_SIDE_ACT  "act"
#define MEM_SIDE_RIG  "rig"
#define MEM_SIDE_V    "v"
#define MEM_SIDE_W    "w"
#define MEM_SIDE_EXPS "exps"
#define MEM_SIDE_VOCAB "vocab"

/* 主件名是不是合族：必须以 ".state" 结尾。 */
static inline int mem_is_main(const char *p)
{
    size_t n = p ? strlen(p) : 0u;
    size_t s = sizeof MEM_MAIN_SUFFIX - 1u;

    return n >= s && strcmp(p + n - s, MEM_MAIN_SUFFIX) == 0;
}

/* 个体名：默认 base，同族变体 base-alias（如 fortuna 与 fortuna-tiny）。
   别名里不能出现点、斜杠、空格——点留给后缀，名字里一旦有点，
   派生出来的旁注名就会被切错。alias 为空就是默认名。 */
static inline int mem_ident(char *out, size_t cap, const char *base,
                            const char *alias)
{
    int n;

    if (!out || cap == 0u || !base || !base[0])
        return -1;
    out[0] = 0;
    if (mem_is_main(base))
        return -1;
    if (!alias || !alias[0]) {
        n = snprintf(out, cap, "%s", base);
    } else {
        size_t i;

        for (i = 0; alias[i]; i++)
            if (alias[i] == '.' || alias[i] == '/' || alias[i] == '\\' ||
                alias[i] == ' ')
                return -1;
        n = snprintf(out, cap, "%s-%s", base, alias);
    }
    if (n < 0 || (size_t)n >= cap) {
        out[0] = 0;
        return -1;
    }
    return 0;
}

/* 由个体名生成主件名：<id>.state。id 是调用方给的名字，规则不认识任何
   具体名字；自带 .state 的不收，免得拼成 x.state.state。 */
static inline int mem_main(char *out, size_t cap, const char *id)
{
    int n;

    if (!out || cap == 0u || !id || !id[0])
        return -1;
    if (mem_is_main(id))
        return -1;
    n = snprintf(out, cap, "%s%s", id, MEM_MAIN_SUFFIX);
    if (n < 0 || (size_t)n >= cap) {
        out[0] = 0;
        return -1;
    }
    return 0;
}

/* 由主件名派生旁注名：<主件>.<后缀>。主件不是 .state 结尾就拒绝生成。 */
static inline int mem_side(char *out, size_t cap, const char *main,
                           const char *suffix)
{
    int n;

    if (!out || cap == 0u)
        return -1;
    out[0] = 0;
    if (!mem_is_main(main) || !suffix || !suffix[0])
        return -1;
    n = snprintf(out, cap, "%s.%s", main, suffix);
    if (n < 0 || (size_t)n >= cap) {
        out[0] = 0;
        return -1;
    }
    return 0;
}

/* 词表器官名：<主件>.vocab。词表是能力而不是权重段的一部分——换一套词表
   权重段的长度不变，但那些行学到的语义要重来，所以它必须和主件同名派生，
   不能各工具各写一处路径。 */
static inline int mem_vocab(char *out, size_t cap, const char *main)
{
    return mem_side(out, cap, main, MEM_SIDE_VOCAB);
}

#endif
