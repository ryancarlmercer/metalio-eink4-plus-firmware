# Driving the e-ink panel

Everything here was found on one device in December 2026, with the stock firmware v2.0.81 running
alongside. Values marked *stock* were read from the running stock firmware over JTAG (read-only, no halt)
or from its machine code; everything else was measured with our own test builds.

The driver is [`main/epd_lcd.c`](../main/epd_lcd.c) / [`epd_lcd.h`](../main/epd_lcd.h); power sequencing
and the application are in [`main/powered.c`](../main/powered.c) and [`main/app_ui.inc`](../main/app_ui.inc).

## 0. Before anything: the cache fix

The stock bootloader (ESP-IDF v6.1) locks **PMA entry 7** for PSRAM. ESP-IDF v6.1.1's app startup wants that
entry to mark flash "RX, cacheable"; the write is silently ignored, and **all code in flash runs uncached,
about 290× slower** (a flash loop took 2349 cycles instead of 8; mmap reads 650 KB/s instead of 16 MB/s).

Symptom: everything works, just absurdly slowly. Our early bit-banged display tests "faded" the screen because
of this.

Fix ([`main/pma_fix.h`](../main/pma_fix.h)): first thing in `app_main`, from IRAM, use the unlocked entry 15:
`pmaaddr15 = 0x107fffff`, `pmacfg15 = 0xc0000015` (NAPOT 0x40000000 + 64 MB, R+X, cacheable). Every app booted
by the stock bootloader needs this, unless you replace the bootloader (we didn't).

## 1. The panel and its bus

- Panel **E0470A14**, 1216 × 684 native, 2 bits per pixel on the bus, used in **portrait**.
- epdiy-style 8-bit parallel bus, see [HARDWARE.md](HARDWARE.md). The data lines **must** be GPIO8–15
  (LCD_DATA0–7 IOMUX pads).
- One bus byte = 4 pixels × a 2-bit drive code. Drive codes: `01` = **darken**, `10` = **lighten**,
  `00`/`11` = no change.
- One "frame" sends every row once with some drive code per pixel. A pixel changes a little per frame;
  greys come from how many frames you drive it.

### Pixel order inside a byte is mirrored

The pixel at portrait position `py % 4 == k` goes in **bits 7−2k .. 6−2k** (pixel 0 in the top two bits).
The opposite order looks almost right: any edge not on a multiple of 4 gets horizontal stripes and doubled
edges. Test patterns with every edge on a multiple of 4 hide this completely, as ours did for days.
[`main/porder_test.inc`](../main/porder_test.inc) draws the same text in all 4 orders to check.

### Orientation

- Portrait x = `683 − panel_row`, portrait y = `panel_x`.
- Panel x (0..1215) runs from the top of the portrait screen to the bottom; panel rows (gates, 0..683)
  run from the right edge to the left.

## 2. Panel power: TPS65185 via the TCA9555

The TPS65185 (I²C 0x68) is switched by TCA9555 (0x20) port 0 bits: P0 VCOM_CTRL, P1 PWRUP, P2 WAKEUP,
P7 PWR_GOOD (input). Port 0 bit 5 (SCR_EN) is already on when stock hands over.

Power on (as stock):
1. WAKEUP high, wait for the TPS65185 to answer on I²C.
2. VCOM = **1200 mV** (registers 0x03/0x04, in 10 mV steps); read it back. *Stock's default. Stock first
   asks the Bluetooth chip for a per-unit value (`AT+RDATA=470`); on our unit that record is not usable, and
   stock falls back to its "Black depth" levels, 1200 / 1600 / 2000 mV. Settings > Screen voltage offers the
   same three. White areas can turn grey after many partial updates; whether another level helps is not known.*
3. PWRUP high, poll PG register 0x0F until `(pg & 0xFA) == 0xFA`.
4. **ENABLE (0x01) = 0x3F**. *stock* writes this after power good; bit 5 (V3P3_EN) powers the panel's driver
   chips. Without it nothing we drove was visible.
5. VCOM_CTRL high.

Power off in order: VCOM_CTRL low, PWRUP low, wait for the rails to drop (PG bits clear), WAKEUP low.
Our firmware keeps high voltage on only while drawing, re-checks PG every few frames, and runs power-off on
every exit path. A hardware watchdog resets the chip if a draw stalls.

**Safety habit that paid off:** every build first clocks one frame with panel power **off** and checks its
timing (and row fill) before ever switching the high voltage on. With power off nothing on screen can change.

## 3. Line timing (*stock*)

| Item | Value |
|---|---|
| Pixel clock (XCL) | 20 MHz |
| Line | 338 clocks = 16.9 µs: 304 data + XLE 9 + porch 4 + 21 after the data |
| XLE (latch) | 9 clocks |
| LCD vertical | vsync 1 + back porch 1 + 684 rows + front porch 1 = 687 lines; no XLE in blank lines (`hs_blank_en = 0`) |
| CKV (gate clock) | RMT, 10 MHz ticks: **high 15.9 µs, low 1.0 µs**, one pulse per line |
| Frame | ≈ 11.7 ms |

Our first drivers used a 320-clock line, a 4-clock XLE and CKV high only 6 µs: they drew faint, smeared
results. Matching these numbers was necessary but **not sufficient**; see the frame start below.

## 4. Frame start (the hard part) (*stock*)

Stock (epdiy) does **not** lock the gate clock to the latch. Decoded from stock's machine code:

1. SPV (GPIO35) low, as a plain GPIO.
2. Start RMT channel 1 on CKV (GPIO40): loop count `min(lines, 1000) + 5 = 689`, loop-stop on. It
   **free-runs**, not synchronised to XLE.
3. Wait 17 µs; SPV high; wait 15 µs; start the LCD.

What we finally used (driver "v8", `EPD_LCD_V8_CONFIG`): **start the LCD first**, then put SPV low and start
CKV **21.0 µs** after `esp_lcd_rgb_panel_refresh` returns, then SPV high 17 µs later. That places every latch
inside a CKV low phase, the first one in CKV pulse 4, like stock. The working window measured was
20.65–21.40 µs; outside it, rows shift or latches land on CKV edges.

Versions v1–v7 had correct data, timing, XOE/MODE, SPV and BORDER and still drew full-width grey bands. Only
copying this start sequence fixed it.

### RMT trap on the ESP32-S31

A raw-register RMT TX channel with **channel clock divider 1 ignores loop mode**: it sends the pattern once
and raises "TX done", never "loop end", even with an infinite loop count. Put the division in the channel
(group clock XTAL ÷1, channel ÷4 = 10 MHz). Stock: conf0 `0x00520848` (channel ÷8, 2 memory blocks, loop),
tx_lim `0x002d6280` (689 loops, count + autostop), symbol `0x000a809f`. This cost four test runs.

### XOE, MODE, BORDER

- XOE (GPIO18) and MODE (GPIO19) are raised by the update code and held **high for the whole update**,
  not toggled per frame (stock's set_ctrl: bit 1 XOE, bit 3 MODE). In the app the driver's
  `drive_oe_mode` is false because `display_update` owns them. Order, as stock: XOE high, power on, MODE high.
- BORDER (GPIO37) is driven low, as stock.

## 5. Feeding rows: the bounce buffer

The LCD peripheral streams from small internal "bounce buffers", refilled by a callback 4 rows at a time.
The budget is **about 67 µs per refill** at stock timing. If the callback is slower, rows go out with stale
data. Symptom: **full-width grey bands**, and frames slightly longer than expected (11.89 ms vs 11.67).

Our pattern callback took 101 µs. A precomputed row `memcpy` takes 7 µs. So:
- prerender each frame's rows (or use lookup tables, below) so the callback is a plain copy;
- always log rows filled per frame and the slowest fill. Our app aborts the update if a fill exceeds 40 µs
  (55 µs for partial updates).

Note the bands looked exactly like a timing problem, and we chased timing for several versions first.

## 6. Grey levels and clearing

Measured after a full clear to white, at 11.7 ms per frame:

| Darkening frames from white | Result |
|---|---|
| 1 | barely visible |
| 2 | light grey |
| 3 | mid grey |
| 4 | dark grey |
| 5–6 | darker |
| 8–10 | near black; 20, 40, 120 look the same as 10 |

Lightening from black mirrors this (8 frames gives white). Spreading frames apart with no-change frames in
between gives the same result: the effect accumulates. Our first "ladder" used 15–120 frames and every square
looked identical, all past saturation.

- **Levels used:** frames {0, 2, 4, 10} = white, light grey, dark grey, black.
- **Full clear:** lighten 15, darken 15, lighten 20 frames (0.83 s of high voltage). It removes the previous
  image cleanly, including the stock home screen.
- **Full update** = clear + 10 image frames + neutral frames, about 1.03 s including power on/off.

The framebuffer is 2 bpp in portrait (208 KB), split in two allocations. It is in internal RAM, where
about 440 KB is free at start. The chip also has 16 MB of PSRAM, which this firmware doesn't turn on
([HARDWARE.md](HARDWARE.md)).

Frame drive is computed through a **byte LUT** `[frame][256]`: for each frame number, it maps a byte holding
2 pixels' levels to the drive bits. This keeps the row callback a table lookup and makes it independent of the
pixel order.

## 7. Partial updates

Only a rectangle is driven; everything else gets "no change". We tested three methods (7 updates each, same
region, [`main/partial_test.inc`](../main/partial_test.inc)):

- **A, direct:** drive each changed pixel by the frame difference between old and new level.
- **B, white-first:** lighten changed pixels 12 frames, then darken to the new level.
- **C, local flash:** clear the region then draw.

All three left text clean, with no earlier words visible. A and C may leave a faint lighter square where the
region was; B looked uniform. The app uses **B**: 22 frames, **583 ms per menu move** including power on and
off, with a full refresh every 10 partial updates to clear any build-up.

The LUT here is indexed by the old and new level of 2 pixels (a "nibble pair"), so the callback stays a lookup.

## 8. Pins that look like panel pins but aren't

- GPIO23 is held high by stock but is **SD DAT3**, not a panel signal.
- GPIO36 is the USB analog switch.

The stock EPD pin list (at 0x404031b0 in the v2.0.81 image) is 8–18, 4, 35, 40, 19, 37.
