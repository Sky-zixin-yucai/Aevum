$ErrorActionPreference = 'Stop'

$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..\..\..')).Path
Set-Location -LiteralPath $root

$renode = $env:RENODE_EXE
if ([string]::IsNullOrWhiteSpace($renode)) {
    $renode = 'C:\Program Files\Renode\bin\Renode.exe'
}
if (-not (Test-Path -LiteralPath $renode)) {
    throw "Renode not found: $renode`nSet RENODE_EXE to the Renode.exe path."
}
if (-not (Test-Path -LiteralPath 'src\kernel\fortuna\build\rv32-renode\kernel.elf') -or
    -not (Test-Path -LiteralPath 'src\kernel\fortuna\build\rv32-renode\fortuna-mmode.bin')) {
    throw "Renode image missing. Build first:`n  wsl -e bash -lc `"cd /mnt/d/Aevum/src/kernel/fortuna && make renode`""
}

& $renode 'src\kernel\fortuna\arch\riscv\renode\fortuna-renode.resc'
