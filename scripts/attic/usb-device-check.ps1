<#
.SYNOPSIS
    检查 Windows 对 USB 设备的枚举能力，并对比插拔前后的 PnP 设备变化。

.DESCRIPTION
    只读诊断脚本。默认流程：
      1. 先拔掉目标设备，按 Enter 记录基线；
      2. 插上目标设备，按 Enter 记录插入后状态；
      3. 对比新增/移除设备，检查未知设备、端口、Hub 复位和驱动库；
      4. 在脚本目录生成一份 txt 报告。

    如果只想看当前状态，不插拔，使用 -BaselineOnly。

.PARAMETER BaselineOnly
    只记录当前状态，不进入插拔对比流程。

.PARAMETER NoPause
    结束后不等待按键，适合自动化调用。

.PARAMETER ReportPath
    指定报告路径。默认写在脚本所在目录。
#>

[CmdletBinding()]
param(
    [switch]$BaselineOnly,
    [switch]$NoPause,
    [string]$ReportPath
)

$ErrorActionPreference = 'Continue'
$script:ReportLines = New-Object System.Collections.Generic.List[string]

function Add-Line {
    param([string]$Text = '')
    $script:ReportLines.Add($Text) | Out-Null
    Write-Host $Text
}

function Add-Section {
    param([string]$Title)
    Add-Line ''
    Add-Line ('=' * 78)
    Add-Line $Title
    Add-Line ('=' * 78)
}

function Get-PnpSnapshot {
    Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue |
        Select-Object InstanceId, Class, FriendlyName, Status, Problem
}

function Get-VidPid {
    param([string]$InstanceId)
    if ($InstanceId -match 'VID_([0-9A-Fa-f]{4})&PID_([0-9A-Fa-f]{4})') {
        return @{
            Vid = $Matches[1].ToUpperInvariant()
            Pid = $Matches[2].ToUpperInvariant()
        }
    }
    return $null
}

function Get-VendorName {
    param([string]$Vid)
    switch ($Vid) {
        '1A86' { return 'WCH/沁恒（CH340/CH341/CH343/CH9102 等）' }
        '303A' { return 'Espressif（ESP32-C3 USB-Serial-JTAG）' }
        '10C4' { return 'Silicon Labs（CP210x）' }
        '0403' { return 'FTDI' }
        '067B' { return 'Prolific（PL2303）' }
        '2341' { return 'Arduino' }
        '14CD' { return 'Super Top（常见 USB Hub 芯片）' }
        default { return '' }
    }
}

function Format-DeviceLine {
    param($Device)
    $vidpid = Get-VidPid $Device.InstanceId
    $vendor = ''
    if ($null -ne $vidpid) {
        $vendor = Get-VendorName $vidpid.Vid
    }
    $status = if ($Device.Status) { $Device.Status } else { 'Unknown' }
    $problem = if ($Device.Problem) { $Device.Problem } else { '' }
    $class = if ($Device.Class) { $Device.Class } else { 'Unknown' }
    $name = if ($Device.FriendlyName) { $Device.FriendlyName } else { '(无名称)' }
    $suffix = ''
    if ($vendor) { $suffix += " | 厂商=$vendor" }
    if ($vidpid) { $suffix += " | VID=$($vidpid.Vid) PID=$($vidpid.Pid)" }
    if ($problem -and $problem -ne 'CM_PROB_NONE') { $suffix += " | Problem=$problem" }
    return "[$class] $name | Status=$status$suffix`n    $($Device.InstanceId)"
}

function Show-DeviceList {
    param([object[]]$Devices, [string]$EmptyText = '(无)')
    if ($null -eq $Devices -or $Devices.Count -eq 0) {
        Add-Line $EmptyText
        return
    }
    foreach ($d in $Devices) {
        Add-Line (Format-DeviceLine $d)
    }
}

function Test-DeviceInstallPolicy {
    $systemPolicy = 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Policies\System'
    $restrictions = 'HKLM:\SOFTWARE\Policies\Microsoft\Windows\DeviceInstall\Restrictions'
    $denyIds = Join-Path $restrictions 'DenyDeviceIDs'

    $disable = $null
    if (Test-Path $systemPolicy) {
        $item = Get-ItemProperty -Path $systemPolicy -Name DeviceInstallDisable -ErrorAction SilentlyContinue
        if ($null -ne $item) { $disable = $item.DeviceInstallDisable }
    }

    if ($null -eq $disable) {
        Add-Line 'DeviceInstallDisable: 未设置（正常）'
    } elseif ([int]$disable -eq 0) {
        Add-Line 'DeviceInstallDisable: 0（未禁用）'
    } else {
        Add-Line "DeviceInstallDisable: $disable（警告：设备安装可能被策略禁用）"
    }

    if (Test-Path $restrictions) {
        Add-Line 'DeviceInstall Restrictions: 存在（需要检查具体限制项）'
        if (Test-Path $denyIds) {
            Add-Line 'DenyDeviceIDs: 存在（可能有设备被禁止安装）'
        }
    } else {
        Add-Line 'DeviceInstall Restrictions: 不存在（正常）'
    }
}

