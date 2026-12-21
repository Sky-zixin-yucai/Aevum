# train_plain.ps1 —— 一条命令，一个进程，从第一片开头一直吃到最后一片末尾。
#
# 这个脚本故意什么策略都没有：
#   · 不切段、不重启进程、不判降幅、不换长短段；
#   · 不回滚、不留 best、不跟上一次比；
#   · 不改学习率：eta 由 -Eta 定死（走引擎 argv[18] 的定值通路，自适应律整趟不启动）；
#   · 不设 SENS / 稀疏 / 带宽那些环境变量，全部走引擎默认。
#
# 它只做三件事：把语料片拼成一条流交给 train12m、把日志原样落盘、到点或跑完收工。
# 权重落盘用引擎自己的 AEKEEP 滚动写（先 .ckpt 再改名，硬停也不会留半份）。
#
# 用法：
#   pwsh D:\Aevum\tools\drive\train_plain.ps1 -Model <起点.state> -OutDir <目录> `
#        -Eta 0.0023127346 -Hours 8
#
#   -Hours 0 表示不设时限，把整条流吃完为止。

param(
    [Parameter(Mandatory = $true)][string]$Model,
    [Parameter(Mandatory = $true)][string]$OutDir,
    [string]$CorpusDir = 'D:\Aevum\dist\corpus\v50257',
    [string]$Holdout   = 'D:\Aevum\dist\corpus\v50257\bpe_0058.u16',
    [string]$Exe       = 'D:\Aevum\build\train12m_fix48.exe',
    # lock 700 = 0.0023127346；lock 500 = 0.0016519533；lock 443 = 0.0014636306
    [double]$Eta       = 0.0023127346,
    [int]$Batch        = 4096,
    [int]$Stride       = 64,
    [int]$Nblk         = 64,
    [int]$Spk          = 32,
    [long]$Off         = 0,
    [long]$Total       = 0,        # 0 = 语料全长（词元流里的窗口数）
    [long]$BaseStep    = 0,
    [long]$KeepEvery   = 250000,   # 每多少样本滚一次盘；0 = 只在跑完时落一次
    [long]$QReset      = 25000,    # 每多少样本把成熟度表（me/m1/m2）清零，对应逐段模式
                                   # 每段重启时的那次清零；0 = 不清（老行为，会漂）
    [int]$Report       = 65536,    # 每多少样本吐一次结算行（只是打日志，不参与任何判断）
    [double]$Hours     = 0,        # 0 = 不限时
    [switch]$DryRun                # 只打印组装好的命令，不启动
)

$ErrorActionPreference = 'Stop'
$OutputEncoding = [Console]::OutputEncoding = [System.Text.UTF8Encoding]::new($false)

foreach ($p in @($Model, $Exe)) {
    if (-not (Test-Path -LiteralPath $p)) { throw "找不到：$p" }
}
if (-not (Test-Path -LiteralPath $CorpusDir)) { throw "找不到语料目录：$CorpusDir" }
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

# 语料片：目录里所有 bpe_*.u16，按名字排序，剔掉留出那片
$holdFull = if (Test-Path -LiteralPath $Holdout) { (Resolve-Path -LiteralPath $Holdout).Path } else { $null }
$parts = Get-ChildItem -LiteralPath $CorpusDir -Filter 'bpe_*.u16' |
    Sort-Object Name |
    Where-Object { $holdFull -eq $null -or $_.FullName -ne $holdFull }
if ($parts.Count -eq 0) { throw "语料目录里没有 bpe_*.u16：$CorpusDir" }

# 一条流的窗口数：每片 floor((词元数 - 65) / Stride)
$maxPer = @()
$sumWin = [long]0
foreach ($f in $parts) {
    $words = [long][math]::Floor($f.Length / 2)
    $w = [long][math]::Floor(($words - 65) / $Stride)
    $maxPer += $w
    $sumWin += $w
}
if ($Total -le 0) { $Total = $sumWin - $Off }
if ($Total -le 0) { throw "总数算出来是 $Total，检查 -Off / -Stride" }

$list = ($parts | ForEach-Object { $_.FullName }) -join ';'
$outState = Join-Path $OutDir 'model.state'
$logPath = Join-Path $OutDir 'plain.log'
$errPath = Join-Path $OutDir 'plain.err'

