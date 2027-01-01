# Metalio E-Ink4 Plus: hardware and pin map

**Chip:** ESP32-S31 (RISC-V, 320 MHz), 16 MB flash, **16 MB PSRAM** in the chip, about 440 KB internal RAM free to an
app. USB-Serial/JTAG on the USB-C port.

**PSRAM:** earlier versions of these pages said there was none. That was wrong: stock's boot log reports "Found 16MB
PSRAM device, Speed: 200MHz", and it works from our own firmware too (tested 2027-01-01). The released firmware
doesn't turn it on. What we measured with ESP-IDF v6.1.1, on one reader:

- An 8 MB write-and-read-back test gave 0 errors. Writing ran at 67 MB/s, reading at 59 MB/s, and a single read from a
  random place took about 510 ns. So it suits big buffers, and is slow for data that is read here and there.
- To turn it on: `CONFIG_SPIRAM=y`, with `CONFIG_SPIRAM_USE_CAPS_ALLOC=y` so that only code that asks for it with
  `heap_caps_malloc(..., MALLOC_CAP_SPIRAM)` gets it, and `CONFIG_SPIRAM_IGNORE_NOTFOUND=y` so the firmware still starts
  if the PSRAM doesn't (stock has failed that way: [LESSONS.md](LESSONS.md), 18).
- It costs internal RAM. In our test build, the driver and that build's own tables took about 25 KB together, which was
  enough to make the startup check for partial updates fail: it needs 68 KB in one piece.
- Keep the panel's row callback, its tables and its buffers in internal RAM. With those there, the callback's
  timing stayed inside its limit while the other core used PSRAM heavily.

This map was first reconstructed from the stock firmware v2.0.81 (flash image and boot logs), before we knew
its source was public. Nothing was probed electrically. The stock source's
`main/boards/metalio-e-ink4-plus/config.h` is now the authoritative list; entries below were confirmed against
it or on the device where noted.

## Confirmed on the device

| What | Detail |
|---|---|
| Buttons | TCA9555 input port 1 (register 0x01), **active low**, idle `0xB7`: VOL+ = bit 0, VOL− = bit 1, POWER = bit 7 |
| SD card | SDMMC slot 0, 4-bit: CLK 24, CMD 25, D0 20, D1 21, D2 22, D3 23, internal pull-ups (mount, write and read tested) |
| Panel bus and power | as below; see [DISPLAY.md](DISPLAY.md) |

Confidence:
- **LOG**: the running firmware printed this exact value
- **TABLE**: read from a pin table in the firmware binary
- **CODE**: read from a constant in the machine code (disassembly)
- **INFER**: deduced, not directly confirmed

## E-ink display (epdiy-style 8-bit parallel bus)

Panel: `E0470A14-AF`, 34-pin, native 1216x684 (UI 684x1216 portrait / 680x1212 used), landscape.
Touch panel: `LT0470GF0430M`.

| Signal  | epdiy field   | GPIO | Source |
|---------|---------------|------|--------|
| D0..D7  | data[0..7]    | 8..15 (LCD_DATA0..7 via IOMUX) | LOG + TABLE |
| XCL     | clock         | 16   | TABLE + CODE (field order) |
| XLE     | leh           | 17   | TABLE |
| XOE     | —             | 18   | TABLE |
| XSTL    | start_pulse   | 4    | TABLE |
| SPV     | stv           | 35   | TABLE |
| CKV     | ckv           | 40   | TABLE (driven by RMT, per log) |
| MODE    | —             | 19   | TABLE |
| BORDER  | —             | 37   | TABLE |

Two tables in the binary agree:
- `0x0731b0`, right after the `epd_board_metalio_eink4_plus_boot_release_holds` string, is the hold list in the
  order the firmware logs it ("D0..D7/XCL/XLE/XOE/XSTL/SPV/CKV/MODE/BORDER"):
  `8 9 10 11 12 13 14 15 | 16 17 18 4 35 40 19 37`
