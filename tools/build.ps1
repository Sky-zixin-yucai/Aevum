# 唯一编译入口：一份口径，编所有程序。
#
#   .\build.ps1 -What driver        编核（19 项清单），产出 build\driver.exe
#   .\build.ps1 -What board         编 C 版的桥，产出 build\board.exe（它 #include driver.c）
#   .\build.ps1 -What initbig       编"造新模型"的小工具，产出 build\initbig.exe
#   .\build.ps1 -What fresh        编 initbig 并跑一次，产出一份全新 .state（随机初值，不继承旧件）
#   .\build.ps1 -What train         编 GPU 训练器（train.cu），产出 build\train12m.exe
#   .\build.ps1 -What gram          生成 grammar\（手写三件 + 统计出来的 zh.auto），只出数据，不编代码
#   .\build.ps1 -What bpe           编分词器自测，产出 build\bpe_test.exe
#   .\build.ps1 -What standard      编标准层那一路（std_train / std_say / std_export / std_check / std_chat）
#   .\build.ps1 -What standard -Shape gpt2   同一路但按 768/12/12 编，能吃 gpt2 权重
#   .\build.ps1 -What grad          编小配置梯度检查，产出 build\std_grad.exe
#   .\build.ps1 -What selftest      编并跑落盘容器自检（14 项，不过就抛）
#   .\build.ps1 -What all           都来一遍
#
# 形状与词表只写在这一段：改宽度、改词表就改这里，别再靠记命令行。
param(
    [ValidateSet('driver', 'board', 'initbig', 'fresh', 'train', 'merge', 'langput', 'gram', 'bpe', 'standard', 'selftest', 'grad', 'all')][string]$What = 'driver',
    # 形状只有这几个档，名字与数值都写在 src/kernel/common/memoria/shape.h。
    # 这里不再有 -Vocab/-Hid/-Dim/-Ctx：形状靠 -D 传数值就会漂（默认值是 64 宽 /
    # 256 隐层，跟 gpt2 差着六倍），漏传一次编出来照样能跑，只是静默退回老形状。
    [ValidateSet('std', 'gpt2', 'tiny')][string]$Shape = 'std',
    [string]$State = '',      # -What fresh 时的产出路径，空则按档名自动起
    [string]$Gcc = 'C:\msys64\ucrt64\bin\gcc.exe',
    [switch]$Wide,            # 核按 tiny 档编（12M 那边），默认仍是 legacy 档
    [string]$Vcvars = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat'
)

$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
Set-Location $root

# 核的编译清单：driver 侧只有这 19 项，语言那一路不在里面（要接就得往这里加）。
$kernelSources = @(
    'tools/drive/driver.c'
    'src/kernel/common/memoria/ring.c'
    'src/kernel/common/memoria/read_body.c'
    'src/kernel/common/memoria/write_habit.c'
    'src/kernel/common/memoria/read_health.c'
    'src/kernel/common/memoria/read_lex.c'
    'src/kernel/common/memoria/project_math.c'
    'src/kernel/common/memoria/score_mood.c'
    'src/kernel/common/memoria/score_predict.c'
    'src/kernel/common/memoria/read_tick.c'
    'src/kernel/common/memoria/ring_core.c'
    'src/kernel/common/memoria/cap_ring.c'
    'src/kernel/common/memoria/diff_result.c'
    'src/kernel/common/memoria/write_hub.c'
    'src/kernel/common/memoria/apply_act.c'
    'src/kernel/common/memoria/think.c'
    'src/kernel/common/memoria/lang.c'
    'src/kernel/common/memoria/lang_att.c'
    'src/kernel/common/memoria/pick_safe.c'
    'src/kernel/common/memoria/pick_goal.c'
    'src/kernel/common/voice/voice.c'
    # 文法引擎：Earley + 词典，不认识汉字；给 --gram 当奖惩判据用。
    'tools/probe/gramlib.c'
)

# 语言那一路的源（造件与训练都要），顺序无关，gcc 一起编。
$langSources = @(
    'tools/gpu/initbig.c'
    'src/kernel/common/memoria/lang.c'
    'src/kernel/common/memoria/lang_att.c'
    'src/kernel/common/memoria/lang_bg.c'
    'src/kernel/common/memoria/lang_tg.c'
    'src/kernel/common/memoria/project_math.c'
)

# 12M 小车那套（initbig / 核的 -Wide）固定是 tiny 档。train.cu 不在这里钉：
# GPU 侧形状是运行时通用的，档名只决定缺省值，所以它跟 driver 一样听 -Shape。
$shapeDefs = @("-DAEVUM_SHAPE_TINY")

