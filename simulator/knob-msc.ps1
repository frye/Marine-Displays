# Makes Windows notice the Waveshare knob after "Reboot to MSC".
# The knob switches from USB Serial/JTAG to USB storage without a visible
# disconnect, so Windows keeps the stale serial device until it is restarted.
$ErrorActionPreference = 'Stop'

$devices = @(Get-PnpDevice -PresentOnly | Where-Object InstanceId -match '^USB\\VID_303A&PID_1001\\[^\\]+$')
if (-not $devices) {
    throw 'No ESP32-S3 knob (303A:1001) is connected. Check the USB-C orientation at the knob.'
}

$principal = [Security.Principal.WindowsPrincipal]::new([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    $shell = (Get-Process -Id $PID).Path
    Start-Process -FilePath $shell -Verb RunAs -Wait -ArgumentList @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $PSCommandPath)
    exit
}

foreach ($device in $devices) {
    pnputil /restart-device $device.InstanceId | Out-Host
}

Start-Sleep -Seconds 4
$disk = Get-Disk | Where-Object { $_.BusType -eq 'USB' -and $_.FriendlyName -match 'NIGHT7|NightDisk' }
if ($disk) {
    $letters = ($disk | Get-Partition | Where-Object DriveLetter | ForEach-Object { "$($_.DriveLetter):" }) -join ', '
    Write-Host "Knob SD card is available as $letters"
} else {
    Write-Host 'No knob SD card appeared. Make sure the knob shows USB MSC, then run this again.'
}
Start-Sleep -Seconds 3