- `0x0731f0` is epdiy's `lcd_bus_config_t`: `data[16] = 8..15 (+ unused = 15)`, `clock=16 ckv=40 start_pulse=4 leh=17 stv=35`

The firmware has a sanity check, "D%d gpio %d != IOMUX LCD_DATA%d pad %d", so the data bus **must** stay on GPIO8–15 (dedicated pads).

### Display power — TPS65185 PMIC, controlled through the TCA9555 expander

| TPS65185 pin | TCA9555 pin | Source |
|--------------|-------------|--------|
| VCOM_CTRL    | P0          | CODE (args of the "TPS↔TCA" log line) |
| PWRUP        | P1          | CODE |
| WAKEUP       | P2          | CODE |
| PWR_GOOD     | P7          | CODE |

The TPS65185 is on the main I²C bus (standard address 0x68). VCOM is software-set,
1.0–3.0 V in 10 mV steps; the factory value is stored per panel (the stock app reads/writes it over BLE).

## Main I²C bus

**SDA = GPIO0, SCL = GPIO1**: CODE (constants in both the "I2C scan" and display "init ok" log calls),
and LOG (camera "I2C1 SDA=0 SCL=1": the camera sensor shares the bus).

| Address | Device | Role | Source |
|---------|--------|------|--------|
| 0x19 | SC7A20H | accelerometer (orientation) | LOG |
| 0x20 | TCA9555 (PCA9555) | 16-bit I/O expander | LOG |
| 0x38* | FT6336U | touch controller | LOG (chip id 0x64) *address is FT6336's standard, INFER |
| 0x3C | camera sensor slot | none fitted on this unit | LOG |
| 0x51 | PCF8563 | RTC | LOG |
| 0x55 | BQ27220 | battery fuel gauge | LOG |
| 0x68* | TPS65185 | e-ink power | INFER (standard address) |
| 0x6B | CX25601N | battery charger (ICHG 1 A, VREG 4.4 V) | LOG |

## TCA9555 I/O expander (0x20): port map

| Pin | Function | Source |
|-----|----------|--------|
| P0  | TPS VCOM_CTRL | CODE |
| P1  | TPS PWRUP | CODE |
| P2  | TPS WAKEUP | CODE |
| P3  | vibration motor (haptic pulse) | LOG |
| P5  | CAM / SCR_EN (camera + screen power enable) | LOG |
| P7  | TPS PWR_GOOD (input) | CODE |
| P1x | touch RST (pulsed at boot) | LOG ("TP RST pulse on TCA P1%d") |
| P10 | VOL+ key | LOG |
| P11 | VOL− key | LOG |
| P12 | shared RST (camera / touch) | LOG |
| P13 | key pulse/LED? ("pulse=P13") | LOG, function unclear |
| P14 | RTC interrupt (PCF8563 INT) | LOG |
| P16 | RTC_IN | LOG (as named by firmware) |
| P17 | POWER key | LOG |

Expander interrupt → **GPIO2** (LOG).

## Buttons & interrupts

| Function | Pin | Source |
|----------|-----|--------|
| BOOT key | GPIO61 | LOG |
| POWER key | TCA P17 | LOG |
| VOL+ / VOL− | TCA P10 / P11 | LOG |
| Expander INT | GPIO2 | LOG |
| Touch INT | GPIO5 | LOG |
| unknown interrupt/wake input | GPIO3 | INFER (sits in a list with GPIO2/5/61) |

Holding BOOT at reset probably enters the ROM USB download mode (usual ESP32 strap behaviour), so don't
use it to pick a boot slot.

## Other peripherals

| Function | Pins | Source |
|----------|------|--------|
| Front light, cool LEDs | GPIO6 (LEDC PWM, 20 kHz) | LOG |
| Front light, warm LEDs | GPIO7 (LEDC PWM, 20 kHz) | LOG |
| SD card (SDMMC 4-bit) | CLK=24, CMD=25, D0=20, D1=21, D2=22, D3=23 | LOG + stock source, tested |
| USB analog switch (re-enumeration) | GPIO36 | LOG |
| Debug UART console | GPIO58 / GPIO59 | LOG |
| Camera MCLK | GPIO55 (LCD_CAM, 20 MHz) | LOG |
| Camera I²C | shared main bus (0/1) | LOG |

