param(
    [string]$Output = ""
)

$ErrorActionPreference = 'Stop'

$tiny = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$elf = Join-Path $tiny 'build\fortuna-tiny.elf'

if (-not $Output) {
    $Output = Join-Path $tiny 'build\fortuna-tiny-image.bin'
}

if (-not (Test-Path -LiteralPath $elf)) {
    throw "missing $elf; run tools\build.ps1 all first"
}

$elf = [IO.Path]::GetFullPath($elf)
$image = [IO.Path]::GetFullPath($Output)

python -m esptool version *> $null
if ($LASTEXITCODE -ne 0) {
    throw "esptool not installed; run: python -m pip install esptool"
}

python -m esptool --chip esp32c3 elf2image `
    --flash-mode dio --flash-freq 80m --flash-size 4MB `
    -o ($image -replace '\\', '/') ($elf -replace '\\', '/')

if ($LASTEXITCODE -ne 0) {
    throw "elf2image failed"
}

Write-Host "image: $image"
python -m esptool image-info ($image -replace '\\', '/')
