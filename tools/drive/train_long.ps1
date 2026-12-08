# 长时间训练驱动：按固定样本数分段调用 build\train.exe，天然断点续训。
#
# 每段读上一段的 .act、跑一段、落盘、把 SEG / EVAL 行追加进日志；
# 段与段之间不重置学习率（baseStep 用 .act 头里的 step 字段续上）。
# 中断后原样重跑本脚本即从 state.json 的检查点继续。
#
# 常用：
#   pwsh tools\drive\train_long.ps1                        # 默认 240 分钟，从所选模型并入
#   pwsh tools\drive\train_long.ps1 -Minutes 480
#   pwsh tools\drive\train_long.ps1 -Fresh                 # 忽略旧 state，重新开跑
#
# 看效果：另开一个窗口 Get-Content build\run_long\train.log -Wait
param(
    [string]$Model = 'build\e64_3m.act',
    [string]$Corpus = 'build\part0.u16',
    [string]$OutDir = 'build\run_long',
    [string]$Exe = 'build\train.exe',
    [int]$SegSamples = 0,      # 0 = 一段正好走一遍语料（推荐，段长恒定、无碎片）
    [int]$Segments = 200,
    [long]$StartSample = 0,
    [long]$EvalSample = 5500000,
    [int]$EvalN = 4096,
    [int]$Batch = 4096,
    [int]$Nblk = 64,
    [int]$Nsh = 8,
    [int]$Block = 256,
    [int]$KeepCkpt = 3,
    [double]$Minutes = 240,
    [switch]$Fresh
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)

function Res([string]$p) {
    if ([System.IO.Path]::IsPathRooted($p)) { return $p }
    return (Join-Path $repo $p)
}

function Get-ActStep([string]$p) {
    $fs = [System.IO.File]::OpenRead($p)
    try {
        $b = New-Object byte[] 8
        [void]$fs.Read($b, 0, 8)
    } finally { $fs.Close() }
    return [long][BitConverter]::ToUInt32($b, 4)
}

$ModelPath = Res $Model
$CorpusPath = Res $Corpus
$ExePath = Res $Exe
$OutDirPath = Res $OutDir

foreach ($p in @($ModelPath, $CorpusPath, $ExePath)) {
    if (-not (Test-Path -LiteralPath $p)) { throw "缺文件 $p" }
}
if (-not (Test-Path -LiteralPath $OutDirPath)) {
    [void](New-Item -ItemType Directory -Path $OutDirPath)
}

$stateFile = Join-Path $OutDirPath 'state.json'
$logPath = Join-Path $OutDirPath 'train.log'
$csvPath = Join-Path $OutDirPath 'train.csv'

# 语料里能切出多少个样本：一窗 64 字，最后一窗还要多一个字做目标。
$words = (Get-Item -LiteralPath $CorpusPath).Length / 2
$maxSamples = [long][Math]::Floor(($words - 65) / 64)
if ($maxSamples -le 0) { throw "语料太短" }
if ($SegSamples -le 0 -or $SegSamples -gt $maxSamples) { $SegSamples = [int]$maxSamples }

$cursor = $StartSample
$baseStep = 0
$seg = 0
$bestNats = [double]::PositiveInfinity
$bestFile = ''
$t0 = Get-Date
$deadline = $t0.AddMinutes($Minutes)

if ((-not $Fresh) -and (Test-Path -LiteralPath $stateFile)) {
    $st = Get-Content -LiteralPath $stateFile -Raw | ConvertFrom-Json
    $cursor = [long]$st.cursor
    $baseStep = [long]$st.baseStep
    $seg = [int]$st.seg
    $bestNats = [double]$st.bestNats
    $bestFile = [string]$st.bestFile
    if ($st.model -and (Test-Path -LiteralPath (Res $st.model))) {
        $ModelPath = Res $st.model
    }
    Write-Host "续训：第 $seg 段、累计 $baseStep 步、光标 $cursor、最好留出 $bestNats"
} else {
    $baseStep = Get-ActStep $ModelPath
    Write-Host "开训：起点模型 $ModelPath（step $baseStep），一段 $SegSamples 样本，预算 $Minutes 分钟"
}

if (-not (Test-Path -LiteralPath $logPath)) {
    Add-Content -LiteralPath $logPath -Encoding utf8 -Value "# 段号, 累计步数, 样本/秒, 训练平均 nats, 留出 nats, lock, fp"
}
if (-not (Test-Path -LiteralPath $csvPath)) {
    Add-Content -LiteralPath $csvPath -Encoding utf8 -Value 'seg,total_step,samples,ms,per_sec,train_nats,eval_nats,lock,fp,off_sample'
}

