param(
    [Parameter(Mandatory = $true)]
    [string]$Port,
    [int]$Baud = 115200,
    [switch]$SkipBuild
)

$ErrorActionPreference = 'Stop'

$tiny = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$image = Join-Path $tiny 'build\fortuna-tiny-image.bin'

if (-not $SkipBuild) {
    & (Join-Path $PSScriptRoot 'build.ps1') all
}

& (Join-Path $PSScriptRoot 'make-image.ps1')

if (-not (Test-Path -LiteralPath $image)) {
    throw "missing $image"
}

$image = [IO.Path]::GetFullPath($image)
$image = $image -replace '\\', '/'

Write-Host "flashing $image at 0x0 on $Port ..."
python -m esptool --chip esp32c3 --port $Port --baud $Baud `
    --before default-reset --after hard-reset `
    write-flash 0x0 $image

if ($LASTEXITCODE -ne 0) {
    throw "flash failed; check the COM port, CH343/CH340 driver, and BOOT strap"
}

Write-Host "done. Open $Port at 115200 8N1; expect the banner and LED heartbeat."
