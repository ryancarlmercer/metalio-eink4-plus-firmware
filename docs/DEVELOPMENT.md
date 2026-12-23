# Development workflow

## Toolchain

- ESP-IDF **v6.1.1** for this firmware (ESP32-S31 target). ESP-IDF v6.1 only if you build stock.
- `esptool` v5 (comes with ESP-IDF). The device's USB-Serial/JTAG shows up as a COM port (COM13 on ours).
- Optional: OpenOCD from ESP-IDF (`openocd-esp32`) for read-only JTAG.

## Back up first

```
python -m esptool --port COM13 read-flash 0 0x1000000 backup.bin
python -m esptool --port COM13 verify-flash 0 backup.bin
```

Keep it private (Wi-Fi password and tokens in `nvs`). It restores only to the same unit (per-device calibration).

## Build flags

`main/CMakeLists.txt` picks a program with `-D` flags. The current firmware:

```
idf.py -DEPD_POWERED=1 -DEPD_V8=1 -DEPD_APP=1 build
```

The rest are the bring-up steps, kept because each answers a question you may have again:

| Flags | Program | Panel power |
|---|---|---|
| `-DCLOCK_CHECK=1` | CPU clock, cache and flash speed check (found the PMA problem) | off |
| `-DEPD_BENCH=1` | LCD_CAM + DMA driver bench | off |
| `-DEPD_DATACHECK=1` | data-line check | off |
| `-DEPD_PINCHECK=1` | XOE/MODE check | off |
| `-DEPD_SPVCHECK=1 [-DEPD_V8=1] [-DEPD_DATA2=1]` | gate start / CKV timing check, per-row data counts | off |
| `-DEPD_POWERED=1 -DEPD_V8=1 -DEPD_WEDGE=1` | orientation and drive-code test pattern | on, ~0.3 s |
| `-DEPD_POWERED=1 -DEPD_V8=1 -DEPD_CLEAR=1` / `-DEPD_LADDER=1` / `-DEPD_CALIB=1` | clear, grey ladder, grey calibration | on |
| `... -DEPD_APP=1 -DEPD_PARTIAL=1` | partial-update ghosting test | on |
| `... -DEPD_APP=1 -DEPD_PORDER=1` | pixel-order test | on |

Older driver versions (`-DEPD_V3` … `-DEPD_V7`) are kept for reference; only v8 draws correctly.

## Flashing over USB safely

Only **ota_1** and one **otadata** sector are ever written:

```
.\tools\flash-ota1.ps1 -Bin build\metalio-custom.bin
```

It writes 0x580000, verifies, selects ota_1 with [`tools/otasel.py`](../tools/otasel.py), resets and logs
the output to `test-log.txt`. The bring-up programs select ota_0 again before touching the panel, so
a crash or a reset returns to stock. The app doesn't: a crash restarts it, and three in a row go to stock. `tools\boot-stock.ps1` forces stock.

### Two USB traps

- After `esptool --after no-reset`, the S31 keeps a USB **"force download"** flag. A plain RTS reset (or
  opening a serial monitor) then re-enters the ROM download mode and your app never runs. Reset with esptool's
  own `hard_reset()` and keep reading the same port: [`tools/reset_listen.py`](../tools/reset_listen.py).
- Don't use `otatool.py switch_ota_partition`: its trailing reset starts the app before anything is listening.
  Write the otadata record directly instead.

## Reading stock over JTAG (read-only)

The S31's USB-Serial/JTAG gives OpenOCD access while stock runs. The configs in [`tools/jtag/`](../tools/jtag/)
read memory and peripheral registers over the **system bus without halting the CPU** and write nothing.
That's how stock's LCD, RMT and PMA settings above were found. The `stock-*.cfg` files show the addresses we
read; `live-monitor.cfg` watches our own driver's `g_epd_diag` counters while it runs.

```
openocd -f tools/jtag/stock-lcd.cfg
```

## Reading stock's code

Disassemble the ota_0 image (extracted from your backup) with the RISC-V `objdump` from the ESP-IDF tools.
Since the source is now public, read that first; machine code was only needed for exact timing and register
values.
