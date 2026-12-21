# MrHua 本地网关启动：Libertas 后端 + interface/web/mrhua 页面
#
# 用法：
#   .\ops\scripts\serve-mrhua.ps1                # 127.0.0.1:33652（取 config.yaml）
#   .\ops\scripts\serve-mrhua.ps1 -Port 8800     # 换端口
#   .\ops\scripts\serve-mrhua.ps1 -Python D:\venv\Scripts\python.exe

[CmdletBinding()]
param(
    [string]$Python = "D:\venv\Scripts\python.exe",
    [string]$HostName = "127.0.0.1",
    [int]$Port = 33652
)

$ErrorActionPreference = "Stop"
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$archRoot = Join-Path $repoRoot "src\architecture"

if (-not (Test-Path -LiteralPath $Python)) {
    throw "找不到 Python：$Python（用 -Python 指定解释器）"
}
if (-not (Test-Path -LiteralPath (Join-Path $archRoot "libertas"))) {
    throw "找不到 libertas 包：$archRoot"
}

Write-Host "[serve-mrhua] 仓库根 $repoRoot"
Write-Host "[serve-mrhua] 页面   http://$($HostName):$Port/interface/web/mrhua/"

$env:PYTHONIOENCODING = "utf-8"
Push-Location $archRoot
try {
    & $Python -X utf8 -m libertas.network.http_service --host $HostName --port $Port
}
finally {
    Pop-Location
}
