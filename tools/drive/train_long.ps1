# 长时间训练驱动：按固定样本数分段调用训练程序，天然续训。
#
# 训的是完整的一个 .state（段 1 是权重）：读它、改它、写回它，其余段原样带着。
# 每段落一份段检查点，把 SEG / EVAL 行追加进日志；
# 段与段之间不重置学习率（baseStep 用 .state 头里的累计步数续上）。
# 中断后原样重跑本脚本即从 state.json 的检查点继续。
#
# 常用：
#   pwsh tools\drive\train_long.ps1                        # 默认 240 分钟，从所选模型并入
#   pwsh tools\drive\train_long.ps1 -Minutes 480
#   pwsh tools\drive\train_long.ps1 -Fresh                 # 忽略旧 state，重新开跑
#
# 看效果：另开一个窗口 Get-Content build\run_long\train.log -Wait
param(
    [string]$Model = '',       # 必填：被训的权重档（裸 .act），不写死具体文件
    [string[]]$Corpus = @(),   # 必填：语料片，可写一个、一串或通配
    [string]$Exclude = '',     # 按文件名排除，逗号或分号分隔（配合 -Corpus 的通配用）
    [string]$Holdout = '',
    [string]$OutDir = 'build\run',
    [string]$Exe = '',         # 必填：训练可执行文件，由调用方指
    [int]$SegSamples = 0,      # 0 = 一段正好走一遍语料（推荐，段长恒定、无碎片）
    [double]$WarmCe = 0,       # 预热终点（可选，按损失）：首个 ce ≤ 这个值的那一步起算"正式"（0 = 不用这个判据）
    [double]$WarmMin = 3,      # 预热终点（按时间，分钟）：开跑满这么多分钟后的第一条 PROG 起算"正式"
    [long]$PreheatWin = 20000, # 正式期每段开头的预热窗口（样本）：这一小段仍出 PROG，之后不再出
    [int]$Segments = 200,
    [long]$StartSample = 0,
    [long]$BaseStep = -1,      # >=0 时用它当累计步数，等于重置学习率（换数据重训时用）
    [long]$EvalSample = 5500000,
    [int]$EvalN = 4096,
    [int]$Batch = 4096,
    [int]$Nblk = 64,
    # 许诺层（分片机 + 虚拟内存）：额度块数按 GPU 实际驻留块 × 波数给，不吃 -Nblk。
    # 缺省开；做对照用 -NoAutoGrid / -NoVmSlot / -Shard 0 逐格关。
    [int]$Waves = 30,        # 波数：额度块 = 驻留块 × 波（144 × 30 = 4,320 块，每块 BP_TILE 窗）
    [switch]$NoAutoGrid,     # 关额度层：块数退回 -Nblk 那一格
    [switch]$NoVmSlot,       # 关虚拟槽：状态表按块数全给，不按驻留数取模
    [int]$Shard = 0,         # 分片机绑片：0 = 不绑（片数在程序里按语料片核）
    [int]$Nsh = 8,
    [int]$Block = 256,
    [int]$KeepCkpt = 3,
    [double]$RollbackMargin = 0.1, # 留出比最好差超过这么多才回退：小于它只当读数噪声
    [double]$Minutes = 240,
    [string]$State = '',       # 通用主件（必给）：学习率只从它的段 5 取，不接受命令行
    [int]$Lst = 1,
    [int]$Stride = 64,          # 取样步进（词元）：64 = 每窗都不重叠，每次都是新位置
    [switch]$FullPass,          # 按片顺序读尽整个训练集：读完就停，不回绕、不重复采样
    [string]$LearnFile = '',    # 学习参数从哪份件的段 5 取：默认就是被训的模型自己
    # 第 14 位（train12m 的 argv[14]）就是这一格：激活稀疏，每行只走 |h| 最大的
    # Spk 个通道。默认开 14，训练改用稀疏前向的行，不再全通道稠密。0 才是关。
    [int]$Spk = 14,
    [double]$Eta = 0,           # 定值步长（实验用）：0 表示照旧由段 5 里那份记录自己调
    # 段长自适应：上一段训练损失降幅小于 SlowDrop，就把下一段切成 FastSegSamples 的
    # 快步（段短、反馈快）；降幅够大则回长段。WarmCe=0 时不走预热，一直是正式。
    [int]$FastSegSamples = 25000,
    [double]$SlowDrop = 0.03,
    # B 方案（探针定步长）：段内步长定值，段与段之间不自己调；每 ProbeEvery 段用三条
    # 探针（步长 ×2^{-1/2}、×1、×2^{+1/2}，同一份权重、同一个 offset、各 ProbeSamples 样本）
    # 拟一条抛物线，顶点就是这一步的谷底步长。判据同数据同起点，不受语料难度差污染。
    [switch]$ProbeEta,
    [int]$ProbeSamples = 25000,
    [int]$ProbeEvery = 20,
    [double]$EtaLo = 0.00029735,  # 步长下沿 = lock 90（规矩：自适应只在 lock 90~900 之间走）
    [double]$EtaHi = 0.00297352,  # 步长上沿 = lock 900
    [switch]$WriteBack,          # 每段把语言块换回 -State（浏览器读的那一份），否则只留 ckpt
    [switch]$KeepGoing,          # 连续训练：一个进程吃完整条语料，循环里不切段
    [int]$CkptEvery = 1000000,   # 连续训练的中途检查点间隔（样本），进程不退出
    [switch]$Fresh,
    [switch]$Replay,
    [switch]$NoReplay          # 回放默认开；要关就显式 -NoReplay
)

$ErrorActionPreference = 'Stop'
# 日志一律按 UTF-8 落盘：输出被重定向到文件时，不随系统代码页变成乱码。

[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$OutputEncoding = [System.Text.Encoding]::UTF8
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)

function Res([string]$p) {
    if ([System.IO.Path]::IsPathRooted($p)) { return $p }
    return (Join-Path $repo $p)
}

function Get-ActStep([string]$p) {
    $fs = [System.IO.File]::OpenRead($p)
    try {
        $b = New-Object byte[] 32
        [void]$fs.Read($b, 0, 32)
    } finally { $fs.Close() }
    # 完整的一个 .state（MCPK）：累计步数在头的第 16 字节；
    # 裸档：在第 4 字节。
    if ([BitConverter]::ToUInt32($b, 0) -eq 0x4B50434D) {
        return [long][BitConverter]::ToUInt32($b, 16)
    }
    return [long][BitConverter]::ToUInt32($b, 4)
}

if (-not $Model) { throw "缺 -Model：传入被训的权重档" }
if (-not $Exe) { throw "缺 -Exe：传入训练可执行文件" }

$ModelPath = Res $Model
$ExePath = Res $Exe
$OutDirPath = Res $OutDir

foreach ($p in @($ModelPath, $ExePath)) {
    if (-not (Test-Path -LiteralPath $p)) { throw "缺文件 $p" }
}
# 通用主件是可选的；给了就必须在，不然学习参数取不到还以为取到了。
if ($State) {
    $StatePath = Res $State
    if (-not (Test-Path -LiteralPath $StatePath)) { throw "缺通用主件 $StatePath" }
    $State = $StatePath
}

# 语料可以写一个、写一串，也可以写通配（如 <语料目录>\part*.u16）。
$CorpusList = @()
foreach ($c in $Corpus) {
    $cp = Res $c
    if ($cp -match '[*?]') {
        $hit = @(Get-ChildItem -Path $cp -File | Sort-Object Name | ForEach-Object { $_.FullName })
        if ($hit.Count -eq 0) { throw "通配没匹配到文件 $cp" }
        $CorpusList += $hit
    } else {
        $CorpusList += $cp
    }
}
foreach ($p in $CorpusList) {
    if (-not (Test-Path -LiteralPath $p)) { throw "缺语料 $p" }
}
if ($CorpusList.Count -eq 0) { throw "没有语料" }

