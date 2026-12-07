# 把 lab-series.json 里列出的 CSV 拼成页面能直接 <script src> 的数据包。
# 数据默认读 build/，产物默认写到 interface/web/lab/act-lab-data.js。
# 加数据只改 lab-series.json，跑一次脚本，页面不动。
param(
  [string]$Data = "",
  [string]$Out = ""
)

$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Split-Path -Parent (Split-Path -Parent $here)
if (-not $Data) { $Data = Join-Path $root 'build' }
if (-not $Out) { $Out = Join-Path $root 'interface\web\lab\data' }

$conf = Get-Content (Join-Path $Data 'lab-series.json') -Raw -Encoding UTF8 | ConvertFrom-Json

$colors = @('#4da3ff', '#ffb454', '#3ddc97', '#c084fc', '#ff6b81', '#4fd1c5', '#f6e05e')
$rows = @()
$i = 0

foreach ($s in $conf.series) {
  $pts = @()
  $splits = @()
  $first = $true
  foreach ($seg in $s.segs) {
    $file = Join-Path $Data $seg[0]
    $off = [int]$seg[1]
    if (-not (Test-Path -LiteralPath $file)) { throw "缺少 $($seg[0])" }
    if (-not $first) { $splits += @{ x = $off } }
    $first = $false
    Get-Content -LiteralPath $file | Select-Object -Skip 1 | ForEach-Object {
      $c = $_ -split ','
      if ($c.Count -lt 4) { return }
      $st = [int]$c[0]
      if ($st -le 0) { return }
      $pts += [ordered]@{
        s  = $st + $off
        tr = [int]$c[1]
        te = [int]$c[2]
        u  = [int]$c[3]
      }
    }
  }
  $pts = $pts | Sort-Object { $_.s }
  $rows += [ordered]@{
    name   = $s.name
    dim    = [int]$s.dim
    color  = $colors[$i % $colors.Count]
    splits = @($splits)
    points = @($pts)
  }
  $i++
}

$payload = [ordered]@{ generated = (Get-Date).ToString('yyyy-MM-dd HH:mm'); series = $rows }
$json = $payload | ConvertTo-Json -Depth 8 -Compress
$dst = Join-Path $Out 'act-lab-data.js'

[IO.File]::WriteAllText($dst, "window.ACT_LAB = $json;`n", [Text.UTF8Encoding]::new($false))

foreach ($s in $rows) { '{0}: {1} 点, 分界 {2}' -f $s.name, $s.points.Count, (($s.splits | ForEach-Object { $_.x }) -join ',') }
'saved: {0}  {1:N0} 字节' -f $dst, (Get-Item $dst).Length
