param(
    [Parameter(ValueFromRemainingArguments = $true)]
    [string[]]$MakeArgs
)

$ErrorActionPreference = 'Stop'

$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path
$drive = $repo.Substring(0, 1).ToLowerInvariant()
$rest = $repo.Substring(2).Replace('\', '/')
$wslRepo = "/mnt/$drive$rest/src/kernel/fortuna-tiny"

if ($MakeArgs.Count -eq 0) {
    $MakeArgs = @('all')
}

if ($MakeArgs[0] -eq 'image') {
    wsl -e bash -lc "cd '$wslRepo' && make all"
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    & (Join-Path $PSScriptRoot 'make-image.ps1')
    exit $LASTEXITCODE
}

wsl -e bash -lc "cd '$wslRepo' && make $($MakeArgs -join ' ')"