# 环境变量：只设架构本身要用的这五个，其余一律不设
# AELO / AEMID / AEHI 不清：-Eta 0 走自适应时，带宽要能从外部给（缺省带子是给
# DEN=256 那代标的，步长实际被削到 1/4，DEN 改成 8 之后得重新给）。
Remove-Item Env:AEHP, Env:AEPIN, Env:AESKIP, Env:AESYN,
            Env:AEPROBE, Env:AESIDE, Env:AEHOLD, Env:AEHOLDN, Env:AESEG, Env:AENETA,
            Env:AENABS, Env:BP_AUTOGRID, Env:BP_WAVES, Env:BP_VMSLOT, Env:BP_SHARD -ErrorAction SilentlyContinue
$env:AEKEEP = "$KeepEvery"     # 滚动落盘间隔
$env:AESEG  = "$Report"        # 结算/打点间隔
$env:AEPIN  = '1'              # 段末把 bpe 每行长度钉回启动时的范数。不开的话 eta 一高
                               # 权重范数就没有上界，700 这种步长几万样本内直接把读数推到 19+
$env:AEQRESET = "$QReset"      # 成熟度表回收周期（等同逐段每段重启做的清零）
$env:AEPROBE = '999999999'     # 关掉每万样本的逐条探针，日志只留结算行
if (Test-Path -LiteralPath $Holdout) {
    $env:AEHOLD  = $Holdout    # 留出片，引擎自己在结算点量
    $env:AEHOLDN = '4096'
}

# train 的位置参数：mode model corpus off total block nblk stride nsh batch out
#                    12  13 spk base_step lst learn_file [eta]
$exeArgs = @(
    'train', $Model, $list, "$Off", "$Total",
    '256', "$Nblk", "$Stride", '0', "$Batch", $outState,
    '0', '0', "$Spk", "$BaseStep", '1', $Model, ("{0:F10}" -f $Eta)
)

$banner = @(
    "起跑 $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')",
    "  起点  $Model",
    "  落盘  $outState（每 $KeepEvery 样本滚一次，保留一份 .prev）",
    "  语料  $($parts.Count) 片 → 一条流，$($sumWin.ToString('N0')) 窗；本次 $($Total.ToString('N0')) 窗，起点偏移 $Off",
    "  超参  eta=$("{0:F10}" -f $Eta)（定值，整趟不动） batch=$Batch stride=$Stride nblk=$Nblk spk=$Spk",
    "  时限  $(if ($Hours -gt 0) { "$Hours 小时" } else { '不限，吃完为止' })",
    "  日志  $logPath"
)
$banner | ForEach-Object { Write-Host $_ }

if ($DryRun) {
    Write-Host ""
    Write-Host "命令（前 5 项 + 后 14 项；中间那串是 $($parts.Count) 片路径，$($list.Length) 字符）："
    Write-Host ("  {0} {1} <语料片串> {2}" -f $Exe, ($exeArgs[0..3] -join ' '), ($exeArgs[5..($exeArgs.Count - 1)] -join ' '))
    Write-Host ""
    Write-Host ("环境：AEKEEP={0} AESEG={1} AEPIN={2} AEQRESET={3} AEHOLD={4} AEHOLDN={5}" -f `
        $env:AEKEEP, $env:AESEG, $env:AEPIN, $env:AEQRESET, $env:AEHOLD, $env:AEHOLDN)
    return
}

$t0 = Get-Date
$p = Start-Process -FilePath $Exe -ArgumentList $exeArgs -PassThru -WindowStyle Hidden `
    -RedirectStandardOutput $logPath -RedirectStandardError $errPath

$deadline = if ($Hours -gt 0) { $t0.AddHours($Hours) } else { $null }
$killed = $false
while (-not $p.HasExited) {
    Start-Sleep -Seconds 10
    if ($deadline -and (Get-Date) -ge $deadline) {
        $p.Kill()
        $killed = $true
        break
    }
}
$p.WaitForExit()

$dt = ((Get-Date) - $t0).TotalMinutes
$last = Get-Content -LiteralPath $logPath -Encoding utf8 -Tail 12 -ErrorAction SilentlyContinue
Write-Host ""
Write-Host ("收工 $(Get-Date -Format 'HH:mm:ss')  用时 {0:N1} 分钟{1}" -f $dt, $(if ($killed) { '（到点停机）' } else { '（跑完）' }))
Write-Host "最后几行："
$last | ForEach-Object { Write-Host "  $_" }
if (Test-Path -LiteralPath $outState) {
    $f = Get-Item -LiteralPath $outState
    Write-Host ("权重 {0}  {1:N1} MB  {2}" -f $f.Name, ($f.Length / 1MB), $f.LastWriteTime)
}
if ($p.ExitCode -ne 0) { Write-Host "退出码 $($p.ExitCode)，看 $errPath" }
