# 离线训练驱动：一段一个进程，段与段之间把八件势能搬过去，断了就从 state.json 接着来。
#
# 只有一条路径。这里没有第二条路，也没有策略层：
#   · 一段 = 一个训练进程，吃 -SegSamples 个样本；跑完退出，下一段再起一个。
#   · 段与段之间搬八件势能：.state、.qi、.ct、mom.bin、slots.bin、conn.bin、
#     connce.bin、nbat.bin。搬不动的会写在 detail.log 的「势能段间」行里。
#   · 每段末写一次 state.json（段号、各片游标、累计步数、模型路径）。
#     被强杀、断电、关窗口，重新原样跑本脚本就从这个断点继续。
#   · 学习率只有两个选择：-Eta 给一个数就是定值；不给（0）就交给引擎自己
#     存在段 5 里的那份记录去走。脚本不调步长、不回滚、不挑 best、不败者。
#
# 常用：
#   pwsh tools\drive\train_long.ps1 -Model <起点.state> -Exe build\train12m.exe `
#        -Corpus <语料通配> -Holdout <留出片> -OutDir <目录> -Minutes 240
#   pwsh tools\drive\train_long.ps1 ... -Fresh          # 忽略旧 state.json，从第一段重开
#   pwsh tools\drive\train_long.ps1 ... -Eta 0.0023    # 定值步长
#
# 看进度：Get-Content <OutDir>\train.log -Tail 20
# 看细节：Get-Content <OutDir>\detail.log -Tail 50
param(
    [Parameter(Mandatory = $true)][string]$Model,
    [string]$State = '',                 # 学习参数的来源件；默认就是被训的模型自己
    [Parameter(Mandatory = $true)][string[]]$Corpus,
    [string]$Holdout = '',
    [string]$Exe = '',
    [string]$OutDir = 'models\logs\train',
    [string]$LogDir = '',                # 日志三件（train.log/train.csv/detail.log）落这里；空则跟 OutDir 同目录
    [int]$SegSamples = 25000,            # 一段吃多少样本
    [int]$Segments = 400,                # 最多几段
    [double]$Minutes = 240,              # 总时限
    [int]$Batch = 10000,
    [int]$Nblk = 72,
    [int]$Shard = 58,                    # 分片机绑片
    [int]$Block = 256,
    [int]$Nsh = 8,
    [int]$Stride = 64,
    [int]$Spk = 14,
    [int]$Lst = 1,
    [int]$EvalN = 4096,                  # 留出窗数；0 = 不量留出
    [long]$EvalSample = 5500000,         # 留出取样位置（窗），×8 得词元偏移
    [double]$Eta = 0,                    # 0 = 引擎自己走；>0 = 定值步长
    [double]$EtaLo = 0.00029735,         # 不给 -Eta 时下发的步长下沿
    [double]$EtaHi = 0.00297352,         # 上沿
    [int]$BaseStep = -1,                 # >=0 时强制把它当累计步数（等于重置学习率）
    [switch]$Fresh
)

$ErrorActionPreference = 'Stop'
# 日志一律 UTF-8 落盘，重定向到文件时不随系统代码页变乱码。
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
        $b = New-Object byte[] 96
        $n = $fs.Read($b, 0, 96)
    } finally { $fs.Close() }
    $m = [BitConverter]::ToUInt32($b, 0)
    if ($n -ge 96 -and ($m -eq 0x4B50434D -or $m -eq 0x42505254 -or $m -eq 0x42505253)) {
        return [long][BitConverter]::ToUInt32($b, 16)
    }
    return [long][BitConverter]::ToUInt32($b, 4)
}
# 步长带宽下发：定值就是三处同一个数；否则上下沿各给一个，引擎取 clamp。
function Set-EtaBand([double]$Mid, [double]$Lo, [double]$Hi) {
    if ($Mid -gt 0) {
        $v = '{0:F9}' -f $Mid
        $env:AEMID = $v; $env:AELO = $v; $env:AEHI = $v
        return
    }
    $env:AELO = '{0:F9}' -f $Lo
    $env:AEHI = '{0:F9}' -f $Hi
}

if (-not $Exe) { throw "缺 -Exe：传入 train12m.exe 的路径" }
$ModelPath = Res $Model
$ExePath = Res $Exe
$OutDirPath = Res $OutDir
foreach ($p in @($ModelPath, $ExePath)) { if (-not (Test-Path -LiteralPath $p)) { throw "缺文件 $p" } }
if ($State) {
    $LearnFile = Res $State
    if (-not (Test-Path -LiteralPath $LearnFile)) { throw "缺学习参数来源件 $LearnFile" }
} else {
    $LearnFile = $ModelPath
}