# -Exclude 按文件名剔除，用来避开小片或已经训过的片。写成一个字符串，逗号或分号分隔，
# 这样从 -File 命令行传进来不会被拆成多个位置参数。
if ($Exclude) {
    $excl = @($Exclude -split '[,;]' | ForEach-Object { $_.Trim() } | Where-Object { $_ })
    $keepList = @()
    foreach ($p in $CorpusList) {
        $n = [System.IO.Path]::GetFileName($p)
        $hit = $false
        foreach ($x in $excl) { if ($n -eq $x) { $hit = $true; break } }
        if (-not $hit) { $keepList += $p }
    }
    $CorpusList = @($keepList)
    if ($CorpusList.Count -eq 0) { throw "排除后没有语料" }
}

# 留出片单独给一分片，且这一片不参与训练——否则量到的是记忆，不是泛化。
$EvalCorpusPath = ''
$HoldoutSelf = $false
if ($Holdout) {
    $EvalCorpusPath = Res $Holdout
    if (-not (Test-Path -LiteralPath $EvalCorpusPath)) { throw "缺留出语料 $EvalCorpusPath" }
    $CorpusList = @($CorpusList | Where-Object { $_ -ne $EvalCorpusPath })
    if ($CorpusList.Count -eq 0) { throw "训练集被留出片剔空了" }
} else {
    $EvalCorpusPath = $CorpusList[0]
    $HoldoutSelf = $true
    Write-Host "注意：未指定 -Holdout，留出片就是训练片 $([System.IO.Path]::GetFileName($EvalCorpusPath))，读数会偏乐观" -ForegroundColor Yellow
}
if (-not (Test-Path -LiteralPath $OutDirPath)) {
    [void](New-Item -ItemType Directory -Path $OutDirPath)
}

$stateFile = Join-Path $OutDirPath 'state.json'
$logPath = Join-Path $OutDirPath 'train.log'
$csvPath = Join-Path $OutDirPath 'train.csv'
# 旁支噪声单独一份：续训提示、段末复查、CONN、fp 这些不属于"看曲线"，
# 混在 train.log 里只会把预热和正式两条主线搅乱。
$detailPath = Join-Path $OutDirPath 'detail.log'
$formal = $false              # $false = 这一段是预热段（只出 PROG）；$true = 正式段（出块）
$WarmDone = $false            # 预热段里 ce 曾进到门槛以下 = 预热达标，此后一律正式、不再回预热
$warmN = 194400               # 预热段长先用 3 分钟 × 1080 样本/秒的估值，跑起来按实测速度重算
$lastPerSec = 1080.0

# 光标按「每次前进 Stride 个词元」计数，和传给训练程序的偏移 $cursor * $Stride 同一口径。
# 以前这里按 64 算、偏移却按 8 走，上限只有片长的 1/8，于是每片永远只在开头循环。
$maxPer = @()
foreach ($p in $CorpusList) {
    $words = (Get-Item -LiteralPath $p).Length / 2
    $maxPer += [long][Math]::Floor(($words - 65) / $Stride)
}
$segCap = ($maxPer | Measure-Object -Maximum).Maximum
if ($segCap -le 0) { throw "语料太短" }
# 段长上沿只跟"最大一片能跑多少"比。跟最小一片比的话，语料里那几片碎片
# （bpe_0018 10MB、bpe_0043/0044 18MB）会把段长一路夹到 83,877，整轮训练全成短段。
# 碎片片自己跑的时候按片内余量裁短，不影响别的片。
if ($SegSamples -le 0 -or $SegSamples -gt $segCap) { $SegSamples = [int]$segCap }

# 全遍模式：段数不再手给，按训练集总词元算。一段吃 SegSamples × Stride 个词元，
# 片内游标一直往前、片间顺序换，读完整个训练集正好一段不差，也不回绕。
if ($FullPass) {
    $totalWords = [long]0
    foreach ($p in $CorpusList) { $totalWords += [long]([long](Get-Item -LiteralPath $p).Length / 2) }
    $perSeg = [long]$SegSamples * [long]$Stride
    if ($perSeg -le 0) { throw "段长算成 0" }
    $Segments = [int][Math]::Ceiling([double]$totalWords / [double]$perSeg)
    # 预热段比正式段短（按 3 分钟折），段数上限要放宽，否则还没读完一遍就被段数截断。
    if ($WarmCe -gt 0) { $Segments = [int]($Segments * 3) }
    Write-Host ("全遍：训练集 {0:N0} 词元，一段 {1:N0} 词元，共 {2:N0} 段" -f $totalWords, $perSeg, $Segments)
}

# 每片各自一个光标：一段读一片，轮完一圈回片 0，此时每片都已经往前挪了 10,000。
# off 列另外报一个累计数，它不受换片影响，每段稳稳加 10,000。
$cursors = @()
for ($i = 0; $i -lt $CorpusList.Count; $i++) { $cursors += [long]$StartSample }
$offTotal = [long]$StartSample
$curPi = 0
$curOff = [long]$StartSample

$cursor = $StartSample
$stepBase = 0
$seg = 0
$bestNats = [double]::PositiveInfinity
$bestStep = $null
$bestFile = ''
$etaCur = 0.0   # 探针定下来的当前步长（eta，不是 lock）；0 = 还没定过
$probeNow = $true  # 事件触发：刷新最好留出、或留出明显变差，下一段开跑前立刻重探谷底
$t0 = Get-Date
$deadline = $t0.AddMinutes($Minutes)

