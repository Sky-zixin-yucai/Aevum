# 统一训练入口：训练只对一套权重族，不为任何单项能力另造“模型”。
#
#   <id>.state              通用权重主件：段 1 权重、段 2 状态、段 3 可塑性
#   <id>.<能力>.state       能力权重（二进制），名字由主件派生：如 <id>.lang.state
#   <id>.state.<角色>       行为核旁注：act / rig / v / w / exps
#
# 两种训练写回的都是这套文件，区别只在算力与数据：
#   -Ability behavior   每拍在线学，driver 直接改主件与旁注
#   -Ability lang       离线批训，直接训主件里的段 4（语言专家），其余段原样
#                       带着；不再切裸档、不再拼回，训完就是一份完整 .state
#
# 例（路径都由调用方给，脚本里不写死任何具体文件名）：
#   tools\drive\train.ps1 -State <通用主件>.state -Ability behavior -Exe <driver> -Fast 1000000
#   tools\drive\train.ps1 -State <通用主件>.state -Ability lang -Exe <train12m> -Corpus <语料片> -Holdout <留出片>
param(
    [Parameter(Mandatory = $true)][string]$State,   # 通用权重主件，必须是 <id>.state
    [ValidateSet('behavior', 'lang')][string]$Ability = 'behavior',
    [string]$Exe = '',          # 必填：训练程序
    [string]$ShareExe = '',      # lang 可选：把这一轮数据过一遍共享段 1 的程序
    [string]$SegPutExe = 'dist\bin\segput.exe',  # lang 装回：只搬段 4 的段级工具
    [int]$ShareSteps = 0,       # 0 = 不做共享；>0 时按这么多步喂核
    [string[]]$Corpus = @(),    # lang 必填：语料片，可写一个、一串或通配
    [string]$Holdout = '',
    [string]$OutDir = 'build\train',
    [int]$Fast = 0,             # behavior 必填：跑多少拍
    [int]$Minutes = 240,
    [int]$SegSamples = 10000,
    [int]$EvalN = 2048,         # 留出评估用多少个窗：窗多读数稳，代价是每段多等一会儿
    [int]$Batch = 512,
    [int]$Nblk = 64,
    [switch]$Fresh
)

$ErrorActionPreference = 'Stop'
# 原生程序（driver）输出 UTF-8 中文，这里显式按 UTF-8 解、按 UTF-8 写盘；
# 不设的话会被系统代码页（936）先吃一遍，落成“鍊掕溅涓婇檺=0.80”那种双解码。
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$OutputEncoding = [System.Text.Encoding]::UTF8
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
Set-Location $repo

function Res([string]$p) {
    if ([System.IO.Path]::IsPathRooted($p)) { return $p }
    return (Join-Path $repo $p)
}

# 能力主件名由主件名派生：<id>.state → <id>.<能力>.state。
# 规则与 mem_family.h 一致，脚本里不手写后缀组合。
function Get-AbilityPath([string]$main, [string]$ability) {
    if ($main -notmatch '\.state$') { throw "主件必须以 .state 结尾：$main" }
    $stem = $main.Substring(0, $main.Length - 6)
    if ($stem -match '\.[A-Za-z0-9]+$') { throw "给的是具体能力文件，-State 要通用主件：$main" }
    return "$stem.$ability.state"
}

# 累计步数：两种主件的步数都在头偏移 16 字节（MCPK v5 与 BPRT 在这一格对齐），
# 裸档在偏移 4。只按一种容器写死，会把 BPRT 的版本号当步数读出来。
function Get-ActStep([string]$p) {
    $fs = [System.IO.File]::OpenRead($p)
    try {
        $b = New-Object byte[] 96
        $n = $fs.Read($b, 0, 96)
    } finally { $fs.Close() }
    $m = [BitConverter]::ToUInt32($b, 0)
    if ($n -ge 96 -and ($m -eq 0x4B50434D -or $m -eq 0x42505254 -or $m -eq 0x42505253)) {
        return [long][BitConverter]::ToUInt32($b, 16)
    }
    return [long][BitConverter]::ToUInt32($b, 4)
}

