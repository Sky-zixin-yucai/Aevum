/*
 * 按权重文件族的规则，从一个父族生成一个新个体。
 *
 *   famnew <id> <src_dir> <out_dir>
 *
 * 所有名字都从 mem_family.h 派生：新个体的主件是 <id>.state，五份旁注
 * 是 <id>.state.<后缀>；源族的主件名同样是派生的，这里不写死任何一个
 * 文件名。换父代、换尺寸、换器官，都只换参数。
 *
 * 两条东西不继承：位置（.rig 属于世界，新个体从原点起）和经验条数
 * （.exps 从 0 条起）。其余旁注按宽度约定原样搬，宽度对不对由加载端判。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base_family.h"

static int copy_file(const char *from, const char *to)
{
    FILE *in = fopen(from, "rb");
    FILE *out;
    unsigned char buf[4096];
    size_t n;

    if (!in) {
        fprintf(stderr, "读不到 %s\n", from);
        return -1;
    }
    out = fopen(to, "wb");
    if (!out) {
        fclose(in);
        fprintf(stderr, "写不开 %s\n", to);
        return -1;
    }
    while ((n = fread(buf, 1, sizeof buf, in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) {
            fclose(in);
            fclose(out);
            fprintf(stderr, "写到一半失败 %s\n", to);
            return -1;
        }
    }
    fclose(in);
    fclose(out);
    return 0;
}

static int write_origin_rig(const char *to)
{
    FILE *f = fopen(to, "w");

    if (!f)
        return -1;
    /* 14 项：x z head speed steps hits outs tx tz have leg taps turns rewards */
    fprintf(f, "0.000000 0.000000 0.000000 0.000000 0 0 0 0 0 0 0 0 0 0\n");
    fclose(f);
    return 0;
}

static int write_empty_exps(const char *to)
{
    FILE *f = fopen(to, "w");

    if (!f)
        return -1;
    fprintf(f, "0\n");
    fclose(f);
    return 0;
}

int main(int argc, char **argv)
{
    static const char *sx[] = {
        MEM_SIDE_ACT, MEM_SIDE_RIG, MEM_SIDE_V, MEM_SIDE_W, MEM_SIDE_EXPS
    };
    const char *id, *src_dir, *out_dir, *src_id = "forest";
    char src_main[512], dst_main[512];
    char src_side[512], dst_side[512];
    char from[1024], to[1024];
    unsigned int i;

    if (argc < 4) {
        fprintf(stderr, "用法: famnew <id> <src_dir> <out_dir> [src_id]\n");
        fprintf(stderr, "      <id>     新个体的名字，默认 fortuna；变体写成 fortuna-<别名>\n");
        fprintf(stderr, "      [src_id] 父代的个体名，默认 forest\n");
        return 1;
    }
    id = argv[1];
    src_dir = argv[2];
    out_dir = argv[3];
    if (argc >= 5)
        src_id = argv[4];
    if (strchr(id, '.') != NULL || strchr(id, '/') != NULL ||
        strchr(id, '\\') != NULL) {
        fprintf(stderr, "个体名里不许有点或分隔符: %s\n", id);
        return 1;
    }

    if (mem_main(src_main, sizeof src_main, src_id) != 0 ||
        mem_main(dst_main, sizeof dst_main, id) != 0) {
        fprintf(stderr, "名字派生失败\n");
        return 1;
    }

    snprintf(from, sizeof from, "%s/%s", src_dir, src_main);
    snprintf(to, sizeof to, "%s/%s", out_dir, dst_main);
    if (copy_file(from, to) != 0)
        return 1;
    printf("%-20s <- %s\n", dst_main, src_main);

    for (i = 0; i < 5u; i++) {
        if (mem_side(src_side, sizeof src_side, src_main, sx[i]) != 0 ||
            mem_side(dst_side, sizeof dst_side, dst_main, sx[i]) != 0) {
            fprintf(stderr, "旁注名派生失败: %s\n", sx[i]);
            return 1;
        }
        snprintf(from, sizeof from, "%s/%s", src_dir, src_side);
        snprintf(to, sizeof to, "%s/%s", out_dir, dst_side);

        if (strcmp(sx[i], MEM_SIDE_RIG) == 0) {
            if (write_origin_rig(to) != 0)
                return 1;
            printf("%-20s <- 原点（不继承位置）\n", dst_side);
        } else if (strcmp(sx[i], MEM_SIDE_EXPS) == 0) {
            if (write_empty_exps(to) != 0)
                return 1;
            printf("%-20s <- 空表（0 条经验）\n", dst_side);
        } else {
            if (copy_file(from, to) != 0)
                return 1;
            printf("%-20s <- %s\n", dst_side, src_side);
        }
    }
    return 0;
}
