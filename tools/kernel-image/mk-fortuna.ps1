# 产出 fortuna 镜像：一份 ELF、一份 sha256，文件名带版本与架构。
#
#   .\mk-fortuna.ps1                    0.2.0 / rv32
#   .\mk-fortuna.ps1 -Version 0.2.1     换版本号
#   .\mk-fortuna.ps1 -Run               产完直接丢进 QEMU 跑一遍
#
# 升级一律从上一版镜像往上走：基线默认取 dist 里版本号最大、且不是本次版本
# 的那一份，编完把两版放一起比段表和符号表，新增 / 丢失各列出来，结论写进
# 同名 .inherit.txt。没有基线（首次成版）就照实说没有，不假装继承。
#
# 为什么镜像就是 ELF，不另打包：fortuna 的段跨两个地址区（S-mode 内核在
# 0x80200000，U-mode 代码在 0x81000000），中间 16 MB 是空洞。objcopy 成
# flat binary 会把这 16 MB 一起铺出来，14 MB 的"镜像"没有意义。QEMU 与
# OpenSBI 都能直接吃 ELF，烧录侧按段写才是对的。
#
# 版本号给人看，发行与排查用；状态文件不走这套，它带架构、不带版本。
param(
    [string]$Version = "0.2.0",
    [string]$Arch = "rv32",
    [string]$Distro = "kali-linux",
    [string]$From = "",
    [string]$OutDir = "",
    [switch]$Run,
    [int]$Seconds = 12
)

$ErrorActionPreference = "Stop"

$root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$src = Join-Path $root "src\kernel\fortuna"
# 镜像落在仓库根的 dist：专门给交付物留的一处，/dist/ 已进 .gitignore，
# 路径固定，取镜像不用去猜构建目录长什么样。
$baseDir = Join-Path $root "dist"
$out = if ($OutDir) { Join-Path $root $OutDir } else { $baseDir }
New-Item -ItemType Directory -Force -Path $out | Out-Null

function To-WslPath([string]$p) {
    $drive = $p.Substring(0, 1).ToLower()
    return "/mnt/$drive" + ($p.Substring(2) -replace '\\', '/')
}

$wslSrc = To-WslPath $src
$wslOut = To-WslPath $out
$name = "fortuna-$Version-$Arch"

# ---- 基线：上一版镜像 ----
$prev = $null
if ($From) {
    $prev = (Resolve-Path -LiteralPath $From).Path
} else {
    $cands = @(Get-ChildItem -LiteralPath $baseDir -Filter "fortuna-*-$Arch.elf" -ErrorAction SilentlyContinue |
        Where-Object { $_.Name -ne "$name.elf" } |
        Sort-Object { try { [version](($_.BaseName -split '-')[1]) } catch { [version]"0.0.0" } })
    if ($cands.Count -gt 0) { $prev = $cands[-1].FullName }
}
if ($prev -and -not (Test-Path -LiteralPath $prev)) { throw "基线镜像不存在：$prev" }

# 基线自身有没有被动过：有 .sha256 就对一次。
# 历史上有人写成 x.sha256 也有人写成 x.elf.sha256，两份都看，有一份对上就算对上。
$prevNote = "无基线，首次成版"
$prevSha = ""
if ($prev) {
    $prevFile = Get-Item -LiteralPath $prev
    $calc = (Get-FileHash -LiteralPath $prev -Algorithm SHA256).Hash.ToLower()
    $prevSha = $calc
    $shaFiles = @([IO.Path]::ChangeExtension($prev, ".sha256"), "$prev.sha256") |
        Select-Object -Unique | Where-Object { Test-Path -LiteralPath $_ }
    if ($shaFiles.Count -eq 0) {
        $prevNote = "$($prevFile.Name)  没有 .sha256 记录"
    } else {
        $hit = $null
        $seen = @()
        foreach ($f in $shaFiles) {
            $want = ((Get-Content -LiteralPath $f -Raw) -split '\s+')[0].ToLower()
            $seen += "$([IO.Path]::GetFileName($f))=$($want.Substring(0,12))…"
            if ($want -eq $calc) { $hit = [IO.Path]::GetFileName($f) }
        }
        $prevNote = if ($hit) {
            "$($prevFile.Name)  sha256 与记录一致（$hit）"
        } else {
            "$($prevFile.Name)  sha256 与所有记录都不符（实际 $($calc.Substring(0,12))…，$($seen -join '，')）"
        }
    }
}

$build = "cd '$wslSrc' && make -j4 2>&1 | tail -3; " +
         "cp build/rv32/kernel.elf '$wslOut/$name.elf' && " +
         "cd '$wslOut' && sha256sum '$name.elf' > '$name.sha256' && " +
         "ls -l '$name.elf' && cat '$name.sha256'"