# 标准层那一路的口径，跟上面 12M 那套不是一回事。
# -Shape std  ：256 宽 / 9 层，我们自己从零训的那套
# -Shape gpt2 ：768 宽 / 12 层 / 12 头，直接吃 gpt2 的权重
# -Shape tiny ：128 宽 / 3328 隐层，12M 那份
$stdDefs = @()
if ($Shape -eq 'gpt2') { $stdDefs += "-DAEVUM_SHAPE_GPT2" }
elseif ($Shape -eq 'tiny') { $stdDefs += "-DAEVUM_SHAPE_TINY" }
else { $stdDefs += "-DAEVUM_SHAPE_STD" }
$stdSources = @(
    'src/kernel/common/memoria/lang.c'
    'src/kernel/common/memoria/lang_att.c'
    'src/kernel/common/memoria/project_math.c'
    'src/kernel/common/memoria/bpe.c'
)

function Build-Driver {
    New-Item -ItemType Directory -Force -Path build | Out-Null
    # -Wide：跟 12M 训练那套对齐，段 4 的训练成果才装得进核；默认是 legacy 档。
    $defs = @()
    if ($Shape -eq 'gpt2') { $defs += "-DAEVUM_SHAPE_GPT2"; $tag = 'gpt2' }
    elseif ($Wide) { $defs += $shapeDefs; $tag = 'wide' }
    else { $defs += "-DAEVUM_SHAPE_LEGACY"; $tag = 'default' }
    # -fopenmp：权重前向里的 bs_mm 按行并行，行为侧每拍都要过一遍这份前向。
    # 不带它，那些 #pragma omp 会被整体忽略，整份前向退化成单线程。
    # -O3：矩阵乘的内层要向量化，-O2 只做标量版，差两三倍。
    & $Gcc -O3 -std=c99 -Wall -fopenmp -Isrc/kernel/common/memoria -Isrc/kernel/common/skill `
        -Itools/probe `
        @defs @kernelSources -lm -lws2_32 -o build\driver.exe
    if ($LASTEXITCODE -ne 0) { throw "编核失败，退出码 $LASTEXITCODE" }
    $sz = (Get-Item build\driver.exe).Length
    "编好 build\driver.exe  {0} 字节  形状 {1}" -f $sz, $tag
}

# board.exe：board.c 里 #include "driver.c"，所以清单里把 driver.c 去掉、换成 board.c。
function Build-Board {
    New-Item -ItemType Directory -Force -Path build | Out-Null
    $srcs = $kernelSources | Where-Object { $_ -ne 'tools/drive/driver.c' }
    $srcs += 'tools/drive/board.c'
    & $Gcc -O2 -std=c99 -Wall -Isrc/kernel/common/memoria -Isrc/kernel/common/skill `
        -Isrc/kernel/common/control_proto -Isrc/kernel/common/geometry `
        -Itools/probe "-DAEVUM_SHAPE_LEGACY" `
        @srcs -lm -lws2_32 -o build\board.exe
    if ($LASTEXITCODE -ne 0) { throw "编 board 失败，退出码 $LASTEXITCODE" }
    "编好 build\board.exe  {0} 字节  （桥：build\board.exe COM7）" -f (Get-Item build\board.exe).Length
}

function Build-InitBig {
    New-Item -ItemType Directory -Force -Path build | Out-Null
    & $Gcc -O2 -std=c99 -Wall -Isrc/kernel/common/memoria -Isrc/kernel/common/skill `
        @shapeDefs @langSources -lm -o build\initbig.exe
    if ($LASTEXITCODE -ne 0) { throw "编 initbig 失败，退出码 $LASTEXITCODE" }
    "编好 build\initbig.exe  tiny 档（128 宽 / 3328 隐层 / 50257 词表）"
}

function Build-Fresh {
    Build-InitBig
    $out = if ($State) { $State } else { "dist\weights\fresh_$Shape.state" }
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $out) | Out-Null
    if (Test-Path -LiteralPath $out) { throw "已有 $out；造新件不覆盖旧件，换个名字再来" }
    & build\initbig.exe $out
    if ($LASTEXITCODE -ne 0) { throw "造件失败，退出码 $LASTEXITCODE" }
    "新件在 $out"
}