if (-not $Exe) { throw "缺 -Exe：传入训练程序" }
$StatePath = Res $State
if (-not (Test-Path -LiteralPath $StatePath)) { throw "缺通用主件 $StatePath" }
$ExePath = Res $Exe
if (-not (Test-Path -LiteralPath $ExePath)) { throw "缺训练程序 $ExePath" }
$OutDirPath = Res $OutDir
if (-not (Test-Path -LiteralPath $OutDirPath)) {
    [void](New-Item -ItemType Directory -Path $OutDirPath)
}

# 读出主件的段表：段号 → payload 起始偏移与长度。
#
# 两种容器都在这里认，不另开第二条路：
#   MCPK v5：32 字节头 + 段表（id + bytes）
#   BPRT   ：96 字节头，没有段表。按布局给出等价的两段——段 1 权重、段 2 成熟度。
#            语言专家（段 4）在这个容器里根本不存在：语言权重就是段 1 本身。
#            上层按号找段 4 自然找不到，就不会误以为"有语言段可以单独训"。
function Get-SegTable([string]$p) {
    $fs = [System.IO.File]::OpenRead($p)
    try {
        $h = New-Object byte[] 96
        $hn = $fs.Read($h, 0, 96)
        $magic = [BitConverter]::ToUInt32($h, 0)
        if ($magic -eq 0x42505254) {
            $wb = [BitConverter]::ToUInt32($h, 60)
            $mb = [BitConverter]::ToUInt32($h, 72)
            return @(
                [pscustomobject]@{ Id = 1; Off = 96; Len = $wb },
                [pscustomobject]@{ Id = 2; Off = 96 + $wb; Len = $mb }
            )
        }
        if ($hn -lt 32 -or $magic -ne 0x4B50434D) { throw "$p 既不是 MCPK 也不是 BPRT" }
        $bytes = [BitConverter]::ToUInt32($h, 8)
        $secs = [BitConverter]::ToUInt32($h, 24)
        $end = 32 + $bytes
        $t = @()
        $off = 32
        [void]$fs.Seek(32, 'Begin')
        for ($i = 0; $i -lt $secs -and $off + 8 -le $end; $i++) {
            $b = New-Object byte[] 8
            [void]$fs.Read($b, 0, 8)
            $id = [BitConverter]::ToUInt32($b, 0)
            $len = [BitConverter]::ToUInt32($b, 4)
            $t += [pscustomobject]@{ Id = $id; Off = $off + 8; Len = $len }
            # 段体要跳过：段头只有 8 字节，payload 紧跟其后。
            [void]$fs.Seek([int64]$len, 'Current')
            $off += 8 + $len
        }
        return $t
    } finally { $fs.Close() }
}

# 段内容哈希：用来证明训练只动了该动的段。
function Get-SegHash([string]$p, [int]$off, [int]$len) {
    $fs = [System.IO.File]::OpenRead($p)
    try {
        [void]$fs.Seek([int64]$off, 'Begin')
        $buf = New-Object byte[] $len
        $r = 0
        while ($r -lt $len) {
            $n = $fs.Read($buf, $r, $len - $r)
            if ($n -le 0) { break }
            $r += $n
        }
        return [BitConverter]::ToString([System.Security.Cryptography.SHA256]::Create().ComputeHash($buf))
    } finally { $fs.Close() }
}

# 段内自带步数（段 4 是 BPRR 自描述块，步数在 payload 第 5 个字节起）。
function Get-SegStep([string]$p, [int]$id) {
    $t = @(Get-SegTable $p | Where-Object { $_.Id -eq $id })
    if ($t.Count -ne 1 -or $t[0].Len -lt 8) { return -1 }
    $fs = [System.IO.File]::OpenRead($p)
    try {
        [void]$fs.Seek([int64]($t[0].Off + 4), 'Begin')
        $b = New-Object byte[] 4
        [void]$fs.Read($b, 0, 4)
        return [long][BitConverter]::ToUInt32($b, 0)
    } finally { $fs.Close() }
}

