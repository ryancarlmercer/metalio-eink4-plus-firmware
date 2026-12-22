# Compare cache / flash-controller / clock registers: stock firmware vs the custom clock check.
#   1. Stock is running: read its registers live over USB-JTAG (no reset, no writes).
#   2. Flash the clock check to ota_1, boot it once; it dumps the same registers and
#      switches the boot slot back to stock.
#   3. Diff the two dumps.
# Usage:  .\run-compare.ps1            (add -AllowHalt if the live bus read is refused)
param([string]$Port = "COM13", [switch]$AllowHalt)
$ErrorActionPreference = "Stop"
. "$env:IDF_PATH\export.ps1" *> $null   # IDF_PATH = your ESP-IDF v6.1.1
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$proj = Split-Path -Parent $here

Write-Host "1/3  Reading stock firmware registers over USB-JTAG..."
$halt = if ($AllowHalt) { 1 } else { 0 }
openocd -c "set ALLOW_HALT $halt" -f (Join-Path $here "stock-regs.cfg") *> (Join-Path $here "stock.log")
Select-String -Path (Join-Path $here "stock.log") -Pattern "STATE|SYSBUS|DUMP-BEGIN|DUMP-END|Error" | ForEach-Object { $_.Line }
if (-not (Select-String -Path (Join-Path $here "stock.log") -Pattern "DUMP-END" -Quiet)) { throw "stock dump incomplete; see stock.log" }

Write-Host "2/3  Running the clock check from ota_1..."
python -m esptool --port $Port --after no-reset write-flash 0x580000 (Join-Path $proj "clock-check.bin")
python "$env:IDF_PATH\components\app_update\otatool.py" --port $Port switch_ota_partition --slot 1
Push-Location $proj; python listen.py $Port 50; Pop-Location
Copy-Item (Join-Path $proj "test-log.txt") (Join-Path $here "app.log") -Force

Write-Host "3/3  Differences:"
python (Join-Path $here "compare.py") (Join-Path $here "stock.log") (Join-Path $here "app.log")
