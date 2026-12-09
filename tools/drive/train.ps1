# 统一训练入口：训练只对一套权重族，不为任何单项能力另造“模型”。
#
#   <id>.state              通用权重主件：段 1 权重、段 2 状态、段 3 可塑性
#   <id>.<能力>.state       能力权重（二进制），名字由主件派生：如 <id>.lang.state
#   <id>.state.<角色>       行为核旁注：act / rig / v / w / exps
#
# 两种训练写回的都是这套文件，区别只在算力与数据：
#   -Ability behavior   每拍在线学，driver 直接改主件与旁注
#   -Ability lang       离线批训，训完装回 <id>.<能力>.state 段 1
#
# 例（路径都由调用方给，脚本里不写死任何具体文件名）：
#   tools\drive\train.ps1 -State <通用主件>.state -Ability behavior -Exe <driver> -Fast 1000000
#   tools\drive\train.ps1 -State <通用主件>.state -Ability lang -Exe <train12m> -PackExe <m12mk> -Corpus <语料片> -Holdout <留出片>
param(
    [Parameter(Mandatory = $true)][string]$State,   # 通用权重主件，必须是 <id>.state
    [ValidateSet('behavior', 'lang')][string]$Ability = 'behavior',
    [string]$Exe = '',          # 必填：训练程序
    [string]$PackExe = '',      # 必填（lang）：把裸档装回能力主件的程序
    [string[]]$Corpus = @(),    # lang 必填：语料片，可写一个、一串或通配
    [string]$Holdout = '',
    [string]$OutDir = 'build\train',
    [int]$Fast = 0,             # behavior 必填：跑多少拍
    [int]$Minutes = 240,
    [int]$SegSamples = 245760,
    [int]$Batch = 512,
    [int]$Nblk = 64,
    [switch]$Fresh
)

$ErrorActionPreference = 'Stop'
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

# 裸 .act 头的第 4~8 字节是累计步数；装回时原样带回去。
function Get-ActStep([string]$p) {
    $fs = [System.IO.File]::OpenRead($p)
    try {
        $b = New-Object byte[] 8
        [void]$fs.Read($b, 0, 8)
    } finally { $fs.Close() }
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

# 通用主件是三段 MCPK：段 1 权重、段 2 状态、段 3 可塑性。
# 能力文件是二进制的单项权重；训练只改它，不动主件的状态与可塑性。
if ($Ability -eq 'behavior') {
    if ($Fast -le 0) { throw "行为核要 -Fast：跑多少拍" }
    $log = Join-Path $OutDirPath 'behavior.log'
    Write-Host ("训练 {0}：行为核在线学 {1} 拍，日志 {2}" -f $StatePath, $Fast, $log)
    $prev = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    & $ExePath --state $StatePath --fast $Fast 2>&1 | Tee-Object -FilePath $log
    $code = $LASTEXITCODE
    $ErrorActionPreference = $prev
    if ($code -ne 0) { throw "行为核退出 $code" }
    return
}

# 语言能力：切裸档 → 离线批训 → 装回能力主件段 1。
$abilityState = Res (Get-AbilityPath $State $Ability)
if (-not (Test-Path -LiteralPath $abilityState)) { throw "缺能力主件 $abilityState" }
if ($Corpus.Count -eq 0) { throw "语言能力要 -Corpus：语料片" }
if (-not $PackExe) { throw "缺 -PackExe：把裸档装回能力主件的程序" }
$PackPath = Res $PackExe
if (-not (Test-Path -LiteralPath $PackPath)) { throw "缺装回程序 $PackPath" }

$base = Join-Path $OutDirPath 'base.act'
Write-Host ("训练 {0}：从 {1} 切裸档 → {2}" -f $abilityState, $Ability, $base)

# 能力主件 = 32 字节头 + 8 字节段表 + 整份裸档，跳过前 40 字节就是裸档。
$src = [System.IO.File]::OpenRead($abilityState)
try {
    [void]$src.Seek(40, 'Begin')
    $dst = [System.IO.File]::Create($base)
    try {
        $buf = New-Object byte[] 4194304
        while (($r = $src.Read($buf, 0, $buf.Length)) -gt 0) { $dst.Write($buf, 0, $r) }
    } finally { $dst.Close() }
} finally { $src.Close() }

$runDir = Join-Path $OutDirPath $Ability
$longArgs = @{
    Model       = $base
    Corpus      = $Corpus
    Holdout     = $Holdout
    Exe         = $ExePath
    OutDir      = $runDir
    SegSamples  = $SegSamples
    Batch       = $Batch
    Nblk        = $Nblk
    Minutes     = $Minutes
    # 通用主件一起传下去：语言训练的学习率与退火从它的段 5 取，不再写死在
    # 训练程序里。这就是"参数一样"——同一份参数，两种能力都读它。
    State       = $StatePath
    Fresh       = $Fresh
}
& (Join-Path $PSScriptRoot 'train_long.ps1') @longArgs

$best = Join-Path $runDir 'best.act'
if (-not (Test-Path -LiteralPath $best)) {
    Write-Host "没有 best.act，能力主件未更新" -ForegroundColor Yellow
    return
}

$step = Get-ActStep $best
$bakDir = Join-Path $repo 'build\trash\weights'
if (-not (Test-Path -LiteralPath $bakDir)) { [void](New-Item -ItemType Directory -Path $bakDir) }
$bak = Join-Path $bakDir ((Split-Path -Leaf $abilityState) + '.bak')
Copy-Item -LiteralPath $abilityState -Destination $bak -Force

Write-Host ("装回 {0}：step={1}，旧件备份 {2}" -f $abilityState, $step, $bak)
& $PackPath -lang $best $abilityState $step
if ($LASTEXITCODE -ne 0) { throw "装回退出 $LASTEXITCODE" }