if ((-not $Fresh) -and (Test-Path -LiteralPath $stateFile)) {
    $st = Get-Content -LiteralPath $stateFile -Raw | ConvertFrom-Json
    $stepBase = [long]$st.baseStep
    if ($BaseStep -ge 0) { $stepBase = $BaseStep }
    $seg = [int]$st.seg
    $bestNats = [double]$st.bestNats
    $bestFile = [string]$st.bestFile
    if ($st.etaCur) { $etaCur = [double]$st.etaCur }
    if ($st.cursors) {
        for ($i = 0; $i -lt $CorpusList.Count -and $i -lt $st.cursors.Count; $i++) {
            $cursors[$i] = [long]$st.cursors[$i]
        }
        $cursor = $cursors[$seg % $CorpusList.Count]
        $offTotal = if ($st.offTotal) { [long]$st.offTotal } else { [long]$seg * [long]$SegSamples }
    } else {
        $cursor = [long]$st.cursor
        $offTotal = [long]$st.cursor
    }
    # 起点片以 state.json 的 curPi 为准。用 $seg % 片数 去推是错的：段号跟片号没关系，
    # 871 % 58 = 1，就把"片0 游标 25000"硬生生推到片1，白训一段别人的片。
    $curPi = if ($null -ne $st.curPi) { [int]$st.curPi } else { $seg % $CorpusList.Count }
    $curOff = $cursor
    if ($st.model -and (Test-Path -LiteralPath (Res $st.model))) {
        $ModelPath = Res $st.model
    }
    Write-Host "续训：第 $seg 段、累计 $stepBase 步、光标 $cursor、最好留出 $bestNats"
} else {
    $stepBase = Get-ActStep $ModelPath
    if ($BaseStep -ge 0) { $stepBase = $BaseStep }
    Write-Host ("开训：起点模型 $ModelPath（step {0}），一片 $SegSamples 样本 × {1} 片 = {2:N0} 样本，留出片 {3}，预算 {4} 分钟" -f `
        $stepBase, $CorpusList.Count, ($SegSamples * $CorpusList.Count), [System.IO.Path]::GetFileName($EvalCorpusPath), $Minutes)
}

# -Fresh 是一次重开：旧日志必须清掉。不清的话新老两轮会接在同一个文件里，
# 而两轮的进度行口径可能已经变了——一份日志里混两种数，看的人只会判成"日志错了"。
if ($Fresh -and (Test-Path -LiteralPath $logPath)) {
    Remove-Item -LiteralPath $logPath -Force
}
if ($Fresh -and (Test-Path -LiteralPath $csvPath)) {
    Remove-Item -LiteralPath $csvPath -Force
}
if ($Fresh -and (Test-Path -LiteralPath (Join-Path $OutDirPath 'probe.log'))) {
    Remove-Item -LiteralPath (Join-Path $OutDirPath 'probe.log') -Force
}
if ($Fresh -and (Test-Path -LiteralPath $detailPath)) {
    Remove-Item -LiteralPath $detailPath -Force
}
if (-not (Test-Path -LiteralPath $csvPath)) {
    Add-Content -LiteralPath $csvPath -Encoding utf8 -Value 'seg,total_step,samples,ms,per_sec,train_nats,eval_nats,lock,fp,off_sample,part'
}

$savedState = {
    param($mdlp)
    $o = [ordered]@{
        seg        = $script:seg + 1     # 下一段从哪开始，已完成的段不重跑
        cursors    = $script:cursors
        offTotal   = $script:offTotal
        curPi      = $script:curPi
        cursor     = $script:cursor
        baseStep   = $script:stepBase
        bestNats   = $script:bestNats
        bestFile   = $script:bestFile
        etaCur     = $script:etaCur
        # 5.1 没有 Path.GetRelativePath，直接存绝对路径；读取处 Res 对绝对路径原样返回。
        model      = $mdlp
        startedAt  = $t0.ToString('s')
        updatedAt  = (Get-Date).ToString('s')
    }
    [System.IO.File]::WriteAllText($stateFile, ($o | ConvertTo-Json), (New-Object System.Text.UTF8Encoding($false)))
}

# 探针一格：拿主训练现场原样复制一份到 probe 目录，只在这份副本上跑一小段定值步长。
# 副本含权重、.qi、.ct 和四个旁路 + slots，所以探针绝不会改动正式训练的状态。
$probeOne = {
    param([string]$Src, [string]$Corp, [long]$OffTok, [long]$Base, [double]$Eta, [int]$Np)
    $pd = Join-Path $OutDirPath 'probe'
    if (-not (Test-Path -LiteralPath $pd)) { New-Item -ItemType Directory -Force -Path $pd | Out-Null }
    Copy-Item -LiteralPath $Src -Destination (Join-Path $pd 'model.state') -Force
    foreach ($f in @('.qi', '.ct')) {
        if (Test-Path -LiteralPath "$Src$f") {
            Copy-Item -LiteralPath "$Src$f" -Destination (Join-Path $pd "model.state$f") -Force
        }
    }
    foreach ($f in @('mom.bin', 'conn.bin', 'connce.bin', 'nbat.bin', 'slots.bin')) {
        $s = Join-Path $OutDirPath $f
        if (Test-Path -LiteralPath $s) { Copy-Item -LiteralPath $s -Destination (Join-Path $pd $f) -Force }
    }
    $env:AESTAB = '1'
    $env:AELO = ('{0:F9}' -f $Eta)
    $env:AEHI = ('{0:F9}' -f $Eta)
    $env:AESIDE = (Join-Path $pd 'model.state.ct')
    $a = @('train', (Join-Path $pd 'model.state'), $Corp, "$OffTok", "$Np",
           "$Block", "$Nblk", "$Stride", "$Nsh", "$Batch", (Join-Path $pd 'probe.state'),
           '0', '0', "$Spk", "$Base", "$Lst", (Join-Path $pd 'model.state'))
    $prevEap = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    $lines = & $ExePath @a 2>&1
    $code = $LASTEXITCODE
    $ErrorActionPreference = $prevEap
    $lost = [double]::NaN
    $seg = ($lines | Where-Object { $_ -match '^SEG ' } | Select-Object -Last 1)
    if ($seg -and ("$seg" -match 'loss=([\d.]+)')) { $lost = [double]$Matches[1] }
    return @($lost, $code)
}

# ---- 连续训练（-KeepGoing）：一个进程吃完整条语料，中途不重启 ----------------
# 段界不再是进程界：片按当前光标排好顺序，用 ',' 串成一个入参交给 train12m，
# 由它在同一个进程里一路读下去（跨片界也在这个进程内处理）。
# 记录照原口径：每 10,000 样本一条 [正式 时刻] PROG 进 train.log；收工补一块段结
# 进 train.log 与 train.csv 一行，state.json 前推；中途检查点进 detail.log。
if ($KeepGoing) {
    $pi0 = [int]$curPi
    $order = @()
    for ($i = 0; $i -lt $CorpusList.Count; $i++) {
        $order += $CorpusList[($pi0 + $i) % $CorpusList.Count]
    }
    $cap = [long]0
    foreach ($p in $order) {
        $cap += [long][Math]::Floor((((Get-Item -LiteralPath $p).Length / 2) - 65) / $Stride)
    }
    $cur0 = [long]$cursors[$pi0]
    $list = ($order -join ',')
    $off0 = $cur0 * [long]$Stride
    $n = $cap - $cur0
    $segOut = Join-Path $OutDirPath ('ckpt_{0:d5}.state' -f $seg)
    $ak = @('train', $ModelPath, $list, "$off0", "$n", "$Block", "$Nblk", "$Stride",
        "$Nsh", "$Batch", $segOut, '0', '0', "$Spk", "$stepBase", "$Lst",
        $(if ($LearnFile) { $LearnFile } else { $ModelPath }))
    if ($Eta -gt 0) { $ak += "$Eta" }
    $env:AEPROBE = '999999999'
    $env:AEKEEP = "$CkptEvery"
    # SENS / 稀疏这两行由 cu 按"每 segLen 个样本"吐一次，segLen 缺省 1 万。
    # 批一大，1 万和一步(批)对不齐：不在结算边界上取样就会吐出"批均触及 0 格"的空账。
    # 把它钉成批，正好一次结算一行，不再出现空行。
    $env:AESEG = "$Batch"
    # 回放（海马槽，每 6 批插 1 批）。单进程连续跑的时候槽是空表，回放批取不到旧窗
    # 退回读语料，却又不算损失、不改势能——等于每 6 批白吃一批样本和训练打架。
    # 默认关；要开就显式 -Replay。
    $env:AEHP = if ($NoReplay) { '0' } else { '1' }
    # 钉长（每段末算一遍权重大小、按行钉住）：默认关过，现在默认开。
    $env:AEPIN = if ($env:AEPIN) { $env:AEPIN } else { '1' }
    # 留出：每段末用同一批固定窗做一次纯前向。留出片路径与窗数交给程序。
    $env:AEHOLD = $EvalCorpusPath
    $env:AEHOLDN = "$EvalN"
    # 段长环境变量不需要了：cu 不再按段结算，日志全由脚本从 PROG 拼。
    # 步长带宽：规矩是 lock 90 到 900，也就是 0.00029735 到 0.00297352。
    $env:AELO = ('{0:F9}' -f $EtaLo)
    $env:AEHI = ('{0:F9}' -f $EtaHi)
    Write-Host ("续训：接上 {0}（step {1}），起片 {2}，游标 {3}，共 {4:N0} 样本；接上就开始正式训练，之后不再重启进程" -f `
        [System.IO.Path]::GetFileName($ModelPath), $stepBase,
        [System.IO.Path]::GetFileName($order[0]), $cur0, $n)
    Add-Content -LiteralPath $logPath -Encoding utf8 -Value (
        "[续训 {0}] 接上 {1}（step {2}），起片 {3} 游标 {4}，共 {5:N0} 样本；此后是连续正式训练，不再重启" -f `
            (Get-Date -Format 'HH:mm:ss'), [System.IO.Path]::GetFileName($ModelPath), $stepBase,
            [System.IO.Path]::GetFileName($order[0]), $cur0, $n)
    $tStart = Get-Date
    $prevEap = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    $segLine = ''
    # 每 10,000 一条的正式块：照参照的形状——
    #   [正式 时刻] [seg] 片号 片文件  样本  样本/秒  训练  全局  step  lock  off
    # 全局 = 这个进程从启动到现在、已经吃过的全部样本的累计平均损失（按样本数加权）。
    # 不是某一段的局部均值：进程依然是一个，读数也一直是一个。
    # 真留出（bpe_0058）不再每块量，收工单独量一次写进 detail.log。
    $cumEnd = @()
    $acc = [long]0
    foreach ($p in $order) {
        $acc += [long][Math]::Floor((((Get-Item -LiteralPath $p).Length / 2) - 65) / $Stride)
        $cumEnd += $acc
    }
    $blocks = 0
    $seen = [long]0
    $cumLoss = [double]0
    $prevDn = [long]0
    $dnBase = [long]-1
    $holdN = [long]0
    $holdEl = [double]0
    $rows = [long]0   # 真正落账的行数（段号只按它走，不按 PROG 条数）
    $Chunk = [int]$Batch   # 报表块长 = 一步的样本数（批），不再写死 1 万
    $lastStep = [long]0
    $lastPtr = [long]0
    $lastLoss = [double]::NaN
    $pendEval = [double]::NaN
    $lastEval = [double]::NaN
    $lastBlockAt = Get-Date
    $bestLoss = [double]::MaxValue
    $bestSeg = 0
    & $ExePath @ak 2>&1 | ForEach-Object {
        $ln = "$_"
        $now = Get-Date -Format 'HH:mm:ss'
        if ($ln -match '^PROG done=(\d+) ce=([\d.]+) eta=([\d.eE+-]+) lock=(\d+)') {
            # 段长 1 万：块长按 1 万整，不从 cu 的 done 取余数。
            # 样本 / step / off 三格都按块数整加 10,000，段号从 state 的段号连号往下数。
            # 改成按 exe 真实的 done 增量：批一改，10,000 这个常量就对不上，
            # 会多出"没结算"的重复行（训练值不变、留出空白、速度是假的）。
            $dn = [long]$Matches[1]
            if ($dnBase -lt 0) {
                # 起点基准：预热吃掉的那些样本不计入步数、off，也不计入速度的钟
                $dnBase = $dn
                $prevDn = $dn
                $lastBlockAt = Get-Date
                $holdEl = [double]0
            }
            $dnRel = $dn - $dnBase
            $ce = [double]$Matches[2]
            $lk = [int]$Matches[4]
            $blocks++
            $ldn = $dn - $prevDn
            $prevDn = $dn
            $el = [Math]::Max(0.001, ((Get-Date) - $lastBlockAt).TotalSeconds)
            if ($pendEval -ne $pendEval -or $ldn -le 0) {
                # 这一条 PROG 没有结算（或就是起点的基准行）：先攒着，等下一次带留出的 PROG 一起落一行
                $holdN += $ldn
                $holdEl += $el
            } else {
            $ldn += $holdN
            $holdN = [long]0
            $el += $holdEl
            $holdEl = [double]0
            $lastBlockAt = Get-Date
            $ptr = $cur0 + $dnRel
            $bi = 0
            while ($bi -lt $cumEnd.Count - 1 -and $ptr -gt $cumEnd[$bi]) { $bi++ }
            $pnum = ($pi0 + $bi) % $CorpusList.Count
            $pnam = [System.IO.Path]::GetFileName($order[$bi])
            $stp = [long]$stepBase + $dnRel
            $rows++
            $segNum = [long]$seg + $rows
            $seen += $ldn
            $cumLoss += $ce * $ldn
            $evs = "{0:F4}" -f $pendEval
            Add-Content -LiteralPath $logPath -Encoding utf8 -Value (
                "[正式 {0}] [{1}] 片{2} {3}  {4:N0} 样本  {5:N0} 样本/秒  训练 {6:F4}  留出 {7}  step {8:N0}  lock {9}  off {10:N0}" -f `
                    $now, $segNum, $pnum, $pnam, $ldn,
                    [Math]::Round($ldn / $el), $ce, $evs, $stp, $lk, ($offTotal + $dnRel))
            $lastStep = $stp
            $lastPtr = $ptr
            $lastLoss = $ce
            if ($pendEval -eq $pendEval) { $evalNats = $pendEval }
            $pendEval = [double]::NaN
            # 最好那一块必须留得住：检查点文件名固定，每 1 万覆盖一次，
            # 这里在块行落账之后按训练损失记最优，一有更好的就把当前
            # 检查点复制成 best.state（只在变好时复制，76 MB/次）。
            if ($ce -lt $bestLoss) {
                $bestLoss = $ce
                $bestSeg = $segNum
                if (Test-Path -LiteralPath $segOut) {
                    Copy-Item -LiteralPath $segOut -Destination (Join-Path $OutDirPath 'best.state') -Force
                    Add-Content -LiteralPath $detailPath -Encoding utf8 -Value (
                        "{0} BEST 段{1} 训练 {2:F4} 已另存 best.state" -f $now, $segNum, $ce)
                }
            }
            }
        } elseif ($ln -match '^EVAL nats=([\d.]+)') {
            # 这一段自己的留出读数（同一批固定窗，进程内前向量出来的）。
            $pendEval = [double]$Matches[1]
            $lastEval = [double]$Matches[1]
            Add-Content -LiteralPath $detailPath -Encoding utf8 -Value ("{0} {1}" -f $now, $ln)
        } elseif ($ln -match '^SENS |^稀疏 ') {
            # cu 每 segLen 个样本吐这两行（原字符串、原输出流），照参照进 train.log。
            # 空账行（n=0 / 0 格）不落 train.log：那是段末没结算那一批的空读数，
            # 只留 detail.log 存档，免得 train.log 里凭空多出几行、也免得这两行
            # 末尾的字面 \n 把后面的 SEG 粘成同一行。
            if ($ln -match '^SENS .* n=0 ' -or $ln -match '^稀疏 批均触及 0 格') {
                Add-Content -LiteralPath $detailPath -Encoding utf8 -Value ("{0} EMPTY {1}" -f $now, $ln)
            } else {
                Add-Content -LiteralPath $logPath -Encoding utf8 -Value ("[正式 {0}] {1}" -f $now, $ln)
            }
        } else {
            Add-Content -LiteralPath $detailPath -Encoding utf8 -Value ("{0} {1}" -f $now, $ln)
        }
    }
    $code = $LASTEXITCODE
    $ErrorActionPreference = $prevEap
    $ms = ((Get-Date) - $tStart).TotalMilliseconds
    $trainNats = [double]::NaN
    $evalNats = [double]::NaN
    if ($segLine -match 'loss=([\d.]+)') { $trainNats = [double]$Matches[1] }
    if ($EvalN -gt 0 -and (Test-Path -LiteralPath $segOut)) {
        $eout = & $ExePath eval $segOut $EvalCorpusPath "$($EvalSample * 8)" "$EvalN" 256 `
            $Nblk "$Stride" 0 0 0 0 0 "$Spk" 2>&1
        $eLine = ($eout | Where-Object { $_ -match '^EVAL ' } | Select-Object -Last 1)
        if ($eLine) { $evalNats = [double]([regex]::Match($eLine, 'nats=([\d.]+)').Groups[1].Value) }
    }
    $evs = if ($evalNats -eq $evalNats) { "{0:F4}" -f $evalNats } else { 'NaN' }
    $perSec = if ($ms -gt 0) { [Math]::Round($lastPtr / ($ms / 1000.0)) } else { 0 }
    # 收工：不写段结、不进 csv，也不拿"剩余全部"当已训量。
    # 只按最后一条真实 SEG 前推光标，写 detail.log；日志里那个假块就是从这里来的，已去掉。
    if ($lastStep -gt 0) {
        Add-Content -LiteralPath $detailPath -Encoding utf8 -Value (
            "[收工 {0}] 进程退出码 {1}，最后一段 step {2}，本进程已吃 {3:N0} 样本，训练 {4:F4}，{5:F1} 分钟" -f `
                (Get-Date -Format 'HH:mm:ss'), $code, $lastStep, $lastPtr, $lastLoss, ($ms / 60000.0))
        $bi2 = 0
        while ($bi2 -lt $cumEnd.Count - 1 -and $lastPtr -gt $cumEnd[$bi2]) { $bi2++ }
        $prevCum = if ($bi2 -gt 0) { [long]$cumEnd[$bi2 - 1] } else { [long]0 }
        $piReal = ($pi0 + $bi2) % $CorpusList.Count
        $curPi = $piReal
        $cursor = [long]($lastPtr - $prevCum)
        $cursors[$piReal] = $cursor
        $offTotal = $offTotal + $lastPtr
        $stepBase = $lastStep
        $seg = [long][Math]::Floor([double]$lastStep / [double]$Chunk) + 1
        & $savedState $ModelPath
        Write-Host ("连续训练收工：最后 step {0}，本进程 {1:N0} 样本，{2:F1} 分钟，退出码 {3}，训练 {4:F4}" -f `
            $lastStep, $lastPtr, ($ms / 60000.0), $code, $lastLoss)
    } else {
        Add-Content -LiteralPath $detailPath -Encoding utf8 -Value (
            "[收工 {0}] 进程退出码 {1}，一段都没结算（{2:F1} 分钟），state.json 不动" -f `
                (Get-Date -Format 'HH:mm:ss'), $code, ($ms / 60000.0))
        Write-Host ("连续训练收工：没有段结，退出码 {0}" -f $code)
    }
    return
}