function Build-Train {
    New-Item -ItemType Directory -Force -Path build | Out-Null
    if (-not (Test-Path $Vcvars)) { throw "找不到 vcvars64.bat：$Vcvars" }
    $defs = $stdDefs -join ' '
    # nvcc 在 Windows 上要 MSVC 作宿主编译器，vcvars 只影响这一层 cmd，退出即散。
    # _Static_assert：base_types.h 用 C11 的写法，.cu 走 C++ 编，桥到 static_assert。
    # /utf-8：不指定的话 cl 按 936 代码页读中文注释，一片 C4819。
    # BP_TILE 与 BP_SHARE_LED 必须跟着编：不给 BP_SHARE_LED，梯度账就按块数各分
    # 一本（72 块 × 433.7 MB ≈ 31 GB），16 GB 卡上必然 out of memory；云端那份
    # mk2004.sh 一直是带着这两个宏编的，这里是补齐同一个口径。
    $cmd = "call `"$Vcvars`" >nul && nvcc -O3 -std=c++17 -arch=sm_120 " +
           "-D_Static_assert=static_assert -Xcompiler /utf-8 $defs " +
           "-DBP_TILE=1 -DBP_SHARE_LED " +
           "-Isrc/kernel/common/memoria -Isrc/kernel/common/skill/gpu " +
           "src/kernel/common/skill/gpu/train.cu -o build\train12m.exe"
    cmd /c $cmd
    if ($LASTEXITCODE -ne 0) { throw "编 train.cu 失败，退出码 $LASTEXITCODE" }
    $sz = (Get-Item build\train12m.exe).Length
    "编好 build\train12m.exe  {0} 字节" -f $sz
}

function Build-Merge {
    New-Item -ItemType Directory -Force -Path build | Out-Null
    & $Gcc -O2 -std=c99 -Wall -Isrc/kernel/common/memoria -Isrc/kernel/common/skill `
        tools\gpu\m12mk.c -o build\m12mk.exe
    if ($LASTEXITCODE -ne 0) { throw "编 m12mk 失败，退出码 $LASTEXITCODE" }
    "编好 build\m12mk.exe（把语言件装成主件的段 4：m12mk <主件> <语言件> <合并件> <steps>）"
}

# langput：把训练产物的权重段换进主件段 1（浏览器读的就是主件）。
function Build-LangPut {
    New-Item -ItemType Directory -Force -Path build | Out-Null
    & $Gcc -O2 -std=c99 -Wall tools\gpu\langput.c -o build\langput.exe
    if ($LASTEXITCODE -ne 0) { throw "编 langput 失败，退出码 $LASTEXITCODE" }
    "编好 build\langput.exe（langput <主件> <训练产物>）"
}

# 分词器自测：只吃 tokenizer.json，不需要模型。
function Build-Bpe {
    New-Item -ItemType Directory -Force -Path build | Out-Null
    & $Gcc -O2 -std=c99 -Wall -Isrc/kernel/common/memoria `
        tools\std\bpe_test.c src/kernel/common/memoria/bpe.c -o build\bpe_test.exe
    if ($LASTEXITCODE -ne 0) { throw "编 bpe_test 失败，退出码 $LASTEXITCODE" }
    "编好 build\bpe_test.exe  {0} 字节  （bpe_test <tokenizer.json>）" -f (Get-Item build\bpe_test.exe).Length
}

# 标准层那一路：五个程序共用同一份 lang.c。std_chat 是常驻对话后端，
# chat_talk.py 会按 .state 的 magic 自己挑它。
function Build-Standard {
    New-Item -ItemType Directory -Force -Path build | Out-Null
    # -DAE_BP_TLS：训练批那几个批次梯度缓存必须按线程私有，不能共享。
    $defs = @("-fopenmp", "-DAE_BP_TLS") + $stdDefs
    # 源码分两处：语言侧在 tools\std、容器侧在 tools\state；同一份 lang.c，编法一样。
    foreach ($grp in @(@('std', @('std_train', 'std_say', 'std_export', 'std_check', 'std_chat')),
                       @('state', @('state_peek')))) {
        $dir = $grp[0]
        foreach ($t in $grp[1]) {
            & $Gcc -O2 -std=c99 -Wall -Isrc/kernel/common/memoria @defs `
                "tools\$dir\$t.c" @stdSources -lm -o "build\$t.exe"
            if ($LASTEXITCODE -ne 0) { throw "编 $t 失败，退出码 $LASTEXITCODE" }
            "编好 build\{0}.exe  {1} 字节  形状 {2}" -f $t, (Get-Item "build\$t.exe").Length, $Shape
        }
    }
}

