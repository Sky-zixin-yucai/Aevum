#!/usr/bin/env sh
# 编译器无关的编译入口：与 tools/build.ps1 同一份口径，供 Linux/macOS 与 CI 使用。
#
#   sh tools/build.sh standard   256/9 标准层四件（std_train / std_say / std_export / std_check）
#   sh tools/build.sh gpt2       768/12/12 那一套，多编一个 std_chat（对话器后端）
#   sh tools/build.sh bpe        分词器自测（bpe_test，只吃 tokenizer.json）
#   sh tools/build.sh grad       小配置梯度检查（std_grad）
#   sh tools/build.sh all        以上全部
#
# 环境变量：
#   CC      编译器，默认 cc（gcc / clang 都行）
#   OPENMP  OpenMP 开关，默认 -fopenmp。macOS 的 clang 没有 libomp 时传空：
#             OPENMP= sh tools/build.sh gpt2
set -eu

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/.." && pwd)
cd "$root"

CC=${CC:-cc}
OPENMP=${OPENMP--fopenmp}
MEM="src/kernel/common/memoria"
INC="-Isrc/kernel/common/memoria"
BASE="-O2 -std=c99 -Wall $INC"
COMMON="$MEM/lang.c $MEM/lang_att.c $MEM/project_math.c $MEM/bpe.c"

STD="-DATT_DIM=256 -DBP_VOCAB=50257 -DBP_LAYER=9 -DATT_CTX=64 -DBP_HID=1024"
GPT2="-DATT_DIM=768 -DBP_VOCAB=50257 -DBP_LAYER=12 -DBP_HEAD=12 -DATT_CTX=64 -DBP_HID=1024"
SMALL="-DATT_DIM=8 -DBP_VOCAB=16 -DBP_LAYER=2 -DATT_CTX=4"

mkdir -p build

# 编一个标准层工具：$1 目标名，$2 形状宏串
one() {
    name=$1
    defs=$2
    # shellcheck disable=SC2086
    $CC $BASE $OPENMP $defs "tools/$name.c" $COMMON -lm -o "build/$name"
    echo "编好 build/$name"
}

standard() { for t in std_train std_say std_export std_check; do one "$t" "$STD"; done; }
gpt2()     { for t in std_train std_say std_export std_check std_chat; do one "$t" "$GPT2"; done; }

bpe() {
    # shellcheck disable=SC2086
    $CC $BASE "tools/bpe_test.c" "$MEM/bpe.c" -lm -o build/bpe_test
    echo "编好 build/bpe_test"
}

grad() {
    # shellcheck disable=SC2086
    $CC $BASE $SMALL "tools/std_grad.c" "$MEM/lang.c" "$MEM/lang_att.c" "$MEM/project_math.c" \
        -lm -o build/std_grad
    echo "编好 build/std_grad"
}

# 落盘容器的自检：写读往返、篡改必拒、老档仍认。不过就返回非零。
selftest() {
    # shellcheck disable=SC2086
    $CC $BASE $SMALL "tools/state_selftest.c" "$MEM/lang.c" "$MEM/lang_att.c" "$MEM/project_math.c" \
        -lm -o build/state_selftest || return 1
    build/state_selftest
}

case "${1:-standard}" in
    standard) standard ;;
    gpt2)     gpt2 ;;
    bpe)      bpe ;;
    grad)     grad ;;
    selftest) selftest ;;
    all)      standard; gpt2; bpe; grad; selftest ;;
    *)
        echo "usage: $0 {standard|gpt2|bpe|grad|selftest|all}" >&2
        exit 2
        ;;
esac
