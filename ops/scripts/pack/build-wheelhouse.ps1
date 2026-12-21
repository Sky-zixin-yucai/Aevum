# 把锁定的依赖下成一堆 wheel，放进 wheelhouse，随包分发。
#
#   打包机：  pwsh -File ops/scripts/pack/build-wheelhouse.ps1
#   目标机：  pwsh -File ops/scripts/pack/bootstrap.ps1 -Wheelhouse <同上目录>
#
# 默认跳过 torch / transformers / bitsandbytes 这类几个 GB 的东西——它们是
# 「扩展依赖」，由开发者工具自己下载到自己的环境里，不占分发体积。
# 安全工具（impacket 等）同样不打包：它们的 wheel 会往 Scripts\ 摊一堆名字
# 本身就是攻击工具的脚本，既会招杀毒拦截，也会把整份包拖进可疑名单；
# 由「工具安装」窗口按需装。真要把它们也塞进 wheelhouse，加 -IncludeHeavy。
#
# 为什么不是 pip freeze：freeze 会把 venv 里 240 个包全打包，其中大半是
# 构建工具链和别的项目的残留。清单只认 requirements-lock.txt（扫描生成）。

[CmdletBinding()]
param(
    [string]$Python = 'D:\venv\Scripts\python.exe',
    [string]$OutDir = '',
    [string]$LockFile = '',
    [string]$Skip = 'torch,transformers,bitsandbytes,llama_cpp_python,impacket',
    [switch]$IncludeHeavy,
    [switch]$AllowSdist
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path (Split-Path (Split-Path $PSScriptRoot -Parent) -Parent) -Parent
if (-not $LockFile) { $LockFile = Join-Path $repo 'requirements-lock.txt' }
if (-not (Test-Path -LiteralPath $LockFile)) { throw "找不到依赖清单：$LockFile（先跑 ops/scripts/pack/gen_requirements.py --write）" }
if (-not (Test-Path -LiteralPath $Python)) { throw "找不到 Python：$Python" }

if (-not $OutDir) {
    # 数据根优先级跟运行时一致：pack.json 的 data.dir 最先，其次环境变量，最后包内。
    # 顺序反了会被父进程残留的旧 LIBERTAS_DATA_DIR 带到已经废弃的目录里去。
    $dataRoot = ''
    $packJson = Join-Path $repo 'pack.json'
    if (Test-Path -LiteralPath $packJson) {
        $pack = Get-Content -LiteralPath $packJson -Raw -Encoding UTF8 | ConvertFrom-Json
        if ($pack.data -and $pack.data.mode -eq 'external' -and $pack.data.dir) { $dataRoot = $pack.data.dir }
    }
    if (-not $dataRoot) { $dataRoot = $env:LIBERTAS_DATA_DIR }
    if (-not $dataRoot) { $dataRoot = Join-Path $repo 'pack-data' }
    $OutDir = Join-Path $dataRoot 'Pack\wheelhouse'
}

New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

# torch 的 wheel 名是 torch-…，版本带 +cu128，按行首包名过滤即可
$skipSet = @{}
if (-not $IncludeHeavy) {
    foreach ($s in ($Skip -split ',')) {
        $t = $s.Trim().ToLower()
        if ($t) { $skipSet[$t] = $true }
    }
}

$kept = New-Object System.Collections.Generic.List[string]
$skipped = New-Object System.Collections.Generic.List[string]
foreach ($line in (Get-Content -LiteralPath $LockFile -Encoding UTF8)) {
    $raw = $line.Trim()
    if (-not $raw -or $raw.StartsWith('#')) { continue }
    $name = ($raw -split '[=<>!\[]')[0].Trim().ToLower()
    if ($skipSet.ContainsKey($name)) { $skipped.Add($raw); continue }
    $kept.Add($raw)
}

$tmp = Join-Path ([System.IO.Path]::GetTempPath()) ("wheelhouse-{0}.txt" -f ([guid]::NewGuid().ToString('N').Substring(0, 8)))
Set-Content -LiteralPath $tmp -Value ($kept -join "`n") -Encoding UTF8

Write-Host "清单：$LockFile"
Write-Host "目标：$OutDir"
Write-Host ("要下 {0} 个，跳过 {1} 个（大件）" -f $kept.Count, $skipped.Count)
if ($skipped.Count) { $skipped | ForEach-Object { Write-Host "  跳过 $_" } }

$pipArgs = @('-m', 'pip', 'download', '-r', $tmp, '-d', $OutDir, '--disable-pip-version-check', '--progress-bar', 'off')
if (-not $AllowSdist) { $pipArgs += '--prefer-binary' }
Write-Host ("执行：{0} {1}" -f $Python, ($pipArgs -join ' '))

$sw = [System.Diagnostics.Stopwatch]::StartNew()
& $Python @pipArgs
$code = $LASTEXITCODE
$sw.Stop()
Remove-Item -LiteralPath $tmp -Force -ErrorAction SilentlyContinue

if ($code -ne 0) {
    throw "pip download 失败（退出码 $code）。常见原因：某个包只有 sdist（加 -AllowSdist）、或网络/镜像不通。"
}

$files = Get-ChildItem -LiteralPath $OutDir -File | Sort-Object Name
$totalMB = [math]::Round((($files | Measure-Object Length -Sum).Sum / 1MB), 1)
Write-Host ("下载完成：{0} 个文件 / {1} MB / {2} 秒" -f $files.Count, $totalMB, [math]::Round($sw.Elapsed.TotalSeconds, 1))

# 源码包（.tar.gz）对目标机是负担：装它要现场编译、还要能下构建依赖。
# 在打包机上就地转成 wheel——这里啥工具链都有；转成功了就把源码包删掉。
$sdists = @(Get-ChildItem -LiteralPath $OutDir -File -Filter '*.tar.gz')
foreach ($s in $sdists) {
    Write-Host ("转 wheel：{0}" -f $s.Name)
    & $Python -m pip wheel --no-deps -w $OutDir $s.FullName --disable-pip-version-check --progress-bar off
    if ($LASTEXITCODE -eq 0) {
        Remove-Item -LiteralPath $s.FullName -Force
        Write-Host ("  已转好并删掉源码包：{0}" -f $s.Name)
    } else {
        Write-Warning ("  转 wheel 失败，源码包留着：{0}（目标机装它需要编译工具链）" -f $s.Name)
    }
}

$files = Get-ChildItem -LiteralPath $OutDir -File | Sort-Object Name
$totalMB = [math]::Round((($files | Measure-Object Length -Sum).Sum / 1MB), 1)
Write-Host ("完成：{0} 个文件 / {1} MB" -f $files.Count, $totalMB)
$files | Sort-Object Length -Descending | Select-Object -First 8 |
    ForEach-Object { Write-Host ("  {0,-46} {1,7} MB" -f $_.Name, [math]::Round($_.Length / 1MB, 2)) }
Write-Host "下一步：把 $OutDir 整个目录随包分发，目标机跑 ops/scripts/pack/bootstrap.ps1 -Wheelhouse <该目录>"
