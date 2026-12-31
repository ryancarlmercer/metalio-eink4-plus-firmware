# Custom firmware for the Metalio E-Ink4 Plus

Unofficial, community firmware for the **Metalio E-Ink4 Plus** e-reader (ESP32-S31, 4.7" 1216×684 e-ink).
It is not made or endorsed by Metalio / CloudZao.

It runs **alongside** the stock firmware rather than replacing it:

- stock stays in its flash slot (`ota_0`), untouched, with its AI chat, app store and updates;
- this firmware goes in the second slot (`ota_1`);
- you switch between them from the device itself, no PC needed (see [docs/DUAL-BOOT.md](docs/DUAL-BOOT.md)).

Everything needed to do this kind of work on this device is written up in [`docs/`](docs/),
including the dead ends, so the next person doesn't repeat them.

## Status

| Part | State |
|---|---|
| E-ink driver (LCD_CAM + DMA, 4 grey levels, full and partial updates) | working |
| Buttons (VOL+, VOL−, POWER via the TCA9555 expander) | working |
| Dual boot with stock, switching from the device | working |
| Self-copy to SD so stock always offers to switch back | working |
| Touch (FT6336U) incl. the three printed keys below the screen | working |
| Lato anti-aliased fonts, battery gauge, real-time clock | working |
| Light sleep with button and touch wake, book cover or "Sleeping" screen | working |
| Your own pictures on the sleep screen, from the SD card or sent from a phone; sleeping while connected to a computer | working |
| Previewing and deleting sleep pictures | working |
| Power off, auto power-off when unused, battery details and use per day | working |
| Books: plain text and EPUB, with saved positions, text size, margins, go to, bookmarks, chapter list, landscape and auto-rotate | working |
| EPUB formatting (bold, italics, headings, centring), covers on the sleep screen, library by last read | working |
| Get books: Project Gutenberg (popular, newest, random, categories, search) | working |
| Get books: your own OPDS catalogue (Calibre and others) | working (with Calibre's content server) |
| Get books: send books and notes from a phone over Wi-Fi (QR code) | working |
| Search inside a book; dictionary (hold a word) | working |
| Pictures, footnotes and links in EPUBs; highlights saved as text files; reading stats and time left | working |
| Library shown as book covers (or as a list) | working |
| Library: find a book by title or author; sort by last read, title, author or newest | working |
| Reader: three fonts, line spacing, straight right edge, English hyphenation | working |
| Library: folders inside `books/`; delete a book, mark it finished, start over (hold it) | working |
| Paste an article on your phone and read it as a book | working |
| Notes; Minesweeper | working |
| Flashcards: Anki-style scheduling, Anki decks (.apkg) sent from a phone. **Text only: pictures and sound in a deck are not shown or played** | working |
| Flashcards made from words you look up | tested on a PC only so far |
| Desk display: clock, weather and your pictures | working |
| Front light (brightness and warmth) | working |
| USB file transfer (the SD card as a drive on your computer) and update from the SD card | working |
| Update over Wi-Fi from the latest GitHub release | working |
| Clock and month calendar | working |
| Dashboard: Wi-Fi, time sync, weather and 7-day forecast | working |
| Wi-Fi setup on the device (scan, pick, password keyboard) | working |
| Settings screen on the device, saved to `config.txt` | working |

How to use it, the controls and the settings file: [docs/APPS.md](docs/APPS.md).

## Installing (no PC tools needed)

1. Download `Metalio-E-Ink4-Plus.bin` from the [latest release](https://github.com/ryancarlmercer/metalio-eink4-plus-firmware/releases/latest),
   or build it (below) and rename `metalio-custom.bin` to exactly `Metalio-E-Ink4-Plus.bin`.
2. Copy it to the **root** (top folder) of the device's microSD card.
3. Restart the device. Stock says it found new firmware on the SD card: choose **Upgrade**.
   It installs into the second slot and boots it.
4. To go back to stock, choose **System > Boot stock firmware** in the menu. Before restarting, the custom firmware
   saves a copy of itself back to the SD card, so stock offers **Upgrade** (switch to custom) or
   **Cancel** (stay in stock) on every boot.

5. For the dictionary, copy [dictionary.txt](https://github.com/ryancarlmercer/metalio-eink4-plus-firmware/releases/download/v0.5.0/dictionary.txt) (13 MB) to the
   `custom` folder of the card. The custom firmware makes that folder the first time it runs.

**Note:** a stock network update also overwrites the second slot; repeat step 2 afterwards.
Stock in slot one is never modified by any of this.

**Make a full flash backup first** if you plan to do development over USB
(`python -m esptool --port COMx read-flash 0 0x1000000 backup.bin`). Keep it private: the `nvs`
partition inside it holds your Wi-Fi password and device tokens.

## Building

Needs **ESP-IDF v6.1.1** (with ESP32-S31 support).

```
idf.py set-target esp32s31
idf.py -DEPD_POWERED=1 -DEPD_V8=1 -DEPD_APP=1 build
```

The output is `build/metalio-custom.bin`. The other `-D` flags in `main/CMakeLists.txt` build the
bring-up and diagnostic programs that got the panel working; they're kept as reference
(see [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md)).

## Documentation

| File | What's in it |
|---|---|
| [docs/APPS.md](docs/APPS.md) | using the firmware: home menu, Books, Get books, Notes, Minesweeper, Clock, Dashboard, sleep, `config.txt` |
| [docs/HARDWARE.md](docs/HARDWARE.md) | chip, pin map, I²C devices, expander ports, buttons, touch, battery, RTC, the shared interrupt line, stock settings in NVS |
| [docs/DISPLAY.md](docs/DISPLAY.md) | how the e-ink panel is driven: power, timing, frame start, pixel format, greys, partial updates |
| [docs/DUAL-BOOT.md](docs/DUAL-BOOT.md) | flash layout, boot slots, the SD-card switch, and the approaches that don't work |
| [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md) | build flags, flashing over USB safely, capturing logs, read-only JTAG on stock |
| [docs/STOCK-FIRMWARE.md](docs/STOCK-FIRMWARE.md) | the stock firmware: public source, building it, what it can and can't do for us |
| [docs/LESSONS.md](docs/LESSONS.md) | the traps that cost the most time, in one place |

## Safety

- Development flashing only ever writes `ota_1` (0x580000) and one `otadata` sector. Never the bootloader,
  partition table, `ota_0`, `nvs`, fonts or resources. See [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md).
- The panel is driven with high voltage. The drive values here (VCOM, frame counts) are the ones measured on
  one unit; long or repeated over-driving can leave lasting ghosts. Firmware here keeps the panel powered
  only while it draws.
- The ESP32 ROM USB bootloader can't be overwritten, so a device can always be reflashed over USB.

## Licence

MIT, see [LICENSE](LICENSE). The stock firmware is © CloudZao and published by them under MIT at
<https://github.com/CloudZao/Metalio-E-INK4-Plus>; none of it is copied here.
The Lato typeface (`fonts/`, rendered into `main/fonts.c` by `tools/mkfont.py`) is by Łukasz Dziedzic,
under the SIL Open Font License 1.1 (`fonts/Lato-OFL.txt`). So are the reader's other two: Literata by The Literata Project
Authors (`fonts/Literata-OFL.txt`) and Atkinson Hyperlegible by the Braille Institute of America
(`fonts/AtkinsonHyperlegible-OFL.txt`).
The hyphenation patterns (`tools/hyph-en-us.tex`, turned into `main/hyph_en.c` by `tools/mkhyph.py`) are by Gerard D.C.
Kuiken and Donald Knuth, from [hyph-utf8](http://www.hyphenation.org/tex), under the notice at the top of both files.
The optional dictionary file, attached to the v0.5.0 release, is made by `tools/mkdict.py` from
[Open English WordNet](https://github.com/globalwordnet/english-wordnet) (CC BY 4.0), which is derived from
[Princeton WordNet](https://wordnet.princeton.edu); their notice is at the top of the file.