$savedState = {
    param($mdlp)
    $o = [ordered]@{
        seg        = $script:seg + 1     # 下一段从哪开始，已完成的段不重跑
        cursor     = $script:cursor
        baseStep   = $script:baseStep
        bestNats   = $script:bestNats
        bestFile   = $script:bestFile
        model      = [System.IO.Path]::GetRelativePath($repo, $mdlp)
        startedAt  = $t0.ToString('s')
        updatedAt  = (Get-Date).ToString('s')
    }
    [System.IO.File]::WriteAllText($stateFile, ($o | ConvertTo-Json), (New-Object System.Text.UTF8Encoding($false)))
}

$stopReason = '完成预设段数'
for (; $seg -lt $Segments; $seg++) {
    if ((Get-Date) -ge $deadline) { $stopReason = '到时间预算'; break }

    # 光标越过片尾就回到片头，从头再来一遍。
    if ($cursor -ge $maxSamples) { $cursor = 0 }
    $n = [long][Math]::Min([long]$SegSamples, $maxSamples - $cursor)
    if ($n -le 0) { $cursor = 0; $n = [long][Math]::Min([long]$SegSamples, $maxSamples) }

    $segOut = Join-Path $OutDirPath ('ckpt_{0:d5}.act' -f $seg)
    $args = @('train', $ModelPath, $CorpusPath, "$($cursor * 8)", "$n",
        "$Block", "$Nblk", '0', "$Nsh", "$Batch", $segOut, '0', '0', '0', "$baseStep")

    $out = $null
    $code = 1
    for ($try = 1; $try -le 2; $try++) {
        $out = & $ExePath @args 2>&1
        $code = $LASTEXITCODE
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
    if (-not $segLine) {
        Add-Content -LiteralPath $logPath -Encoding utf8 -Value ("[{0}] 无 SEG 行，输出：{1}" -f $seg, ($out -join ' | '))
        & $savedState $ModelPath
        $stopReason = '无读数'
        break
    }
    $mSeg = [regex]::Match($segLine, 'done=(\d+) total=(\d+) ms=([\d.]+) loss=([\d.]+) fp=(\d+) lock=(-?\d+)')
    $ms = [double]$mSeg.Groups[3].Value
    $trainNats = [double]$mSeg.Groups[4].Value
    $fp = $mSeg.Groups[5].Value
    $lock = $mSeg.Groups[6].Value
    $perSec = $n / ($ms / 1000.0)
    $baseStep = [long]$mSeg.Groups[2].Value
    $cursor = $cursor + $n

    # 先落盘，再拿这一段的产物去测留出——测的必须是刚训出来的那份，
    # 不是段首读进来的那份（否则日志里的"留出"会滞后一段）。
    $ModelPath = $segOut
    $latest = Join-Path $OutDirPath 'latest.act'
    Copy-Item -LiteralPath $segOut -Destination $latest -Force
    $ModelPath = $latest

    $evalNats = [double]::NaN
    if ($EvalN -gt 0) {
        $eout = & $ExePath eval $latest $CorpusPath "$($EvalSample * 8)" "$EvalN" 256 64 2>&1
        $eLine = ($eout | Where-Object { $_ -match '^EVAL ' } | Select-Object -Last 1)
        if ($eLine) {
            $evalNats = [double]([regex]::Match($eLine, 'nats=([\d.]+)').Groups[1].Value)
        }
    }

    if ($evalNats -lt $bestNats) {
        $bestNats = $evalNats
        $bestFile = Join-Path $OutDirPath ('best_{0:f4}.act' -f $evalNats)
        Copy-Item -LiteralPath $latest -Destination $bestFile -Force
        Copy-Item -LiteralPath $latest -Destination (Join-Path $OutDirPath 'best.act') -Force
    }

    $line = "[{0}] {1:N0} 样本  {2:N0} 样本/秒  训练 {3:f4}  留出 {4:f4}  step {5:N0}  lock {6}" -f `
        $seg, $n, $perSec, $trainNats, $evalNats, $baseStep, $lock
    Add-Content -LiteralPath $logPath -Encoding utf8 -Value $line
    Add-Content -LiteralPath $csvPath -Encoding utf8 -Value (
        "$seg,$baseStep,$n,$([math]::Round($ms,1)),$([math]::Round($perSec,0)),$trainNats,$evalNats,$lock,$fp,$cursor")
    Write-Host $line

    & $savedState $ModelPath

    # 只留最近 KeepCkpt 份段检查点，best 不动。
    $ckeys = Get-ChildItem -LiteralPath $OutDirPath -Filter 'ckpt_*.act' |
        Sort-Object LastWriteTime -Descending
    if ($ckeys.Count -gt $KeepCkpt) {
        $ckeys | Select-Object -Skip $KeepCkpt | ForEach-Object { Remove-Item -LiteralPath $_.FullName -Force }
    }
    $bkeys = Get-ChildItem -LiteralPath $OutDirPath -Filter 'best_*.act' |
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