# ---- 语料：通配展开、逐片核在、留出片剔出训练集 --------------------------------
$CorpusList = @()
foreach ($c in $Corpus) {
    $cp = Res $c
    if ($cp -match '[*?]') {
        $hit = @(Get-ChildItem -Path $cp -File | Sort-Object Name | ForEach-Object { $_.FullName })
        if ($hit.Count -eq 0) { throw "通配没匹配到文件 $cp" }
        $CorpusList += $hit
    } else { $CorpusList += $cp }
}
foreach ($p in $CorpusList) { if (-not (Test-Path -LiteralPath $p)) { throw "缺语料 $p" } }
if ($CorpusList.Count -eq 0) { throw "没有语料" }

$EvalCorpusPath = ''
if ($Holdout) {
    $EvalCorpusPath = Res $Holdout
    if (-not (Test-Path -LiteralPath $EvalCorpusPath)) { throw "缺留出语料 $EvalCorpusPath" }
    $CorpusList = @($CorpusList | Where-Object { $_ -ne $EvalCorpusPath })
    if ($CorpusList.Count -eq 0) { throw "训练集被留出片剔空了" }
} else {
    $EvalCorpusPath = $CorpusList[0]
    Write-Host "注意：未指定 -Holdout，留出就是训练片 $([System.IO.Path]::GetFileName($EvalCorpusPath))，读数偏乐观" -ForegroundColor Yellow
}

if (-not (Test-Path -LiteralPath $OutDirPath)) { [void](New-Item -ItemType Directory -Path $OutDirPath) }
# 存档（state.json / ckpt_*.state）留在 OutDir；日志可以单开一个目录，便于一夜下来的
# 记录与模型分开放。
$LogDirPath = $OutDirPath
if ($LogDir) {
    $LogDirPath = Res $LogDir
    if (-not (Test-Path -LiteralPath $LogDirPath)) { [void](New-Item -ItemType Directory -Path $LogDirPath) }
}
$stateFile = Join-Path $OutDirPath 'state.json'
$logPath = Join-Path $LogDirPath 'train.log'
$csvPath = Join-Path $LogDirPath 'train.csv'
$detailPath = Join-Path $LogDirPath 'detail.log'

# 光标口径：每次前进 Stride 个词元，偏移 = 光标 × Stride。片尾要留出 65 个词元的窗。
$maxPer = @()
foreach ($p in $CorpusList) {
    $words = (Get-Item -LiteralPath $p).Length / 2
    $maxPer += [long][Math]::Floor(($words - 65) / $Stride)
}
if (($maxPer | Measure-Object -Maximum).Maximum -le 0) { throw "语料太短" }

$cursors = @()
for ($i = 0; $i -lt $CorpusList.Count; $i++) { $cursors += [long]0 }
$curPi = 0
$offTotal = [long]0
$stepBase = -1
$segStart = 0
$t0 = Get-Date
$deadline = $t0.AddMinutes($Minutes)
$stopReason = '段数走满'

# ---- 断点续训：state.json 在哪就从哪接 ------------------------------------------
$resumeFrom = ''
if ((-not $Fresh) -and (Test-Path -LiteralPath $stateFile)) {
    $st = Get-Content -LiteralPath $stateFile -Raw | ConvertFrom-Json
    $stepBase = [long]$st.baseStep
    $segStart = [int]$st.seg
    if ($st.cursors) {
        for ($i = 0; $i -lt $CorpusList.Count -and $i -lt $st.cursors.Count; $i++) { $cursors[$i] = [long]$st.cursors[$i] }
    }
    if ($null -ne $st.curPi) { $curPi = [int]$st.curPi }
    if ($null -ne $st.offTotal) { $offTotal = [long]$st.offTotal }
    if ($st.model -and (Test-Path -LiteralPath (Res $st.model))) {
        $ModelPath = Res $st.model
        $resumeFrom = Split-Path -Leaf $ModelPath
    }
}
if ($BaseStep -ge 0) { $stepBase = [long]$BaseStep }
if ($stepBase -lt 0) { $stepBase = Get-ActStep $ModelPath }

# -Fresh 是重开：旧日志必须清掉，否则新老两轮混在同一个文件里。
if ($Fresh) {
    foreach ($f in @($logPath, $csvPath, $detailPath)) {
        if (Test-Path -LiteralPath $f) { Remove-Item -LiteralPath $f -Force }
    }
}
if (-not (Test-Path -LiteralPath $csvPath)) {
    Add-Content -LiteralPath $csvPath -Encoding utf8 -Value 'seg,step,samples,per_sec,train_nats,eval_nats,lock,part,off'
}