# 通用主件是三段 MCPK：段 1 权重、段 2 状态、段 3 可塑性。
# 能力文件是二进制的单项权重；训练只改它，不动主件的状态与可塑性。
if ($Ability -eq 'behavior') {
    if ($Fast -le 0) { throw "行为核要 -Fast：跑多少拍" }
    # 页面在跑时，driver 正连着同一份主件一拍一拍地学——那就是在线训练本身。
    # 这时再起第二个实例，两个进程会抢同一份旁注（谁后写谁赢），学出来的东西
    # 互相覆盖。所以先认有没有活的 driver：有就只报状态，不另起。
    # 命令行里记的是调用时给的路径（可能是相对路径），所以按主件文件名认，
    # 不按拼好的绝对路径认，否则永远匹配不上、等于没接这道门。
    $leaf = Split-Path -Leaf $StatePath
    $live = @(Get-CimInstance Win32_Process -Filter "Name='driver.exe'" -ErrorAction SilentlyContinue |
        Where-Object { $_.CommandLine -and $_.CommandLine.IndexOf($leaf, [StringComparison]::OrdinalIgnoreCase) -ge 0 })
    if ($live.Count -gt 0) {
        $ids = ($live | ForEach-Object { $_.ProcessId }) -join ', '
        Write-Host ("页面正在跑（driver {0}），它就是在线的这一路：同一份主件、同一拍循环。" -f $ids)
        Write-Host "不另起实例，避免两个写者抢同一份器官。进度看 build\srv.err，或直接看页面。"
        return
    }
    $log = Join-Path $OutDirPath 'behavior.log'
    Write-Host ("训练 {0}：行为核在线学 {1} 拍，日志 {2}" -f $StatePath, $Fast, $log)
    $prev = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    $out = & $ExePath --state $StatePath --fast $Fast 2>&1
    $code = $LASTEXITCODE
    $ErrorActionPreference = $prev
    # 落盘一律 UTF-8：Tee 走的是管道编码，中文标题会被再解一次。
    [System.IO.File]::WriteAllLines($log, @($out | ForEach-Object { $_.ToString() }),
        (New-Object System.Text.UTF8Encoding($false)))
    $out | ForEach-Object { $_.ToString() }
    if ($code -ne 0) { throw "行为核退出 $code" }
    return
}

# 语言专家：段 4。语言训练不另切裸档——它直接训主件里那一段，其余段原样带着。
$segs = Get-SegTable $StatePath
$langSeg = @($segs | Where-Object { $_.Id -eq 4 })
if ($langSeg.Count -eq 0) {
    $hb = New-Object byte[] 4
    $fs = [System.IO.File]::OpenRead($StatePath)
    try { [void]$fs.Read($hb, 0, 4) } finally { $fs.Close() }
    if ([BitConverter]::ToUInt32($hb, 0) -eq 0x42505254) {
        throw ("主件是 BPRT：这个容器里没有段 4。语言权重就是权重段本身（段 1），" +
               "不存在一份可以单独训的语言专家。行为训练走 -Ability behavior；" +
               "段 4 那一条（含 segput 装回、段 5 学习参数）属于 MCPK 旧容器，不在主路上")
    }
    throw "主件没有段 4（语言专家）：先用 m12mk -lang 装一次，再训"
}
if ($Corpus.Count -eq 0) { throw "语言能力要 -Corpus：语料片" }

$runDir = Join-Path $OutDirPath $Ability
if (-not (Test-Path -LiteralPath $runDir)) { [void](New-Item -ItemType Directory -Path $runDir) }

# 在副本上训，主件先不动：另一路训练（小车）随时可能在改段 1。
$model = Join-Path $runDir 'model.state'
Copy-Item -LiteralPath $StatePath -Destination $model -Force
Write-Host ("训练 {0}：段 4 语言专家，副本 {1}" -f $StatePath, $model)

$longArgs = @{
    Model       = $model
    Corpus      = $Corpus
    Holdout     = $Holdout
    Exe         = $ExePath
    OutDir      = $runDir
    SegSamples  = $SegSamples
    EvalN       = $EvalN
    Batch       = $Batch
    Nblk        = $Nblk
    Minutes     = $Minutes
    # 通用主件一起传下去：语言训练的学习率与退火从它的段 5 取，不再写死在
    # 训练程序里。这就是"参数一样"——同一份参数，两种能力都读它。
    State       = $StatePath
    Fresh       = $Fresh
}
& (Join-Path $PSScriptRoot 'train_long.ps1') @longArgs