function Show-DriverStore {
    Add-Line '查找 CH340/CH341/CH343/CH910/CP210x/FTDI/usbser 驱动：'
    try {
        $text = (& pnputil /enum-drivers 2>&1 | Out-String)
        $blocks = $text -split "`r?`n`r?`n" | Where-Object { $_ -match 'CH34|CH35|CH910|CP210|FTDI|usbser|wch|Qinheng|Silicon Labs' }
        if ($blocks.Count -eq 0) {
            Add-Line '  未在驱动库中找到匹配项。'
        } else {
            foreach ($b in $blocks) {
                $trimmed = ($b -replace "`r`n", "`n").Trim()
                foreach ($line in ($trimmed -split "`n")) {
                    if ($line.Trim()) { Add-Line ("  " + $line.Trim()) }
                }
                Add-Line ''
            }
        }
    } catch {
        Add-Line "  pnputil 读取失败：$($_.Exception.Message)"
    }
}

function Show-PnpEvents {
    param([int]$Minutes = 15)
    $since = (Get-Date).AddMinutes(-$Minutes)
    Add-Line "最近 $Minutes 分钟的 PnP 事件（400=配置，410=启动，1010=意外删除）："
    try {
        $events = Get-WinEvent -FilterHashtable @{
            LogName = 'Microsoft-Windows-Kernel-PnP/Device Management'
            StartTime = $since
        } -ErrorAction SilentlyContinue |
            Where-Object { $_.Id -in @(400, 410, 1010) } |
            Select-Object -First 40

        if ($null -eq $events -or $events.Count -eq 0) {
            Add-Line '  (无相关事件)'
            return
        }

        foreach ($e in $events) {
            $msg = ($e.Message -replace "`r`n", ' | ').Trim()
            if ($msg.Length -gt 260) { $msg = $msg.Substring(0, 260) + '...' }
            Add-Line ("  {0} | Id={1} | {2} | {3}" -f $e.TimeCreated.ToString('HH:mm:ss'), $e.Id, $e.LevelDisplayName, $msg)
        }
    } catch {
        Add-Line "  读取事件日志失败：$($_.Exception.Message)"
    }
}

# ---------------------------------------------------------------
# 开始
# ---------------------------------------------------------------
$now = Get-Date
Add-Section 'USB 设备识别体检'
Add-Line ("时间: " + $now.ToString('yyyy-MM-dd HH:mm:ss'))
Add-Line ("脚本: " + $PSCommandPath)
Add-Line ("PowerShell: " + $PSVersionTable.PSVersion.ToString())

Add-Section '系统信息'
$cs = Get-CimInstance Win32_ComputerSystem -ErrorAction SilentlyContinue
$bios = Get-CimInstance Win32_BIOS -ErrorAction SilentlyContinue
$os = Get-CimInstance Win32_OperatingSystem -ErrorAction SilentlyContinue
if ($cs) {
    Add-Line ("主机: " + $cs.Manufacturer + ' ' + $cs.Model)
}
if ($bios) {
    Add-Line ("BIOS: " + $bios.Manufacturer + ' ' + $bios.SMBIOSBIOSVersion + ' (' + $bios.ReleaseDate + ')')
}
if ($os) {
    Add-Line ("系统: " + $os.Caption + ' ' + $os.Version)
}

Add-Section 'USB 控制器'
$controllers = Get-CimInstance Win32_USBController -ErrorAction SilentlyContinue |
    Select-Object Name, Status, DeviceID
if ($null -eq $controllers -or $controllers.Count -eq 0) {
    Add-Line '(未读取到 USB 控制器)'
} else {
    foreach ($c in $controllers) {
        Add-Line ("[{0}] {1}`n    {2}" -f $c.Status, $c.Name, $c.DeviceID)
    }
}

Add-Section '设备安装策略'
Test-DeviceInstallPolicy

Add-Section '驱动库'
Show-DriverStore

Add-Section '当前串口'
$ports = Get-PnpDevice -PresentOnly -Class Ports -ErrorAction SilentlyContinue
Show-DeviceList @($ports) '(当前没有 Ports 类设备)'

Add-Section '当前 USB 设备（Class=USB / USBDevice）'
$usbDevices = Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue |
    Where-Object { $_.Class -in @('USB','USBDevice') }
Show-DeviceList @($usbDevices) '(当前没有 USB 类设备)'

Add-Section '当前 USB Hub / 根集线器'
$hubs = Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue |
    Where-Object {
        ($_.Class -eq 'USB') -and
        ($_.FriendlyName -match 'Hub|集线器|Root Hub')
    }