## Still unknown

- **Audio.** No standard I²S codec name appears in the firmware. There's a `BTAudioCodec` class and log text
  pointing at a separate "Bluetooth chip" (which also stores VCOM), so audio may go through a companion chip
  over UART. A full boot log (the "Audio codec started" line onward) would settle it.
- **Cellular modem.** `Nt26Board(gpio×4)` code exists, but it's shared xiaozhi code and may not be fitted on this board.
- **Camera DVP data pins.** Not needed unless a camera is added.
- GPIO3's exact role; TCA P13's function.

## Pins in use (summary)

0 SDA · 1 SCL · 2 TCA_INT · 3 ? · 4 XSTL · 5 TOUCH_INT · 6 FL_COOL · 7 FL_WARM ·
8–15 EPD D0–D7 · 16 XCL · 17 XLE · 18 XOE · 19 MODE · 20 SD_D0 · (21–23 SD_D1–3) ·
24 SD_CLK · 25 SD_CMD · 35 SPV · 36 USB_ANA_SW · 37 BORDER · 40 CKV · 55 CAM_MCLK ·
58/59 UART · 61 BOOT

## Touch, battery gauge, real-time clock (confirmed by the custom firmware)

| Device | Address | What we use |
|---|---|---|
| FT6336U touch | 0x38, INT on GPIO5 (low while touched) | read 5 bytes from 0x02: touch count, XH (event in bits 7–6, `01` = up), XL, YH, YL. Coordinates are already portrait screen pixels (0–683 × 0–1215). G_MODE (0xA4) reads 0x00. |
| Touch reset | TCA9555 P12, active low (stock `EPD_IO_TP_RST`), shared with the camera/4G reset | the chip keeps its state across ESP restarts; twice after a flash it reported nothing until reset. The firmware pulses P12 low for 10 ms at start-up and, like stock, also polls the chip every 20 ms instead of trusting the INT line alone. |
| Printed keys below the screen | part of the touch panel | report y ≈ 1600: HOME x ≈ 100, PREV x ≈ 200, NEXT x ≈ 300 (stock `config.h` TOUCH_VK_*) |
| BQ27220 fuel gauge | 0x55 | state of charge 0x2C (%), voltage 0x08 (mV), current 0x0C (mA, signed); also temperature 0x06 (0.1 K), remaining 0x10 and full-charge 0x12 capacity (mAh), time to empty 0x16 and to full 0x18 (min, 65535 = n/a), cycle count 0x2A, state of health 0x2E (%) |
| PCF8563 RTC | 0x51 | time registers from 0x02, BCD; seconds bit 7 = clock-integrity flag. Stock keeps **UTC** in it. |
| SC7A20H accelerometer | 0x19 (0x18 alt) | not used; see the shared interrupt line below |

## USB-C data switch (GPIO36)