$best = Join-Path $runDir 'best.state'
if (-not (Test-Path -LiteralPath $best)) {
    Write-Host "没有 best.state，主件未更新" -ForegroundColor Yellow
    return
}

# 装回前只核对段表结构：段 5 的学习率是训练自己这一段写下的值，本来就该变，
# 不再拿它的哈希当门槛。
$keep = @(5)
$bestSegs = Get-SegTable $best
foreach ($id in $keep) {
    $a = @($segs | Where-Object { $_.Id -eq $id })
    $b = @($bestSegs | Where-Object { $_.Id -eq $id })
    if ($a.Count -ne 1 -or $b.Count -ne 1 -or $a[0].Len -ne $b[0].Len) {
        throw "段 $id 的段表对不上，拒绝装回"
    }
}

$step = Get-ActStep $best
$bakDir = Join-Path $repo 'build\trash\weights'
if (-not (Test-Path -LiteralPath $bakDir)) { [void](New-Item -ItemType Directory -Path $bakDir) }
$bak = Join-Path $bakDir ((Split-Path -Leaf $StatePath) + '.bak')
Copy-Item -LiteralPath $StatePath -Destination $bak -Force

# 搬段 4（语言专家）和段 5（这一轮末的学习率）；段 1/2/3 是小车这几分钟里刚写进去的，不碰。
$segPut = Res $SegPutExe
if (-not (Test-Path -LiteralPath $segPut)) { throw "缺段级装回程序 $segPut" }
Write-Host ("装回 {0}：段 4 与段 5，step={1}，旧件备份 {2}" -f $StatePath, $step, $bak)
& $segPut $best $StatePath 4
if ($LASTEXITCODE -ne 0) { throw "段级装回退出 $LASTEXITCODE" }

# 段 5 也搬：这一轮末落定的学习率就写在它的 lang_lr 上。只搬这一格，
# 下一轮起手才不是又从 2048 重来。
& $segPut $best $StatePath 5
if ($LASTEXITCODE -ne 0) { throw "段 5 装回退出 $LASTEXITCODE" }

# 装回后再验一次：段 4 里的步数得是这一轮训出来的那个。
# 驾驶那边正五秒一次整份重写主件，万一它读到的还是替换前的旧件、又把旧的
# 段 4 写回去了，这里能看出来并重装。
$wantStep = Get-SegStep $best 4
if ($wantStep -ge 0) {
    for ($i = 0; $i -lt 3; $i++) {
        if ((Get-SegStep $StatePath 4) -eq $wantStep) { break }
        Write-Host ("段 4 没落上去（要 {0}），重试第 {1} 次" -f $wantStep, ($i + 1)) -ForegroundColor Yellow
        & $segPut $best $StatePath 4
    }
    if ((Get-SegStep $StatePath 4) -ne $wantStep) { throw "段 4 装回后步数仍是旧的，主件不再被这一轮更新" }
}

# 共享段 1：语言这轮的梯度进不了核，但数据与质量能进它的通道。
# 核按自己的规则长，只改段 1，别的段（含刚装回的段 4）原样。
if ($ShareExe -and $ShareSteps -gt 0) {
    $sharePath = Res $ShareExe
    if (-not (Test-Path -LiteralPath $sharePath)) { throw "缺共享程序 $sharePath" }
    $st = Get-Content -LiteralPath (Join-Path $runDir 'state.json') -Raw | ConvertFrom-Json
    $nats = [int][math]::Round([double]$st.bestNats * 1000)
    Write-Host ("共享段 1：{0} 步，nats 千分 {1}" -f $ShareSteps, $nats)
    & $sharePath $StatePath $Corpus[0] $ShareSteps $nats $StatePath
    if ($LASTEXITCODE -ne 0) { throw "共享段 1 退出 $LASTEXITCODE" }
}
