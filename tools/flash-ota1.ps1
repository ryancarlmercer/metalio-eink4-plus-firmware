# Flash a custom image into ota_1 over USB, select it for one boot, reset and log its output.
# Touches ONLY ota_1 (0x580000) and one otadata sector: never the bootloader, partition table,
# stock firmware (ota_0), nvs, fonts or resources.
#
#   .\tools\flash-ota1.ps1 -Bin build\metalio-custom.bin [-Port COM13] [-Seconds 60]
#
# Needs esptool (python -m esptool) on PATH. The device must be awake: stock drops off USB when it sleeps.
param([Parameter(Mandatory)][string]$Bin, [string]$Port = "COM13", [int]$Seconds = 60)
$ErrorActionPreference = "Stop"
$tools = Split-Path -Parent $MyInvocation.MyCommand.Path
$tmp = Join-Path ([IO.Path]::GetTempPath()) "metalio-otadata"
New-Item -ItemType Directory -Force $tmp | Out-Null

python -m esptool --port $Port --after no-reset write-flash 0x580000 $Bin
python -m esptool --port $Port --after no-reset verify-flash 0x580000 $Bin
python -m esptool --port $Port --after no-reset read-flash 0xd000 0x2000 "$tmp\otad.bin"
$out = python "$tools\otasel.py" "$tmp\otad.bin" "$tmp\otanew.bin" --slot 1
$out
python -m esptool --port $Port --after no-reset write-flash ($out | Select-Object -Last 1) "$tmp\otanew.bin"
# esptool's own hard reset clears the USB "force download" flag that --after no-reset leaves set
python "$tools\reset_listen.py" $Port $Seconds
