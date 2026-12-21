# MrHua 本地网关启动：Libertas 后端 + interface/web/mrhua 页面
#
# 用法：
#   .\ops\scripts\serve-mrhua.ps1                # 127.0.0.1:33652（取 config.yaml）
#   .\ops\scripts\serve-mrhua.ps1 -Port 8800     # 换端口
#   .\ops\scripts\serve-mrhua.ps1 -Python D:\venv\Scripts\python.exe
#
# 真正的起点是仓库根的 mrhua.py（macOS 用同一条命令），这个脚本只是给
# PowerShell 用户留一个顺手的入口，参数翻译过去，不另长一套逻辑。

[CmdletBinding()]
param(
    [string]$Python = "D:\venv\Scripts\python.exe",
    [string]$HostName = "127.0.0.1",
    [int]$Port = 33652,
    [string]$DataDir = "",
    [switch]$Open
)

$ErrorActionPreference = "Stop"
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$cli = Join-Path $repoRoot "mrhua.py"

if (-not (Test-Path -LiteralPath $Python)) {
    throw "找不到 Python：$Python（用 -Python 指定解释器）"
}
if (-not (Test-Path -LiteralPath $cli)) {
    throw "找不到启动器：$cli"
}

Write-Host "[serve-mrhua] 仓库根 $repoRoot"
Write-Host "[serve-mrhua] 页面   http://$($HostName):$Port/interface/web/mrhua/"

$env:PYTHONIOENCODING = "utf-8"
$cliArgs = @("-X", "utf8", $cli, "serve", "--host", $HostName, "--port", "$Port")
if ($DataDir) { $cliArgs += @("--data-dir", $DataDir) }
if ($Open) { $cliArgs += "--open" }

Push-Location $repoRoot
try {
    & $Python @cliArgs
}
finally {
    Pop-Location
}
