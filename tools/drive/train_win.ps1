# 开一个独立的命令行窗口跑离线训练（GPU），关掉窗口就停。
#
#   .\tools\drive\train_win.ps1                      用默认：训练 build\joint.state
#   .\tools\drive\train_win.ps1 -Minutes 60           只跑一小时
#   .\tools\drive\train_win.ps1 -Model X.state -State X.state
#
# 训练件和浏览器读的是同一份：先确认浏览器那边 --state 指的就是这里的 -Model，
# 否则训一份、看另一份，等于看个寂寞。
#
# 参数按 16 GB 卡调小过：一个训练块在卡上占 132 MB（状态 1.3 MB + 梯度 131 MB），
# 块数 × 132 MB 就是显存账。16 块 ≈ 2.1 GB，64 块 ≈ 8.5 GB——后者在这台机器
# （卡上常驻已有 4 GB）会顶到边，别当 16 GB 全空着用。
param(
    [string]$Model = 'dist\live\joint.state',    # 训练目标件，必须与浏览器 --state 同一份
    [string]$Corpus = 'dist\corpus\v50257\*.u16',
    [string]$Exclude = '',                        # 按文件名排除的小片，逗号分隔
    [string]$Holdout = '',                        # 留出片：不参与训练，只用来量泛化
    [string]$Exe = 'build\train12m.exe',
    [int]$Batch = 1024,
    [int]$Nblk = 8,
    [int]$Spk = 14,
    [double]$Eta = 0,                             # 定值步长（实验用），0 = 由段 5 那份记录自己调
    [int]$SegSamples = 400000,                    # 约一分钟一段：进度、存档、评测都看得见
    [long]$EvalSample = 1000000,                  # 每段留出读多少词元（约 8 MB，够看趋势不占预算）
    [int]$EvalN = 512,                            # 留出读多少窗
    [int]$Minutes = 240,
    [string]$OutDir = 'dist\live\run',
    [switch]$FullPass,                             # 一片读完再换下一片，不回绕
    [switch]$CheckOnly                             # 只看路径与参数，不开窗口
)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
Set-Location $root

function Abs([string]$p) {
    if ([System.IO.Path]::IsPathRooted($p)) { return $p }
    return (Join-Path $root $p)
}

$modelPath = Abs $Model
$exePath = Abs $Exe
$corpusPath = Abs $Corpus
$outPath = Abs $OutDir

foreach ($p in @($modelPath, $exePath)) {
    if (-not (Test-Path -LiteralPath $p)) { throw "找不到 $p" }
}
$files = @(Get-ChildItem -Path $corpusPath -File -ErrorAction SilentlyContinue | Sort-Object Name)
if ($files.Count -eq 0) { throw "语料没对上：$corpusPath" }

"训练目标件 : $modelPath  ($([math]::Round((Get-Item -LiteralPath $modelPath).Length / 1MB, 1)) MB)"
"语料       : $($files.Count) 片，首片 $($files[0].Name)"
"显存预算   : $Nblk 块 × 132 MB ≈ $([math]::Round($Nblk * 132 / 1024, 1)) GB"
"批量/稀疏  : Batch $Batch，每行走 $Spk 个通道"
"段长/时长  : 每段 $SegSamples 样本，总预算 $Minutes 分钟$(if ($FullPass) { '，整片读完再换片' } else { '' })"
"日志与存档 : $outPath"

if ($CheckOnly) { return }

$ps = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
if (-not (Test-Path $ps)) { $ps = 'powershell.exe' }

# 训练脚本自己一行行打 SEG/评测，窗口别设成 -NoExit 之外的静默。
$cmd = "& '$root\tools\drive\train_long.ps1' " +
       "-Model '$modelPath' -Corpus '$corpusPath' -Exe '$exePath' -State '$modelPath' " +
       "-OutDir '$outPath' -Batch $Batch -Nblk $Nblk -Spk $Spk " +
       "-SegSamples $SegSamples -Minutes $Minutes -WriteBack" +
       " -EvalSample $EvalSample -EvalN $EvalN" +
       $(if ($Exclude) { " -Exclude '$Exclude'" } else { "" }) +
       $(if ($Holdout) { " -Holdout '$(Abs $Holdout)'" } else { "" }) +
       $(if ($Eta -gt 0) { " -Eta $Eta" } else { "" }) +
       $(if ($FullPass) { " -FullPass" } else { "" })

$winTitle = "Aevum 离线训练 - $(Split-Path -Leaf $modelPath)"
Start-Process -FilePath $ps -WorkingDirectory $root -ArgumentList @(
    '-NoExit', '-NoLogo', '-ExecutionPolicy', 'Bypass',
    '-Command', "`$Host.UI.RawUI.WindowTitle = '$winTitle'; $cmd"
) | Out-Null

"已开窗口：$winTitle"