$stopReason = '完成预设段数'# 段长自适应：起步用 -SegSamples，之后由上一段的降幅改写。
$segWant = [long]$SegSamples
$prevTrain = [double]::NaN
$prevEval = [double]::NaN
# 许诺层（分片机 + 虚拟内存）：exe 里这几格缺省是关（ag=0 / vm=0），
# 所以"脚本驱动"跑出来的可能是一台没点亮的机器。这里在主循环之前钉住，
# 两条路径（-KeepGoing 与逐段重启）都吃同一份：
#   额度块 = SM × 每 SM 驻留块 × 波数；状态槽按驻留数取模（虚拟内存式）。
# 点亮后 exe 开头必打一行「许诺层：SM=.. 每SM驻留=.. 驻留块=.. 波=.. 额度块=..」，
# 日志里没有这一行就是没开——看读数之前先看它。
$env:BP_AUTOGRID = if ($NoAutoGrid) { '0' } else { '1' }
$env:BP_WAVES = "$Waves"
$env:BP_VMSLOT = if ($NoVmSlot) { '0' } else { '1' }
$env:BP_SHARD = "$Shard"
for (; $seg -lt $Segments; $seg++) {
    if ((Get-Date) -ge $deadline) { $stopReason = '到时间预算'; break }

    # 两条读法，由 -FullPass 选：
    #  全遍：一片读到片尾才换下一片，全部片读完就停——每个词元正好进一次。
    #  轮转（默认）：段号决定读哪一片，片尾回片头，适合短预算反复看同一批。
    if ($FullPass) {
        $pi = $curPi
        while ($pi -lt $CorpusList.Count -and $cursors[$pi] -ge $maxPer[$pi]) { $pi = $pi + 1 }
        if ($pi -ge $CorpusList.Count) { $stopReason = '语料读完一遍'; break }
        $curPi = $pi
    } else {
        $pi = $seg % $CorpusList.Count
    }
    $corpusNow = $CorpusList[$pi]
    $maxNow = $maxPer[$pi]
    $cursor = $cursors[$pi]

    # 节奏：预热段 ↔ 正式段交替。预热段跑满 3 分钟（只打 PROG）：
    #   段内 ce 一进 9 以下就立刻转正式，此后一直正式；
    #   没进 9 就到 3 分钟结束，转正式输出一段（10 万样本一块），再回预热 3 分钟。
    if ($WarmDone) {
        $formal = $true
    } elseif ($WarmCe -gt 0 -and $WarmMin -gt 0) {
        $formal = (($seg % 2) -eq 1)
    } else {
        $formal = $true
    }

    # 光标越过片尾就回片头，从头再来一遍。
    if ($cursor -ge $maxNow) { $cursor = 0 }
    # 连续模式（-KeepGoing）：不切段。这一段就从这个光标一路吃到片尾，
    # 一个进程跑到底，账由程序自己每 10,000 样本打一条（AEPROBE）。段长不再由
    # SegSamples 决定，也不会为了"凑满一段"去换片——换片就是重启进程，正是要避免的。
    if ($KeepGoing) {
        $want = [long]($maxNow - $cursor)
        if ($want -lt 1000) { $cursor = 0; $want = [long]$maxNow }
    } else {
        # 预热段长 = 3 分钟 × 实测速度（不按 SegSamples 截断）；正式段按 $segWant，
        # $segWant 由上一段的降幅决定（降得慢就切小段快步走）。
        $want = [long]$segWant
        if (-not $formal -and $WarmMin -gt 0) {
            $want = [long][Math]::Max(1000, [Math]::Round($lastPerSec * 60.0 * $WarmMin))
        }
    }
    $n = [long][Math]::Min($want, $maxNow - $cursor)
    if ($n -le 0) { $cursor = 0; $n = [long][Math]::Min($want, $maxNow) }
    # 片尾余量不够一整段：换到下一片从头起，宁可丢掉这条尾巴，也不让段长被切短。
    # 段长被切短就变成"半段"，批数不够，连续性判据全废（曾经出现过 83,877 这种半段）。
    if (-not $KeepGoing -and $n -lt $want) {
        $pi = ($pi + 1) % $CorpusList.Count
        $corpusNow = $CorpusList[$pi]
        $maxNow = $maxPer[$pi]
        $cursors[$pi] = 0
        $cursor = 0
        $n = [long][Math]::Min($want, $maxNow)
    }

    $segOut = Join-Path $OutDirPath ('ckpt_{0:d5}.state' -f $seg)
    # 旁路（LAG 增益 + 动量）的路径必须与"下一段要读的那份权重"同一份，
    # 否则回退时权重退了、动量没退，状态就错配。这里钉死在 latest.state 旁边。
    if ($env:AESTAB) { $env:AESIDE = (Join-Path $OutDirPath 'latest.state') + '.ct' }
    # 这一段的起手步数：正式期判断"段内预热窗口"要用它，不能拿全局去比。
    $segStartStep = [long]$stepBase

    # ===== B 方案：探针定步长 =====
    # 每 ProbeEvery 段（以及第一次）跑三条探针：同一份权重、同一个 offset、各
    # ProbeSamples 样本，只有步长不同——三点固定跨带，测 lock 90 / 285 / 900。
    # 三点在 log2(eta) 上拟一条抛物线，顶点就是这一步的谷底步长；抛物线开口朝下
    # 或顶点出带就不采纳。判据全是同一批数据上的实测损失，语料难度差在这里被消掉了。
    if ($ProbeEta) {
        if ($probeNow -or $etaCur -le 0 -or ($seg % [Math]::Max(1, $ProbeEvery)) -eq 0) {
            $probeNow = $false
            # 三点跨带：固定测带的下沿、几何中点、上沿（lock 90 / 285 / 900）。
            # 带内任何高度都被实测过，顶点落在带外就等于落在三点外，不会拿外推值当谷底。
            $etas = @( $EtaLo, [Math]::Sqrt($EtaLo * $EtaHi), $EtaHi )
            $pl = @()
            for ($pj = 0; $pj -lt 3; $pj++) {
                $pr = & $probeOne $ModelPath $corpusNow ($cursor * $Stride) $stepBase $etas[$pj] $ProbeSamples
                $pl += [double]$pr[0]
            }
            $xs = @( ([Math]::Log($etas[0], 2)), ([Math]::Log($etas[1], 2)), ([Math]::Log($etas[2], 2)) )
            $whyProbe = ''
            $okProbe = $true
            foreach ($lv in $pl) { if ($lv -ne $lv) { $okProbe = $false } }
            if ($okProbe) {
                $den = ($xs[0] - $xs[1]) * ($xs[0] - $xs[2]) * ($xs[1] - $xs[2])
                $aa = 0.0; $bb = 0.0
                if ([Math]::Abs($den) -gt 0) {
                    $aa = ($pl[0] * ($xs[1] - $xs[2]) + $pl[1] * ($xs[2] - $xs[0]) + $pl[2] * ($xs[0] - $xs[1])) / $den
                    $bb = ($pl[0] * ($xs[2] * $xs[2] - $xs[1] * $xs[1]) + $pl[1] * ($xs[0] * $xs[0] - $xs[2] * $xs[2]) + $pl[2] * ($xs[1] * $xs[1] - $xs[0] * $xs[0])) / $den
                }
                if ($aa -gt 1e-9) {
                    $xstar = -$bb / (2.0 * $aa)
                    $cand = [Math]::Pow(2, $xstar)
                    if ($cand -ge $EtaLo -and $cand -le $EtaHi) {
                        $etaCur = $cand
                        $whyProbe = '谷底在带内（三点实测覆盖全带），采纳'
                    } else {
                        $whyProbe = ('谷底 {0:F7} 出带，保持 {1:F7}' -f $cand, $etaCur)
                    }
                } else {
                    $whyProbe = '曲率非正（抛物线开口朝下），保持'
                }
            } else {
                $whyProbe = '探针没读到 loss，保持'
            }
            # 兜底：第一次探针若没采纳（顶点出带 / 探针失败），etaCur 还是 0，
            # 拿 0 去跑就等于这一段一步没走（lock=0）。没有采纳就用带的中点。
            if ($etaCur -le 0) { $etaCur = $etas[1] }
            Add-Content -LiteralPath (Join-Path $OutDirPath 'probe.log') -Encoding utf8 -Value (
                "[探针 {0}] seg{1} off={2} 三点 L({3:F7})={4:F4} L({5:F7})={6:F4} L({7:F7})={8:F4} a={9:F4} → eta {10:F7}（lock {11:F0}），{12}" -f `
                    (Get-Date -Format 'HH:mm:ss'), $seg, $cursor, $etas[0], $pl[0], $etas[1], $pl[1], $etas[2], $pl[2],
                    $aa, $etaCur, ($etaCur * 302672.0), $whyProbe)
        }
        $env:AESTAB = '1'
        $env:AELO = ('{0:F9}' -f $etaCur)
        $env:AEHI = ('{0:F9}' -f $etaCur)
    }

    $args = @('train', $ModelPath, $corpusNow, "$($cursor * $Stride)", "$n",
        "$Block", "$Nblk", "$Stride", "$Nsh", "$Batch", $segOut, '0', '0', "$Spk", "$stepBase",
        "$Lst")
    # 段内连续读数：每 10,000 样本一条 PROG（按全局步数算，跨段接着数）。
    # 这是预热那条线的形状——一段连续跑 3 分钟、47 批，中途不给判据，只在段末结算。
    $env:AEPROBE = '999999999'
    # 学习率只有一个来源：当前模型段 5 里训练自己上一次写下的值。主件只在第一段
    # 用，之后每段读的是上一段的产物，段末落定的 lr 就这样一段接一段传下去。
    # 命令行不再有 lr 这一路。
    # 最后一位给学习参数的来源件：默认是模型自己；训单段技能件时给通用主件，
    # 学习率的起点与演进就跟着主件走，技能件里不另添段。
    $args += $(if ($LearnFile) { $LearnFile } else { $ModelPath })
    # -Eta 是实验用的定值步长：给了就整段不自己调 eta（argv[18]）。不给则照旧。
    if ($Eta -gt 0) { $args += "$Eta" }

    $out = $null
    $code = 1
    # 参数对账：AEARGS=1 时把这一段的完整命令行写进 detail.log，
    # 段界"学习状态有没有接上"只能靠这行看（传进去的步数、lr 源件、落盘点）。
    if ($env:AEARGS) {
        Add-Content -LiteralPath $detailPath -Encoding utf8 -Value (
            "{0} seg{1} ARGS {2}" -f (Get-Date -Format 'HH:mm:ss'), $seg, ($args -join ' | '))
    }
    for ($try = 1; $try -le 2; $try++) {
        # 5.1 把原生程序的 stderr 包成 ErrorRecord，脚本级 Stop 会直接抛；这里临时降到 Continue。
        $prevEap = $ErrorActionPreference
        $ErrorActionPreference = 'Continue'
        # 严格分阶段，两种格式不混用：
        #   预热段：train.log 只有 [预热 时刻] PROG 一条条；SENS/稀疏/[段] 一律进 detail.log。
        #   正式段：train.log 只有这一段的一块 [正式 时刻]；PROG 一律进 detail.log。
        # 一段只属于一个阶段，段与段之间串行，不会有两个阶段同时往主日志里写。
        $lines = New-Object System.Collections.ArrayList
        # cu 里含中文的格式串，串尾的 \n 会被 cudafe 转义成字面两个字符（二进制里 92 110），
        # 于是"稀疏 …格\nSEG done=…"在管道里是一整个字符串：SEG 计数被吞、日志看着多行粘连。
        # 这里按字面的 \n 拆开，当两行分别处理——脚本侧一处修，不必逐条改 printf。
        & $ExePath @args 2>&1 | ForEach-Object { "$_" -split '\\n' } | ForEach-Object {
            [void]$lines.Add($_)
            $ln = "$_"
            $now = Get-Date -Format 'HH:mm:ss'
            if ($ln -match '^PROG ') {
                $cet = 0.0
                $downt = [long]0
                if ($ln -match 'ce=([\d.]+)') { $cet = [double]$Matches[1] }
                if ($ln -match 'done=(\d+)') { $downt = [long]$Matches[1] }
                if (-not $formal -and -not $WarmDone) {
                    $elapsedMin = ((Get-Date) - $t0).TotalMinutes
                    if ($WarmCe -gt 0 -and $cet -le $WarmCe) {
                        Add-Content -LiteralPath $logPath -Encoding utf8 -Value (
                            "# 预热达标（{0}，{1:N1} 分钟 / step {2:N0} / ce {3:f4} ≤ {4:f2}）→ 立刻转正式，此后一直正式" -f `
                                $now, $elapsedMin, $downt, $cet, $WarmCe)
                        $WarmDone = $true
                        $formal = $true
                    }
                }
                $dest = if ($formal) { $detailPath } else { $logPath }
                Add-Content -LiteralPath $dest -Encoding utf8 -Value (
                    "[{0} {1}] {2}" -f $(if ($formal) { '正式' } else { '预热' }), $now, $ln)
            } elseif ($ln -match '^SENS |^稀疏 |^\[') {
                # 空账行（SENS n=0 / 稀疏 0 格）只留 detail：它是段末没结算那一批的空读数，
                # 写进 train.log 只多出几行；而且这两行尾部来自字面 \n，会把后面的 SEG 粘进来。
                if ($ln -match '^SENS .* n=0 ' -or $ln -match '^稀疏 批均触及 0 格') {
                    Add-Content -LiteralPath $detailPath -Encoding utf8 -Value (
                        "{0} EMPTY seg{1} {2}" -f $now, $seg, $ln)
                } else {
                    $dest = if ($formal) { $logPath } else { $detailPath }
                    Add-Content -LiteralPath $dest -Encoding utf8 -Value (
                        "[{0} {1}] {2}" -f $(if ($formal) { '正式' } else { '预热' }), $now, $ln)
                }
            } elseif ($ln.Trim().Length -gt 0) {
                Add-Content -LiteralPath $detailPath -Encoding utf8 -Value (
                    "{0} seg{1} {2}" -f $now, $seg, $ln)
            }
        }
        $out = $lines
        $code = $LASTEXITCODE
        $ErrorActionPreference = $prevEap
        if ($code -eq 0) { break }
        Write-Host "段 $seg 第 $try 次失败（exit $code），重试" -ForegroundColor Yellow
    }
    if ($code -ne 0) {
        Add-Content -LiteralPath $logPath -Encoding utf8 -Value ("[{0}] 失败 exit={1} off={2} n={3}" -f $seg, $code, $cursor, $n)
        & $savedState $ModelPath
        $stopReason = '段失败'
        break
    }

    $segLine = ($out | Where-Object { $_ -match '^SEG ' } | Select-Object -Last 1)
    # 原始 SEG 行留在旁支：total 是不是接着上一段、lr 是不是段末那一格，都靠它核。
    if ($segLine) {
        Add-Content -LiteralPath $detailPath -Encoding utf8 -Value (
            "{0} seg{1} SEGRAW {2}" -f (Get-Date -Format 'HH:mm:ss'), $seg, $segLine)
    }
    if (-not $segLine) {
        Add-Content -LiteralPath $logPath -Encoding utf8 -Value ("[{0}] 无 SEG 行，输出：{1}" -f $seg, ($out -join ' | '))
        & $savedState $ModelPath
        $stopReason = '无读数'
        break
    }
    $mSeg = [regex]::Match($segLine, 'done=(\d+) total=(\d+) ms=([\d.]+) loss=([\d.]+) fp=(\d+) lock=(-?\d+)')
    # SENS / 稀疏 已经在流水线上按时刻和阶段写进 train.log 了，这里不再重复写。
    $ms = [double]$mSeg.Groups[3].Value
    $trainNats = [double]$mSeg.Groups[4].Value
    # 段长自适应：上一段降得慢就切快步（段短、结算频繁）；降得够多就回长段。
    # 判据用训练损失（每段末最后一批的平滑损失），不掺留出噪声。
    # 探针模式（B 方案）下段长必须恒定：段均只在同段长下可比，长短混着比就是拿
    # 统计口径差当机制差。
    if ($ProbeEta) {
        $segWant = [long]$SegSamples
    } elseif ($prevTrain -eq $prevTrain) {
        $dropS = $prevTrain - $trainNats
        if ($dropS -lt $SlowDrop) {
            $segWant = [long]$FastSegSamples
            $whySeg = "降幅 {0:f3} < {1:f2} → 快步" -f $dropS, $SlowDrop
        } else {
            $segWant = [long]$SegSamples
            $whySeg = "降幅 {0:f3} ≥ {1:f2} → 长段" -f $dropS, $SlowDrop
        }
        Add-Content -LiteralPath $logPath -Encoding utf8 -Value (
            "[策略 {0}] 上段训练降幅 {1:f3} nats → 下段 {2:N0} 样本（{3}）" -f `
                (Get-Date -Format 'HH:mm:ss'), $dropS, $segWant, $whySeg)
    }
    # 探针模式下步长仍然逐段自适应，不许定死：段均 vs 上段段均，小增益、每段限幅 ±10%。
    # 一段只动一次，所以它是最慢的那一格；每 ProbeEvery 段再由探针把 η 拉回谷底做锚，
    # 防止这条段级律一路漂走（批级律在 25k 段上只有 6 个读数，量的是噪声，不用）。
    if ($ProbeEta -and $prevTrain -eq $prevTrain) {
        $relS = ($prevTrain - $trainNats) / [Math]::Abs($prevTrain)
        # 死区：|降幅| < 0.01 就是噪声，这一段不动。10,000 样本一段只有两批多，
        # 段末单点差分只能当噪声，不能让它推着步长走。
        if ([Math]::Abs($relS) -ge 0.01) {
            $mulS = [Math]::Exp(1.5 * $relS)
            if ($mulS -gt 1.10) { $mulS = 1.10 }
            if ($mulS -lt 0.90) { $mulS = 0.90 }
            $etaCur = $etaCur * $mulS
            if ($etaCur -lt $EtaLo) { $etaCur = $EtaLo }
            if ($etaCur -gt $EtaHi) { $etaCur = $EtaHi }
            Add-Content -LiteralPath $detailPath -Encoding utf8 -Value (
                "{0} seg{1} ETASTEP 降幅 {2:f4} → ×{3:f3} → eta {4:F7}（lock {5:F0}）" -f `
                    (Get-Date -Format 'HH:mm:ss'), $seg, $relS, $mulS, $etaCur, ($etaCur * 302672.0))
        }
    }
    $prevTrain = $trainNats
    $fp = $mSeg.Groups[5].Value
    $lock = $mSeg.Groups[6].Value
    $perSec = $n / ($ms / 1000.0)
    $lastPerSec = $perSec          # 下一段预热段长按这一段实测速度折 3 分钟
    $warmN = [long][Math]::Max(1000, [Math]::Round($lastPerSec * 60.0 * [Math]::Max(1, $WarmMin)))
    $stepBase = [long]$mSeg.Groups[2].Value
    $cursor = $cursor + $n
    $cursors[$pi] = $cursor
    $offTotal = $offTotal + $n

    # 先落盘，再拿这一段的产物去测留出——测的必须是刚训出来的那份，
    # 不是段首读进来的那份（否则日志里的"留出"会滞后一段）。
    $ModelPath = $segOut
    $latest = Join-Path $OutDirPath 'latest.state'
    Copy-Item -LiteralPath $segOut -Destination $latest -Force
    # 快记忆（<state>.qi）必须跟着走：训练启动时读的是 <模型>.qi，段末写的却是
    # <段检查点>.qi。只拷 .state 不拷 .qi，下一段的快机制就从零起，等于每段把
    # 攒下的东西清零——1 万段时这就是损失降不下去的主因。
    if (Test-Path -LiteralPath ($segOut + '.qi')) {
        Copy-Item -LiteralPath ($segOut + '.qi') -Destination ($latest + '.qi') -Force
    }
    $ModelPath = $latest

    $evalNats = [double]::NaN
    # eval 是训练进程退出之后才起的独立进程，它不打断那一段的连续性，
    # 所以 -KeepGoing 也照测；只有"回退 / 拷 best"（要求重启训练）才关掉。
    if ($EvalN -gt 0) {
        $prevEap2 = $ErrorActionPreference
        $ErrorActionPreference = 'Continue'
        # 块数必须跟训练同规格：这里写死 64，训练用 -Nblk 24，eval 就会按 64 块
        # × 8 窗去申请显存，紧一点就"批前向状态分配失败"，没有 EVAL 行，留出被记成 NaN。
        $eout = & $ExePath eval $latest $EvalCorpusPath "$($EvalSample * 8)" "$EvalN" 256 $Nblk "$Stride" 0 0 0 0 0 "$Spk" 2>&1
        $ErrorActionPreference = $prevEap2
        $eLine = ($eout | Where-Object { $_ -match '^EVAL ' } | Select-Object -Last 1)
        if ($eLine) {
            $evalNats = [double]([regex]::Match($eLine, 'nats=([\d.]+)').Groups[1].Value)
        }
    }

    # 这一段到底是学了还是伤了：跟**上一段**比，不跟历史最好比。
    # 跟历史最好比的话，只要曾经刷过一次好成绩（比如段798 的 10.0524），之后
    # 每一段都会被判成"伤了"，于是每段回退到同一份权重——训练永远从那一档重跑，
    # 看起来就是原地踏步、跨不过 10。
    # 留出是一段一次的读数，本身有噪声；只差一点点不算"伤了"。
    # 连续训练（-KeepGoing）时这一环整个不参与：没有留出读数，就没有"好/坏"的判据，
    # 也就不存在回退和拷 best——回退本身就要重启一次进程，等于把连续性打断。
    $improved = (-not $KeepGoing) -and (($EvalN -le 0) -or ($evalNats -lt $bestNats))
    $hurt = (-not $KeepGoing) -and ($EvalN -gt 0) -and ($prevEval -eq $prevEval) -and ($evalNats -gt ($prevEval + $RollbackMargin))
    if ($improved) {
        $bestNats = $evalNats
        $bestStep = $stepBase
        # 刚刷新最好留出，说明损失又往下走了一档：曲率变了，旧的步长是按旧谷底定的，
        # 下一段沿用它就是"用上一条河的步长过这一条河"。立刻重探一次。
        $probeNow = $true
        $bestFile = Join-Path $OutDirPath ('best_{0:f4}.state' -f $evalNats)
        Copy-Item -LiteralPath $latest -Destination $bestFile -Force
        Copy-Item -LiteralPath $latest -Destination (Join-Path $OutDirPath 'best.state') -Force
        # 学习状态必须跟权重一起存成"好段那一份"：快记忆 .qi、旁路动量 .ct。
        # 只备权重不备这两样，回退时就是把好权重配上一副坏脑子。
        foreach ($bp in @($bestFile, (Join-Path $OutDirPath 'best.state'))) {
            foreach ($sfx in @('.qi', '.ct')) {
                $src = $latest + $sfx
                if (Test-Path -LiteralPath $src) { Copy-Item -LiteralPath $src -Destination ($bp + $sfx) -Force }
            }
        }
    } elseif ($hurt -and (Test-Path -LiteralPath (Join-Path $OutDirPath 'best.state'))) {
        # 这一段把权重训伤了：别让它成为下一段的起点，退回最好那份接着走。
        # 光标不回退——坏的是这一步的更新，不是这批语料。
        Copy-Item -LiteralPath (Join-Path $OutDirPath 'best.state') -Destination $latest -Force
        # 退权重，就要把那一份的快记忆与动量一起退回来。只退 .state 不退 .qi/.ct，
        # 下一段就是"好权重 + 坏快记忆 + 坏动量"，读数会一直坏在 12 上不下来。
        foreach ($sfx in @('.qi', '.ct')) {
            $src = (Join-Path $OutDirPath 'best.state') + $sfx
            if (Test-Path -LiteralPath $src) {
                Copy-Item -LiteralPath $src -Destination ($latest + $sfx) -Force
            }
        }
        $ModelPath = $latest
        if ($null -ne $bestStep) { $stepBase = $bestStep }
        # 一步把留出训坏了（不是读数噪声，是越过了谷底）：那一档步长对当前曲率太大，
        # 先降一档再重探，别退回去之后还用同一档再撞一次。
        if ($ProbeEta) {
            $etaCur = $etaCur * 0.85
            if ($etaCur -lt $EtaLo) { $etaCur = $EtaLo }
            $probeNow = $true
            Add-Content -LiteralPath $detailPath -Encoding utf8 -Value (
                "{0} seg{1} ETAHURT 留出 {2:f4} 比上段 {3:f4} 差 → eta ×0.85 → {4:F7}（lock {5:F0}）" -f `
                    (Get-Date -Format 'HH:mm:ss'), $seg, $evalNats, $prevEval, $etaCur, ($etaCur * 302672.0))
        }
        Write-Host ("[{0}] 留出 {1:f4} 比上段 {2:f4} 差，退回最好那份" -f $seg, $evalNats, $prevEval) -ForegroundColor Yellow
    }
    $prevEval = $evalNats

    # 每段落一次回主件：浏览器读的就是主件，不回写它，训多久页面都不动。
    # 只换段 1 的语言块，行为网和别的段不碰（langput 负责）。
    # 只回写"留出变好"的段：训坏的那一段留在 run 目录里当证据，在线件不动。
    if ($WriteBack -and $improved) {
        $lp = Join-Path $repo 'build\langput.exe'
        if (Test-Path -LiteralPath $lp) {
            $wout = & $lp $StatePath $latest 2>&1
            Write-Host ($wout -join ' ')
        } else {
            Write-Host "回写跳过：没有 $lp（先跑 .\tools\build.ps1 -What langput）" -ForegroundColor Yellow
        }
    }

    # off 这一列写的是真正传给训练程序的词元偏移，不是光标本身，
    # 免得再把「样本计数」当成「词元位置」看错。
    $tag = if ($formal) { '正式' } else { '预热' }
    $line = "[{0}] 片{1} {2}  {3:N0} 样本  {4:N0} 样本/秒  训练 {5:f4}  留出 {6:f4}  step {7:N0}  lock {8}  off {9:N0}" -f `
        $seg, $pi, [System.IO.Path]::GetFileName($corpusNow), $n, $perSec, $trainNats, $evalNats, $stepBase, $lock, $offTotal
    $dest = if ($formal) { $logPath } else { $detailPath }
    Add-Content -LiteralPath $dest -Encoding utf8 -Value (
        "[{0} {1}] {2}" -f $tag, (Get-Date -Format 'HH:mm:ss'), $line)
    Add-Content -LiteralPath $csvPath -Encoding utf8 -Value (
        "$seg,$stepBase,$n,$([math]::Round($ms,1)),$([math]::Round($perSec,0)),$trainNats,$evalNats,$lock,$fp,$offTotal,$pi")
    Write-Host $line

    & $savedState $ModelPath

    # 只留最近 KeepCkpt 份段检查点，best 不动。
    $ckeys = Get-ChildItem -LiteralPath $OutDirPath -Filter 'ckpt_*.state' |
        Sort-Object LastWriteTime -Descending
    if ($ckeys.Count -gt $KeepCkpt) {
        $ckeys | Select-Object -Skip $KeepCkpt | ForEach-Object { Remove-Item -LiteralPath $_.FullName -Force }
    }
    $bkeys = Get-ChildItem -LiteralPath $OutDirPath -Filter 'best_*.state' |
        Sort-Object LastWriteTime -Descending
    if ($bkeys.Count -gt 3) {
        $bkeys | Select-Object -Skip 3 | ForEach-Object { Remove-Item -LiteralPath $_.FullName -Force }
    }
}

$dt = ((Get-Date) - $t0).TotalMinutes
$lastTrain = $null
if (Test-Path -LiteralPath $csvPath) {
    $rows = @(Import-Csv -LiteralPath $csvPath)
    if ($rows.Count -gt 0) { $lastTrain = $rows[-1] }
}
Write-Host ''
Write-Host ("停：{0}，用时 {1:N1} 分钟，共 {2} 段" -f $stopReason, $dt, $seg)
if ($lastTrain) {
    Write-Host ("最后一段：训练 {0} nats，留出 {1} nats，累计 step {2}" -f $lastTrain.train_nats, $lastTrain.eval_nats, $lastTrain.total_step)
}
Write-Host ("最好留出：{0} nats → {1}" -f $bestNats, $bestFile)
Write-Host ("日志 {0}，曲线 {1}" -f $logPath, $csvPath)

$summaryLines = @(
    ("stop = {0}" -f $stopReason),
    ("minutes = {0:N1}" -f $dt),
    ("segments = {0}" -f $seg),
    ("best_nats = {0}" -f $bestNats),
    ("best_file = {0}" -f $bestFile),
    ("model = {0}" -f $ModelPath)
)
[System.IO.File]::WriteAllLines((Join-Path $OutDirPath 'done.txt'), $summaryLines,
    (New-Object System.Text.UTF8Encoding($false)))