# ---- 八件势能：唯一一个搬运入口 ------------------------------------------------
# 起跑：& $Potency -Start <起点.state>  -Dest <本目录 latest.state> -Side <latest.state.ct>
# 段间：& $Potency -Start <上一段 ckpt>  -Dest <latest.state> -Follow
# .ct 由 cu 自己写进 Side 路径；上一段没落 .ct 不算缺，也不清掉现有的。
$Potency = {
    param([string]$Start, [string]$Dest, [string]$Side = '', [switch]$Follow)
    $sdir = Split-Path -Parent $Start
    $ddir = Split-Path -Parent $Dest
    if (-not (Test-Path -LiteralPath $ddir)) { New-Item -ItemType Directory -Force -Path $ddir | Out-Null }
    $sameDir = ([System.IO.Path]::GetFullPath($sdir)) -eq ([System.IO.Path]::GetFullPath($ddir))
    if (-not $Side) { $Side = $Dest + '.ct' }
    $got = New-Object System.Collections.ArrayList
    $lost = New-Object System.Collections.ArrayList
    if (-not $sameDir -or ((Split-Path -Leaf $Start) -ne (Split-Path -Leaf $Dest))) {
        Copy-Item -LiteralPath $Start -Destination $Dest -Force
    }
    [void]$got.Add('.state')
    foreach ($sx in @('.qi', '.ct')) {
        $src = $Start + $sx
        $to = if ($sx -eq '.qi') { $Dest + '.qi' } else { $Side }
        if (Test-Path -LiteralPath $src) {
            if (-not ([System.IO.Path]::GetFullPath($src) -eq [System.IO.Path]::GetFullPath($to))) {
                Copy-Item -LiteralPath $src -Destination $to -Force
            }
            [void]$got.Add($sx)
        } elseif (-not ($Follow -and $sx -eq '.ct')) {
            [void]$lost.Add($sx)
        }
    }
    foreach ($f in @('mom.bin', 'slots.bin', 'conn.bin', 'connce.bin', 'nbat.bin')) {
        $src = Join-Path $sdir $f
        if (Test-Path -LiteralPath $src) {
            if (-not $sameDir) { Copy-Item -LiteralPath $src -Destination (Join-Path $ddir $f) -Force }
            [void]$got.Add($f)
        } else { [void]$lost.Add($f) }
    }
    Add-Content -LiteralPath $detailPath -Encoding utf8 -Value (
        "{0} 势能{1} 起点 {2} → {3} | 接上 {4}/{5}（{6}）| 缺 {7} | .ct {8}" -f `
            (Get-Date -Format 'HH:mm:ss'), $(if ($Follow) { '段间' } else { '起跑' }), `
            (Split-Path -Leaf $Start), (Split-Path -Leaf $Dest), $got.Count, ($got.Count + $lost.Count), `
            ($got -join ' '), $(if ($lost.Count -gt 0) { $lost -join ' ' } else { '无' }), $Side)
}

$savedState = {
    param([string]$mdlp, [int]$nextSeg)
    $o = [ordered]@{
        seg       = $nextSeg
        cursors   = $script:cursors
        offTotal  = $script:offTotal
        curPi     = $script:curPi
        baseStep  = $script:stepBase
        model     = $mdlp
        startedAt = $script:t0.ToString('s')
        updatedAt = (Get-Date).ToString('s')
    }
    [System.IO.File]::WriteAllText($stateFile, ($o | ConvertTo-Json), (New-Object System.Text.UTF8Encoding($false)))
}

# ---- 许诺层（分片机 + 虚拟内存）------------------------------------------------
# 额度层关掉、按 Nblk 直接给块：额度层按"驻留块 × 波"算，30 波 = 2160 块，
# 2160 × 125.7 MB 在 16 GB 卡上必然 out of memory（实测就是这样退的）。
# 这三格写死，不留开关——开着跑不起来的东西不该是默认可选项。
# 槽（VMSLOT）只在单层 VQ 档接过分片换入换出；12 层 dense 这条路上没人用它，
# 开着只会把显存吃到爆（实测 32 窗一批就 out of memory）。这里关掉。
$env:BP_AUTOGRID = '0'
$env:BP_WAVES = '30'
$env:BP_VMSLOT = '0'
$env:BP_SHARD = "$Shard"

# 一条固定不变的环境：段内不吐 PROG、不留出（留出由脚本在段末单独量）、不回放、不钉长。
$env:AEPROBE = '999999999'
$env:AEHP = '0'
$env:AEPIN = '0'

if ($resumeFrom) {
    Write-Host ("续训：第 {0} 段起，累计 {1:N0} 步，游标 {2}，模型 {3}" -f $segStart, $stepBase, $cursors[$curPi], $resumeFrom)
    Add-Content -LiteralPath $logPath -Encoding utf8 -Value (
        "[续训 {0}] 第 {1} 段起，累计 {2:N0} 步，起片 {3} 游标 {4}，模型 {5}" -f `
            (Get-Date -Format 'HH:mm:ss'), $segStart, $stepBase,
            [System.IO.Path]::GetFileName($CorpusList[$curPi]), $cursors[$curPi], $resumeFrom)
} else {
    Write-Host ("开训：起点 {0}（step {1:N0}），一段 {2:N0} 样本 × {3} 片，留出 {4}，预算 {5} 分钟" -f `
        (Split-Path -Leaf $ModelPath), $stepBase, $SegSamples, $CorpusList.Count,
        [System.IO.Path]::GetFileName($EvalCorpusPath), $Minutes)
}

# ---- 主循环：一段一个进程，段末结算一次 ---------------------------------------
$lastPerSec = 0.0
for ($seg = $segStart; $seg -lt $Segments; $seg++) {
    if ((Get-Date) -ge $deadline) { $stopReason = '到点'; break }

    $corpusNow = $CorpusList[$curPi]
    $maxNow = $maxPer[$curPi]
    $cursor = [long]$cursors[$curPi]
    if ($cursor -ge $maxNow) { $cursor = 0 }
    $n = [long][Math]::Min([long]$SegSamples, $maxNow - $cursor)
    if ($n -le 0) { $cursor = 0; $n = [long][Math]::Min([long]$SegSamples, $maxNow) }
    $offTok = $cursor * [long]$Stride
    $segOut = Join-Path $OutDirPath ('ckpt_{0:d5}.state' -f $seg)
    $latest = Join-Path $OutDirPath 'latest.state'

    # 势能先搬到位：权重 + .qi + .ct + 五件旁路。搬完这一段的起点就是 latest.state。
    if ($seg -eq $segStart) {
        & $Potency -Start $ModelPath -Dest $latest -Side ($latest + '.ct')
    } else {
        & $Potency -Start (Join-Path $OutDirPath ('ckpt_{0:d5}.state' -f ($seg - 1))) -Dest $latest -Follow
    }
    $ModelPath = $latest

    # 步长：定值就三处同值；不给就只下发上下沿，交给引擎段 5 那份记录。
    Set-EtaBand -Mid $Eta -Lo $EtaLo -Hi $EtaHi
    $env:AESIDE = $latest + '.ct'
    # 段内每 SegSamples 样本落一次盘（进程被杀也不丢这一段的势能）；结算点同频。
    $env:AEKEEP = "$SegSamples"
    $env:AESEG = "$n"

    $argv = @('train', $ModelPath, $corpusNow, "$offTok", "$n",
        "$Block", "$Nblk", "$Stride", "$Nsh", "$Batch", $segOut, '0', '0', "$Spk", "$stepBase",
        "$Lst", $LearnFile)
    if ($Eta -ne 0) { $argv += "$Eta" }

    $tSeg = Get-Date
    $lines = New-Object System.Collections.ArrayList
    $segLine = ''
    $code = 1
    for ($try = 1; $try -le 2; $try++) {
        $prevEap = $ErrorActionPreference
        $ErrorActionPreference = 'Continue'
        # cu 里含中文的格式串尾部 \n 会被 cudafe 转成字面两个字符，一行会粘两条记录，
        # 这里按字面 \n 拆开分别处理。
        & $ExePath @argv 2>&1 | ForEach-Object { "$_" -split '\\n' } | ForEach-Object {
            $ln = "$_"
            [void]$lines.Add($ln)
            if ($ln.Trim().Length -gt 0) {
                Add-Content -LiteralPath $detailPath -Encoding utf8 -Value (
                    "{0} seg{1} {2}" -f (Get-Date -Format 'HH:mm:ss'), $seg, $ln)
            }
        }
        $segLine = ($lines | Where-Object { $_ -match '^SEG ' } | Select-Object -Last 1)
        $code = $LASTEXITCODE
        $ErrorActionPreference = $prevEap
        if ($code -eq 0) { break }
        Write-Host "段 $seg 第 $try 次失败（exit $code），重试" -ForegroundColor Yellow
    }
    if ($code -ne 0) {
        Add-Content -LiteralPath $logPath -Encoding utf8 -Value ("[{0}] 失败 exit={1} off={2} n={3}" -f $seg, $code, $offTok, $n)
        $stopReason = '段失败'
        break
    }

    $ms = ((Get-Date) - $tSeg).TotalMilliseconds
    $trainNats = [double]::NaN
    $stepNow = $stepBase + $n
    $lockNow = 0
    if ($segLine -match 'loss=([\d.]+)') { $trainNats = [double]$Matches[1] }
    if ($segLine -match 'total=(\d+)') { $stepNow = [long]$Matches[1] }
    if ($segLine -match 'lock=(-?\d+)') { $lockNow = [int]$Matches[1] }
    $perSec = if ($ms -gt 0) { [Math]::Round($n / ($ms / 1000.0)) } else { 0 }
    if ($perSec -gt 0) { $lastPerSec = $perSec }

    # 留出：段末一次纯前向。绑片环境会带进子进程、把读数打坏（实测 10.69 → 0.33），
    # 所以量之前把 BP_SHARD 置 0，量完还原。
    $evalNats = [double]::NaN
    if ($EvalN -gt 0 -and (Test-Path -LiteralPath $segOut)) {
        $prevEap2 = $ErrorActionPreference
        $ErrorActionPreference = 'Continue'
        $shardSave = $env:BP_SHARD
        $env:BP_SHARD = '0'
        try {
            $eout = & $ExePath eval $segOut $EvalCorpusPath "$($EvalSample * 8)" "$EvalN" 256 $Nblk "$Stride" 0 0 0 0 0 "$Spk" 2>&1
            $eLine = ($eout | Where-Object { $_ -match '^EVAL ' } | Select-Object -Last 1)
            if ($eLine) { $evalNats = [double]([regex]::Match($eLine, 'nats=([\d.]+)').Groups[1].Value) }
        } finally {
            if ($null -eq $shardSave) { $env:BP_SHARD = '0' } else { $env:BP_SHARD = $shardSave }
            $ErrorActionPreference = $prevEap2
        }
    }

    # 账：游标前进、片号轮转、步数与累计样本前推。
    $cursors[$curPi] = $cursor + $n
    $partName = [System.IO.Path]::GetFileName($corpusNow)
    $curPi = ($curPi + 1) % $CorpusList.Count
    $offTotal += $n
    $stepBase = $stepNow

    $evs = if ($evalNats -eq $evalNats) { '{0:F4}' -f $evalNats } else { 'NaN' }
    $trs = if ($trainNats -eq $trainNats) { '{0:F4}' -f $trainNats } else { 'NaN' }
    $line = '[正式 {0}] [{1}] {2}  {3:N0} 样本  {4:N0} 样本/秒  训练 {5}  留出 {6}  step {7:N0}  lock {8}  off {9:N0}' -f `
        (Get-Date -Format 'HH:mm:ss'), $seg, $partName, $n, $perSec, $trs, $evs, $stepNow, $lockNow, $offTotal
    Add-Content -LiteralPath $logPath -Encoding utf8 -Value $line
    Add-Content -LiteralPath $csvPath -Encoding utf8 -Value (
        '{0},{1},{2},{3},{4},{5},{6},{7},{8}' -f $seg, $stepNow, $n, $perSec, $trs, $evs, $lockNow, $partName, $offTotal)
    Write-Host $line

    # .ct（LAG 势能）由 cu 写在 latest.state.ct。复制到本段产物旁边，下次从
    # ckpt_0000X.state 续训才接得上这一份；不复制就会「接上 7/8、缺 .ct」，
    # LAG 每段从头再来，读数会一直偏低一截。
    if (Test-Path -LiteralPath $env:AESIDE) {
        Copy-Item -LiteralPath $env:AESIDE -Destination ($segOut + '.ct') -Force
    }

    # 落断点：下一段从哪里起，全写在这一份里。杀进程后重跑本脚本就接这里。
    # model 记这一段的产物（ckpt_{seg}.state），不是本段起点 latest.state——
    # 记错就会从"上一段的起点"重跑一段，白吃一遍。
    & $savedState $segOut ($seg + 1)
}

# ---- 收工 ---------------------------------------------------------------------
$min = ((Get-Date) - $t0).TotalMinutes
Add-Content -LiteralPath $logPath -Encoding utf8 -Value (
    '[收工 {0}] {1}，跑到第 {2} 段，累计 step {3:N0}，{4:N0} 样本，{5:F1} 分钟，最后速度 {6:N0} 样本/秒' -f `
        (Get-Date -Format 'HH:mm:ss'), $stopReason, $seg, $stepBase, $offTotal, $min, $lastPerSec)
Write-Host ("收工：{0}，共 {1:N0} 步 / {2:N0} 样本 / {3:F1} 分钟" -f $stopReason, $stepBase, $offTotal, $min)
