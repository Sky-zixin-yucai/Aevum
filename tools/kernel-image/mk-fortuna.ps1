# 产出 fortuna 镜像：一份 ELF、一份 sha256，文件名带版本与架构。
#
#   .\mk-fortuna.ps1                    0.2.0 / rv32
#   .\mk-fortuna.ps1 -Version 0.2.1     换版本号
#   .\mk-fortuna.ps1 -Run               产完直接丢进 QEMU 跑一遍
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
    [switch]$Run,
    [int]$Seconds = 12
)

$ErrorActionPreference = "Stop"

$root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$src = Join-Path $root "src\kernel\fortuna"
# 镜像落在仓库根的 dist：专门给交付物留的一处，/dist/ 已进 .gitignore，
# 路径固定，取镜像不用去猜构建目录长什么样。
$out = Join-Path $root "dist"
New-Item -ItemType Directory -Force -Path $out | Out-Null

function To-WslPath([string]$p) {
    $drive = $p.Substring(0, 1).ToLower()
    return "/mnt/$drive" + ($p.Substring(2) -replace '\\', '/')
}

$wslSrc = To-WslPath $src
$wslOut = To-WslPath $out
$name = "fortuna-$Version-$Arch"

$build = "cd '$wslSrc' && make -j4 2>&1 | tail -3; " +
         "cp build/rv32/kernel.elf '$wslOut/$name.elf' && " +
         "cd '$wslOut' && sha256sum '$name.elf' > '$name.sha256' && " +
         "ls -l '$name.elf' && cat '$name.sha256'"
$log = & wsl -d $Distro -e bash -lc $build 2>&1
$log | ForEach-Object { $_ }
$text = $log -join "`n"
if ($text -notmatch "\.elf") { throw "build produced no image" }

if ($Run) {
    "--- qemu ---"
    $qemuCmd = "cp '$wslOut/$name.elf' /tmp/$name.elf; " +
           "timeout $Seconds qemu-system-riscv32 -machine virt -m 128M -nographic " +
           "-monitor none -bios default -kernel /tmp/$name.elf 2>&1 | " +
           "grep -A 18 'Fortuna S-mode boot'"
    $boot = & wsl -d $Distro -e bash -lc $qemuCmd 2>&1
    $boot | ForEach-Object { $_ }
}
