param(
  [int]$SerialPort = $(if ($env:AEVUM_SERIAL_PORT) { [int]$env:AEVUM_SERIAL_PORT } else { 5555 }),
  [int]$UdpPort = $(if ($env:AEVUM_UDP_PORT) { [int]$env:AEVUM_UDP_PORT } else { 5556 }),
  [switch]$Check
)

# Fortuna App 只在 WSL/Linux 里跑 QEMU；这个脚本把端口转给 WSL。
$ErrorActionPreference = "Stop"
$repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$kernel = Join-Path $repo "src\kernel\fortuna\build\rv32\kernel.elf"
$script = Join-Path $repo "ops\scripts\kernel\run-qemu-app.sh"

if (-not (Test-Path $kernel)) {
  throw "kernel.elf not found: $kernel. Build first: cd src/kernel/fortuna; make all"
}
if (-not (Test-Path $script)) { throw "launcher not found: $script" }

$wslRepo = (& wsl wslpath -a ($repo -replace '\\', '/')).Trim()
if ($LASTEXITCODE -ne 0 -or -not $wslRepo) { throw "wsl wslpath failed for $repo" }

if ($Check) {
  Write-Output "kernel: $kernel"
  Write-Output "wsl:    $wslRepo"
  Write-Output "serial: tcp:127.0.0.1:$SerialPort"
  Write-Output "udp:    udp:127.0.0.1:$UdpPort -> guest 10.0.2.15:5556"
  exit 0
}

& wsl -e bash -lc "cd '$wslRepo' && AEVUM_SERIAL_PORT=$SerialPort AEVUM_UDP_PORT=$UdpPort exec ./ops/scripts/kernel/run-qemu-app.sh"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
