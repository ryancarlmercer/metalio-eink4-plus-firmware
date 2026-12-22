# Make the next boot start the stock firmware in ota_0 (writes one otadata sector), then reset.
param([string]$Port = "COM13")
$ErrorActionPreference = "Stop"
$tools = Split-Path -Parent $MyInvocation.MyCommand.Path
$tmp = Join-Path ([IO.Path]::GetTempPath()) "metalio-otadata"
New-Item -ItemType Directory -Force $tmp | Out-Null
python -m esptool --port $Port --after no-reset read-flash 0xd000 0x2000 "$tmp\otad.bin"
$out = python "$tools\otasel.py" "$tmp\otad.bin" "$tmp\otanew.bin" --slot 0
$out
python -m esptool --port $Port write-flash ($out | Select-Object -Last 1) "$tmp\otanew.bin"
