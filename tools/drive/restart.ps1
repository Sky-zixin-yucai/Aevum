# 重启森林页面背后那套服务：停进程、拉起 server + driver、把权重接回上一次。
#
#   .\restart.ps1            只重启，不重编
#   .\restart.ps1 -Build     改了 driver.c 之后：重编再重启
#   .\restart.ps1 -NoBracket 摘掉矫正夹子（倒车恢复满量程），默认是戴着的
#   .\restart.ps1 -Act 0.5   动作头接管一半（0 全听 skill，1 全听动作头）
#
# 权重固定指 dist\weights\forest.state，换二进制也指同一个文件，行为接着走。
param(
    [switch]$Build,
    [switch]$NoBracket,
    [double]$Act = 0,
    [int]$Port = 8091
)

$ErrorActionPreference = "Stop"
$root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
Set-Location $root

$sources = @(
    "tools/drive/driver.c"
    "src/kernel/common/memoria/ring.c"
    "src/kernel/common/memoria/read_body.c"
    "src/kernel/common/memoria/write_habit.c"
    "src/kernel/common/memoria/read_health.c"
    "src/kernel/common/memoria/read_lex.c"
    "src/kernel/common/memoria/project_math.c"
    "src/kernel/common/memoria/score_mood.c"
    "src/kernel/common/memoria/score_predict.c"
    "src/kernel/common/memoria/read_tick.c"
    "src/kernel/common/memoria/ring_core.c"
    "src/kernel/common/memoria/cap_ring.c"
    "src/kernel/common/memoria/diff_result.c"
    "src/kernel/common/memoria/write_hub.c"
    "src/kernel/common/memoria/apply_act.c"
    "src/kernel/common/memoria/pick_safe.c"
    "src/kernel/common/memoria/pick_goal.c"
    "src/kernel/common/voice/voice.c"
)

if ($Build) {
    & "C:\msys64\ucrt64\bin\gcc.exe" -O2 -std=c99 -Wall `
        -Isrc/kernel/common/memoria -Isrc/kernel/common/skill `
        @sources -lm -lws2_32 -o build\driver-forest.exe
    if ($LASTEXITCODE -ne 0) { throw "gcc failed with $LASTEXITCODE" }
    "built build\driver-forest.exe"
}

# 先把旧进程停掉：不占着 build\driver.exe，才换得动文件。
Get-Process node, driver -ErrorAction SilentlyContinue | Stop-Process -Force
Start-Sleep -Milliseconds 800

if ($Build) {
    Copy-Item build\driver-forest.exe build\driver.exe -Force
    "copied to build\driver.exe"
}

$state = "dist\weights\forest.state"
if (-not (Test-Path $state)) { New-Item -ItemType Directory -Force -Path "dist\weights" | Out-Null }
$serverArgs = @("tools\drive\server.js", "$Port", "--driver", "--state", $state)
if ($NoBracket) { $serverArgs += "--no-bracket" }
if ($Act -gt 0) { $serverArgs += @("--act", "$Act") }
Start-Process node `
    -ArgumentList $serverArgs `
    -RedirectStandardOutput build\srv.log -RedirectStandardError build\srv.err -WindowStyle Hidden

Start-Sleep -Seconds 3
$lines = Select-String -Path build\srv.err -Pattern "restored|units|forest:|bracket:|not there" -ErrorAction SilentlyContinue
if ($lines) { $lines | ForEach-Object { $_.Line } } else { "no driver log yet, check build\srv.err" }
"http://127.0.0.1:$Port/forest.html"
