# 重启森林页面背后那套服务：停进程、拉起 server + driver、把权重接回上一次。
#
#   .\restart.ps1            只重启，不重编
#   .\restart.ps1 -Build     改了 driver.c 之后：重编再重启
#   .\restart.ps1 -NoBracket 摘掉矫正夹子（倒车恢复满量程），默认是戴着的
#   .\restart.ps1 -Act 0.5   动作头接管一半（0 全听 skill，1 全听动作头）
#
# 训练对象由 -State 指；不传就从 models 下自动取唯一那份主件。不写死任何名字：
# 模型换了，训练对象跟着换，路径只是入口。
param(
    [switch]$Build,
    [switch]$NoBracket,
    [double]$Act = 0,
    [int]$Port = 8091,
    [string]$State = ""
)

$ErrorActionPreference = "Stop"
$root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
Set-Location $root

$sources = @()   # 已迁到 tools\build.ps1 的 $kernelSources，这里留空只为兼容旧调用

# 先把训练对象定下来，再动进程和编译器：形状是从主件头里读出来的，
# 顺序反了就只能编一个猜的形状。
if (-not $State) {
    $cand = @(Get-ChildItem -Path "models" -Filter "*.state" -Recurse -File -ErrorAction SilentlyContinue)
    if ($cand.Count -eq 1) {
        $State = $cand[0].FullName
        "训练对象（models 下唯一主件，自动取）：$State"
    } elseif ($cand.Count -eq 0) {
        throw "models 下没有主件（*.state）；用 -State 指一份"
    } else {
        throw "models 下有 $($cand.Count) 份主件，用 -State 指定哪一份：`n" +
              (($cand | ForEach-Object { "  " + $_.FullName }) -join "`n")
    }
}

$state = $State
if (-not (Test-Path $state)) {
    throw "训练对象不存在：$state（模型换了就传 -State，脚本不再替你退回旧权重）"
}

# 主件的形状就在头里：BPRT 的 emb 在偏移 28，768 是 gpt2 档。不传形状编出来
# 是 legacy（256 宽），坐到 768 的主件上第一件事就是 grad size 不符、退出 1。
function Get-ShapeOf([string]$p) {
    $fs = [System.IO.File]::OpenRead($p)
    try {
        $b = New-Object byte[] 96
        $n = $fs.Read($b, 0, 96)
    } finally { $fs.Close() }
    if ($n -ge 40 -and [BitConverter]::ToUInt32($b, 0) -eq 0x42505254) {
        switch ([BitConverter]::ToUInt32($b, 28)) {
            768 { return 'gpt2' }
            256 { return 'std' }
            128 { return 'tiny' }
        }
    }
    return ''
}

# 编译清单不写在这里：统一由 tools\build.ps1 管，这里只管重不重编。
# 顺序不能反：driver 在跑时它的 exe 被占用，链接会以 ld 退出码 1 失败。
# 所以先停进程，再编，再拉起。
Get-Process driver -ErrorAction SilentlyContinue | Stop-Process -Force
Get-Process node -ErrorAction SilentlyContinue | ForEach-Object {
    $cmd = (Get-CimInstance Win32_Process -Filter "ProcessId=$($_.Id)" -ErrorAction SilentlyContinue).CommandLine
    if ($cmd -and $cmd -like "*tools\drive\server.js*") { Stop-Process -Id $_.Id -Force }
}
if ($Build) {
    Start-Sleep -Milliseconds 600
    $shape = Get-ShapeOf $state
    $bp = @{ What = 'driver' }
    if ($shape) { $bp['Shape'] = $shape; "按主件头的形状编：$shape" }
    & (Join-Path $root "tools\build.ps1") @bp
    if ($LASTEXITCODE -ne 0) { throw "build.ps1 编核失败，退出码 $LASTEXITCODE" }
}

# 停掉之后稍等一下，让端口和 exe 句柄都松手。
Start-Sleep -Milliseconds 800

# build.ps1 直接写 build\driver.exe，这里不再拷第二份名字。
if (-not (Test-Path (Split-Path $state -Parent))) { New-Item -ItemType Directory -Force -Path (Split-Path $state -Parent) | Out-Null }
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