# 小配置梯度检查：全尺寸一次前向要几百毫秒，校验跑不动，只能缩小跑。
# 落盘容器的自检：写读往返、篡改必拒、老档仍认。同样是缩到 16 词表跑。
function Build-Selftest {
    New-Item -ItemType Directory -Force -Path build | Out-Null
    & $Gcc -O2 -std=c99 -Wall -Isrc/kernel/common/memoria `
        -DAEVUM_SHAPE_SELFTEST `
        tools\state\state_selftest.c src\kernel\common\memoria\lang.c `
        src\kernel\common\memoria\lang_att.c src\kernel\common\memoria\project_math.c `
        -lm -o build\state_selftest.exe
    if ($LASTEXITCODE -ne 0) { throw "编 state_selftest 失败，退出码 $LASTEXITCODE" }
    & build\state_selftest.exe
    if ($LASTEXITCODE -ne 0) { throw "容器自检不过，退出码 $LASTEXITCODE" }
}

function Build-Grad {
    New-Item -ItemType Directory -Force -Path build | Out-Null
    & $Gcc -O2 -std=c99 -Wall -Isrc/kernel/common/memoria `
        -DAEVUM_SHAPE_SELFTEST `
        tools\std\std_grad.c src\kernel\common\memoria\lang.c `
        src\kernel\common\memoria\lang_att.c src\kernel\common\memoria\project_math.c `
        -lm -o build\std_grad.exe
    if ($LASTEXITCODE -ne 0) { throw "编 std_grad 失败，退出码 $LASTEXITCODE" }
    "编好 build\std_grad.exe（小配置 8/16/2/4）"
}

# grammar\ 不进版本库，但 driver 跑 --gram 要读它。手写源在 tools\gram\src\，
# zh.auto 现场统计出来——别人克隆仓库后跑这一条就能得到自己那份。
function Build-Gram {
    New-Item -ItemType Directory -Force -Path grammar | Out-Null
    Copy-Item tools\gram\src\zh.bnf, tools\gram\src\zh.lex, tools\gram\src\zh.force grammar\ -Force
    <#
     * 解释器不按“PATH 上第一个 python”抓：换了机器、PATH 上先撞见一个没装 jieba
     * 的，gen_auto 就在 import 这一步死，报出来只是“退出码 2”，看不出是解释器
     * 选错。这里按 AEVUM_PY → 仓库旁的两处 venv → PATH 依次试，只认第一个真能
     * import jieba 的；一个都没有就把试过的路径全列出来，不猜。
     #>
    $tried = @()
    $py = $null
    foreach ($c in @($env:AEVUM_PY,
                     (Join-Path $PSScriptRoot '..\venv\Scripts\python.exe'),
                     (Join-Path $PSScriptRoot '..\..\venv\Scripts\python.exe'),
                     'python')) {
        if (-not $c) { continue }
        $exe = $null
        if (Test-Path -LiteralPath $c) { $exe = (Resolve-Path -LiteralPath $c).Path }
        else {
            $cmd = Get-Command $c -ErrorAction SilentlyContinue
            if ($cmd) { $exe = $cmd.Source }
        }
        if (-not $exe) { continue }
        & $exe -c "import jieba" 2>$null
        if ($LASTEXITCODE -eq 0) { $py = $exe; break }
        $tried += $exe
    }
    if (-not $py) {
        throw ("找不到能 import jieba 的解释器；试过：" + ($tried -join ', ') +
               "。用 `$env:AEVUM_PY 指一个装了 jieba 的，zh.auto 要由 tools\gram\gen_auto.py 统计出来")
    }
    & $py tools\gram\gen_auto.py --bnf tools\gram\src\zh.bnf `
        --lex tools\gram\src\zh.lex --force tools\gram\src\zh.force --out grammar\zh.auto
    if ($LASTEXITCODE -ne 0) { throw "生成 zh.auto 失败（解释器 $py，退出码 $LASTEXITCODE）" }
    Get-ChildItem grammar | ForEach-Object { "  grammar\{0}  {1} 字节" -f $_.Name, $_.Length }
}

switch ($What) {
    'driver'  { Build-Driver }
    'board'   { Build-Board }
    'initbig' { Build-InitBig }
    'fresh'   { Build-Fresh }
    'train'   { Build-Train }
    'merge'   { Build-Merge }
    'langput' { Build-LangPut }
    'gram'    { Build-Gram }
    'bpe'     { Build-Bpe }
    'standard' { Build-Standard }
    'selftest' { Build-Selftest }
    'grad'    { Build-Grad }
    'all'     { Build-Driver; Build-InitBig; Build-Train; Build-Merge; Build-LangPut; Build-Gram; Build-Bpe; Build-Standard; Build-Selftest; Build-Grad }
}
