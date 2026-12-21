# 离线装依赖：只从 wheelhouse 装，不联网、不动别人的全局环境。
#
#   pwsh -File ops/scripts/pack/bootstrap.ps1 -Wheelhouse D:\LibertasData\Pack\wheelhouse
#
# 目标解释器默认是 D:\venv。想装进新环境就先建一个再指过来：
#   python -m venv D:\venv-aevum
#   pwsh -File ops/scripts/pack/bootstrap.ps1 -Python D:\venv-aevum\Scripts\python.exe -Wheelhouse ...
#
# 为什么强调 -NoIndex：默认 pip 会先去 PyPI 找，找不到再退离线包；那等于
# "离线"只是碰巧。这里明确 --no-index，缺包就当场报，不偷偷上网。

[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$Wheelhouse,
    [string]$Python = 'D:\venv\Scripts\python.exe',
    [string]$LockFile = '',
    [switch]$DryRun
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path (Split-Path (Split-Path $PSScriptRoot -Parent) -Parent) -Parent
if (-not $LockFile) { $LockFile = Join-Path $repo 'requirements-lock.txt' }

if (-not (Test-Path -LiteralPath $Wheelhouse)) { throw "找不到 wheelhouse 目录：$Wheelhouse" }
if (-not (Test-Path -LiteralPath $LockFile)) { throw "找不到依赖清单：$LockFile" }
if (-not (Test-Path -LiteralPath $Python)) { throw "找不到 Python：$Python" }

$files = @(Get-ChildItem -LiteralPath $Wheelhouse -File)
if ($files.Count -eq 0) { throw "wheelhouse 是空的：$Wheelhouse" }
$mb = [math]::Round((($files | Measure-Object Length -Sum).Sum / 1MB), 1)
Write-Host ("wheelhouse：{0} 个文件 / {1} MB" -f $files.Count, $mb)
Write-Host ("解释器：{0}" -f (& $Python -c "import sys;print(sys.executable)"))

$pipArgs = @('-m', 'pip', 'install', '--no-index', '--find-links', $Wheelhouse,
             '-r', $LockFile, '--disable-pip-version-check')
if ($DryRun) { $pipArgs += '--dry-run' }
Write-Host ("执行：{0} {1}" -f $Python, ($pipArgs -join ' '))

& $Python @pipArgs
if ($LASTEXITCODE -ne 0 -and -not $DryRun) {
    # 干净的 Windows 上第一次装 impacket 常会死在 Scripts\GetNPUsers.py：
    # 实时防护正扫这个文件名（Kerberoasting 工具样板），写进去的瞬间被拦，
    # 报 OSError [Errno 22]。同一份 wheel 再装一次就过。所以只重试一次，
    # 并且把原因打出来，不假装第一次就成功。
    Write-Host "第一次安装失败（退出码 $LASTEXITCODE）。若是 Errno 22 卡在 Scripts\*.py，那是杀毒软件在扫；3 秒后重试一次。"
    Start-Sleep -Seconds 3
    & $Python @pipArgs
}

if ($LASTEXITCODE -ne 0) {
    throw "离线安装失败（退出码 $LASTEXITCODE）。重试后仍失败：先看上面是不是卡在某个 Scripts\*.py（杀毒拦截，把项目目录加白名单），否则多半是 wheelhouse 里缺包，回打包机重跑 build-wheelhouse.ps1。"
}

Write-Host "完成。启动：& $Python -X utf8 -m libertas.network.http_service --port 33652（工作目录 src\architecture）"
