param(
    [string]$Title = "Fortuna",
    [string]$Text = "kernel event",
    [int]$Seconds = 6
)

Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing

$icon = New-Object System.Windows.Forms.NotifyIcon
$icon.Icon = [System.Drawing.SystemIcons]::Information
$icon.BalloonTipTitle = $Title
$icon.BalloonTipText = $Text
$icon.Visible = $true
$icon.ShowBalloonTip(5000)
Start-Sleep -Seconds $Seconds
$icon.Visible = $false
$icon.Dispose()