Show-DeviceList @($hubs) '(当前没有 Hub 设备)'

Add-Section '当前异常设备（Status 不是 OK）'
$problemDevices = Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue |
    Where-Object { $_.Status -ne 'OK' }
Show-DeviceList @($problemDevices) '(没有异常设备)'

Add-Section 'PnP 事件（最近 15 分钟）'
Show-PnpEvents -Minutes 15

# ---------------------------------------------------------------
# 插拔对比
# ---------------------------------------------------------------
$before = $null
$after = $null

if ($BaselineOnly) {
    Add-Section '当前设备快照'
    $before = Get-PnpSnapshot
    Add-Line ("当前 PnP 设备数量: " + @($before).Count)
    Add-Section '结论'
    Add-Line '仅记录基线。要测试插拔识别，请去掉 -BaselineOnly 再运行。'
} else {
    Write-Host ''
    Write-Host '请先拔掉目标设备（板子/串口模块），然后按 Enter 记录基线。' -ForegroundColor Yellow
    Read-Host '拔掉后按 Enter' | Out-Null
    $before = Get-PnpSnapshot
    Add-Section '基线快照（目标设备已拔掉）'
    Add-Line ("基线 PnP 设备数量: " + @($before).Count)

    Write-Host ''
    Write-Host '现在把目标设备插到主板后置 USB 口。插好后按 Enter。' -ForegroundColor Yellow
    Read-Host '插好后按 Enter' | Out-Null
    Start-Sleep -Seconds 2
    $after = Get-PnpSnapshot

    Add-Section '插入后快照'
    Add-Line ("插入后 PnP 设备数量: " + @($after).Count)

    $beforeIds = @{}
    foreach ($d in $before) { $beforeIds[$d.InstanceId] = $true }
    $afterIds = @{}
    foreach ($d in $after) { $afterIds[$d.InstanceId] = $true }

    $added = @($after | Where-Object { -not $beforeIds.ContainsKey($_.InstanceId) })
    $removed = @($before | Where-Object { -not $afterIds.ContainsKey($_.InstanceId) })

    Add-Section '新增设备'
    Show-DeviceList $added '(没有新增 PnP 设备：Windows 没有收到目标设备的枚举)'

    Add-Section '移除设备'
    Show-DeviceList $removed '(没有移除设备)'

    Add-Section '插拔后 PnP 事件（最近 5 分钟）'
    Show-PnpEvents -Minutes 5

    Add-Section '结论'
    if ($added.Count -eq 0) {
        Add-Line '没有新增设备。'
        Add-Line '如果目标设备确实已插好并供电，说明 Windows 没有收到 USB 枚举；'
        Add-Line '问题在设备供电、USB-C/USB 座、D+/D- 数据线或串口芯片，不在驱动。'
        Add-Line '如果日志里只有 Hub 的 1010/400/410，说明掉的是 Hub，不是目标设备。'
    } else {
        $serialLike = @($added | Where-Object {
            $vp = Get-VidPid $_.InstanceId
            ($_.Class -eq 'Ports') -or
            ($null -ne $vp -and $vp.Vid -in @('1A86','303A','10C4','0403','067B','2341'))
        })
        $hubLike = @($added | Where-Object { $_.FriendlyName -match 'Hub|集线器' })
        $bad = @($added | Where-Object { $_.Status -ne 'OK' })

        if ($serialLike.Count -gt 0) {
            Add-Line '识别到串口类/已知 USB 串口芯片设备：枚举成功。'
            foreach ($d in $serialLike) { Add-Line (Format-DeviceLine $d) }
            if ($bad.Count -gt 0) {
                Add-Line '但其中有设备 Status 不是 OK，可能是驱动/描述符问题。'
            }
        } elseif ($hubLike.Count -gt 0 -and $hubLike.Count -eq $added.Count) {
            Add-Line '只新增了 Hub，没有新增目标设备。'
            Add-Line '这通常表示插拔时 Hub 被复位，目标设备没有枚举；重点查供电/短路/USB-C 座。'
        } else {
            Add-Line '新增了非串口类设备，请核对下面的名称和 VID/PID。'
        }
    }
}

# ---------------------------------------------------------------
# 报告
# ---------------------------------------------------------------
if (-not $ReportPath) {
    $ReportPath = Join-Path $PSScriptRoot ('usb-check-{0}.txt' -f $now.ToString('yyyyMMdd-HHmmss'))
}
try {
    $script:ReportLines | Out-File -FilePath $ReportPath -Encoding utf8
    Write-Host ''
    Write-Host ("报告已保存: " + $ReportPath) -ForegroundColor Green
} catch {
    Write-Host ("报告保存失败: " + $_.Exception.Message) -ForegroundColor Red
}

if (-not $NoPause) {
    Write-Host ''
    Read-Host '按 Enter 退出' | Out-Null
}
