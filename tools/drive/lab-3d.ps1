# 把 fit_real --dump 出的 JSON 打包成页面能直接 <script src> 的数据包。
# 数据默认读 build/<key>.json，产物默认写到 interface/web/lab/act-lab-3d.js。
# 加一套维度：在 $items 里加一行，跑一次脚本，页面不动。
param(
  [string]$Data = "",
  [string]$Out = ""
)

$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Split-Path -Parent (Split-Path -Parent $here)
if (-not $Data) { $Data = Join-Path $root 'build' }
if (-not $Out) { $Out = Join-Path $root 'interface\web\lab\data' }

$items = @(
  @{ key = 'v17';  file = 'v17.json';  label = '17 维' }
  @{ key = 'v256'; file = 'v256.json'; label = '256 维' }
)

$parts = @()
foreach ($it in $items) {
  $p = Join-Path $Data $it.file
  if (-not (Test-Path -LiteralPath $p)) { Write-Warning "缺少 $($it.file)"; continue }
  $raw = [IO.File]::ReadAllText($p, [Text.UTF8Encoding]::new($false)).Trim()
  if (-not $raw.StartsWith('{')) { throw "$($it.file) 不是 JSON 对象" }
  # 原样嵌入：dump 出来就是合法对象字面量，省一次序列化
  $raw = $raw.Insert(1, "`"label`":`"$($it.label)`",")
  $parts += "`"$($it.key)`":$raw"
  $j = $raw | ConvertFrom-Json
  '{0} ({1}): {2} 维, {3} 时刻, {4} 步' -f $it.key, $it.label, $j.dim, $j.samples.Count, $j.steps
}

$dst = Join-Path $Out 'act-lab-3d.js'
$text = 'window.ACT3D={datasets:{' + ($parts -join ',') + '}};' + "`n"
[IO.File]::WriteAllText($dst, $text, [Text.UTF8Encoding]::new($false))
'saved: {0}  {1:N0} 字节' -f $dst, (Get-Item $dst).Length