$log = & wsl -d $Distro -e bash -lc $build 2>&1
$log | ForEach-Object { $_ }
$text = $log -join "`n"
if ($text -notmatch "\.elf") { throw "build produced no image" }

# ---- 继承：与上一版比段表、比符号表 ----
$inherit = ""
if ($prev) {
    $cmp = @'
cp '{{PREV}}' /tmp/fortuna-prev.elf
cp '{{NEW}}' /tmp/fortuna-next.elf
sec() { readelf -SW "$1" 2>/dev/null | sed -n 's/^ *\[ *[0-9]*\] \([^ ]*\).*/\1/p' | sort; }
sym() { nm --defined-only "$1" 2>/dev/null | awk '{print $3}' | sort -u; }
sec /tmp/fortuna-prev.elf > /tmp/fp.sec
sec /tmp/fortuna-next.elf > /tmp/fn.sec
sym /tmp/fortuna-prev.elf > /tmp/fp.sym
sym /tmp/fortuna-next.elf > /tmp/fn.sym
echo "SEC_ADD|$(comm -13 /tmp/fp.sec /tmp/fn.sec | tr '\n' ' ')"
echo "SEC_DEL|$(comm -23 /tmp/fp.sec /tmp/fn.sec | tr '\n' ' ')"
echo "SYM_PREV|$(wc -l < /tmp/fp.sym)"
echo "SYM_NEXT|$(wc -l < /tmp/fn.sym)"
echo "SYM_ADD|$(comm -13 /tmp/fp.sym /tmp/fn.sym | wc -l)"
echo "SYM_DEL|$(comm -23 /tmp/fp.sym /tmp/fn.sym | wc -l)"
echo "SYM_ADD_LIST|$(comm -13 /tmp/fp.sym /tmp/fn.sym | head -20 | tr '\n' ' ')"
echo "SYM_DEL_LIST|$(comm -23 /tmp/fp.sym /tmp/fn.sym | head -20 | tr '\n' ' ')"
'@
    $wslPrev = To-WslPath $prev
    $wslNew = To-WslPath (Join-Path $out "$name.elf")
    $cmp = $cmp.Replace('{{PREV}}', $wslPrev).Replace('{{NEW}}', $wslNew)
    $raw = & wsl -d $Distro -e bash -lc $cmp 2>&1
    $map = @{}
    foreach ($line in $raw) {
        $k = "$line"
        $i = $k.IndexOf('|')
        if ($i -gt 0) { $map[$k.Substring(0, $i)] = $k.Substring($i + 1).Trim() }
    }
    $sa = [int]$map['SYM_ADD']
    $sd = [int]$map['SYM_DEL']
    $secAdd = if ($map['SEC_ADD']) { $map['SEC_ADD'] } else { '无' }
    $secDel = if ($map['SEC_DEL']) { $map['SEC_DEL'] } else { '无' }
    $verdict = if ($sd -eq 0) {
        "继承：$($prevNote)，升上来没丢符号"
    } else {
        "继承：$($prevNote)，但有 $sd 个符号消失，先确认是不是有意删"
    }
    $inherit = @(
        "fortuna-$Version-$Arch",
        "基线  $($prevNote)",
        "段    新增 $secAdd / 删除 $secDel",
        "符号  $($map['SYM_PREV']) → $($map['SYM_NEXT'])    新增 $sa    丢失 $sd",
        "结论  $verdict"
    ) -join "`r`n"
    if ($map['SYM_ADD_LIST']) { $inherit += "`r`n新增符号  $($map['SYM_ADD_LIST'])" }
    if ($map['SYM_DEL_LIST']) { $inherit += "`r`n丢失符号  $($map['SYM_DEL_LIST'])" }
} else {
    $inherit = @(
        "fortuna-$Version-$Arch",
        "基线  无（dist 里没有更早的 $Arch 镜像）",
        "结论  没有继承，这一版是从零成的版"
    ) -join "`r`n"
}

$inheritPath = Join-Path $out "$name.inherit.txt"
[System.IO.File]::WriteAllText($inheritPath, $inherit + "`r`n", (New-Object System.Text.UTF8Encoding($false)))
"--- inherit ---"
$inherit

if ($Run) {
    "--- qemu ---"
    $qemuCmd = "cp '$wslOut/$name.elf' /tmp/$name.elf; " +
           "timeout $Seconds qemu-system-riscv32 -machine virt -m 128M -nographic " +
           "-monitor none -bios default -kernel /tmp/$name.elf 2>&1 | " +
           "grep -A 18 'Fortuna S-mode boot'"
    $boot = & wsl -d $Distro -e bash -lc $qemuCmd 2>&1
    $boot | ForEach-Object { $_ }
}