The USB-C data lines go through an analog switch driven by GPIO36 (stock `config.h`: `ANA_SW_GPIO`, hardware
1.4). High (the default) connects them to the chip's USB-Serial/JTAG, the COM port. Low connects them to the
high-speed USB OTG controller with its internal UTMI PHY, which stock (and this firmware's USB file transfer)
runs as a TinyUSB mass-storage device. To switch back, disable the USJ pad, set GPIO36 high, wait ~250 ms,
reset the USJ PHY defaults and enable the pad, so the computer sees a clean reconnect.

The same switch revives the COM port after light sleep, which otherwise leaves it listed but dead until a
restart: disable the pad, GPIO36 low for 300 ms, high, wait 250 ms, PHY defaults, pad on. Resetting the pad
alone did not work; flipping the switch did (Windows sees the port go and come back).

## Charger (CX25601N, 0x6B)

Stock sets it up at boot (VREG 4400 mV, input and charge current 960 mA). REG 0x1E bits 4:3 give the charge
state. The VBUS type in bits 2:0 always reads 0, because stock turns off the charger's D+/D− detection
(`set_dis_dpdm(true)`), so it can't tell a computer from a wall charger.

## Front light

Two LED strings driven by YX6016N regulators whose EN pins take PWM: cool on GPIO6, warm on GPIO7 (stock
`frontlight.cc`). LEDC low-speed timer 0, 10 bit, 20 kHz; channel 0 cool, channel 1 warm. Stock caps the duty
at 10 % (`BOARD_FRONTLIGHT_MAX_OUTPUT_PERCENT`): duty = 1023 × brightness % × 10 / 10000. Warmth w (0–100)
mixes the two: cool × min(100, 2(100 − w)) %, warm × min(100, 2w) %. Confirmed on the device. This firmware
sets up LEDC only when the light is first turned on.

## Power off

Stock switches the device off by pulsing TCA9555 **P13** (port 1 bit 3, an output, low when idle) high and low
15 times, 100 ms each (`PWR_PULSE_*` in stock's `config.h`, `epd_board_adapter_pwr_key_pulse_train()`),
and keeps repeating the train until the power goes. The custom firmware does the same. Confirmed on battery
power (2026-12-23): the device switches off within the first train, and holding POWER starts it again from
the boot slot the firmware chose before switching off.

## Stock's settings in NVS (read-only use)

The custom firmware reads two of stock's settings and never writes stock's `nvs`:

- **Time zone:** namespace `clock`, key `offset`, i32 seconds east of UTC (no daylight-saving rule).
- **Wi-Fi networks:** namespace `wifi`, blob `config` = one flag byte, then JSON
  `{"version":1,"networks":[{"ssid":"…","password":"…"}, …]}`. Older stock versions used string keys
  `ssid`/`password`, `ssid1`/`password1`, …

To make writing impossible rather than merely avoided: copy the `esp_partition_t` of `nvs`, set its
`readonly` flag, and pass the copy to `nvs_flash_init_partition_ptr()`. Both the NVS page manager and the
partition layer honour it. Also build with `CONFIG_ESP_WIFI_NVS_ENABLED=n` and
`CONFIG_ESP_PHY_CALIBRATION_AND_DATA_STORAGE=n`, or the Wi-Fi driver writes its own keys there.

## Shared interrupt line: GPIO2 = TCA9555 INT wired-AND with the accelerometer

GPIO2 is not the button expander's alone. The SC7A20H accelerometer (I2C 0x19, or 0x18 if SDO is grounded;
LIS3DH-style registers) has its INT1 wired-AND onto the same line (stock `config.h`, Plus board).
Stock programs it for motion detection with a **latched** interrupt (CTRL_REG3 0x40, CTRL_REG5 0x08 LIR_INT1,
CTRL_REG6 0x03 open-drain active low), and the registers survive an ESP reset. So once the device has been
picked up, GPIO2 stays low with the TCA inputs unchanged (`a0 b7`), and a firmware that waits on GPIO2 for
buttons never sleeps, or wakes at once.

Fix used here (`accel_quiet()` in `main/board.inc`): AOI1_CFG 0x30 = 0, CTRL_REG3 0x22 = 0, CTRL_REG5 0x24 = 0,
read AOI1_SRC 0x31 to clear the latch, CTRL_REG1 0x20 = 0x10 (stock avoids full power-down: it can clamp the
line), CTRL_REG6 0x25 = 0x03 so INT1 stays open-drain and released when idle.

Also seen while testing sleep: after `esp_light_sleep_start()` the chip's USB-Serial/JTAG port stays listed in
Windows but stops answering (opening it fails with "A device attached to the system is not functioning"),
so the serial log ends at the first sleep. The firmware therefore also writes sleep/wake/input events to
`custom/log.txt` on the card.

