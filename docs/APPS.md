# Using the custom firmware

## Home menu

| Item | What it does |
|---|---|
| Books | the plain-text reader |
| Clock | large clock, date and a month calendar |
| Dashboard | Wi-Fi: current weather and a 7-day forecast |
| Settings | change the settings below on the device; saved to `config.txt` |
| USB file transfer | the SD card appears as a drive on your computer (copy books, `update.bin`, edit `config.txt`). Eject it on the computer, then press POWER |
| Update from SD card | installs `update.bin` from the top folder of the card (see below) |
| About | firmware, battery, time and time zone, SD card, memory. VOL+ there opens the display test (grey levels, fonts) |
| Power off | switches the device off (as stock does: TCA9555 P13 pulsed 15 times). Hold POWER to turn it on; it comes back to this firmware |
| Boot stock firmware | saves a copy of this firmware to the SD card, then restarts into stock (see [DUAL-BOOT.md](DUAL-BOOT.md)) |

VOL+ and VOL− move the highlight, POWER opens it. Tapping an item opens it too.
The status line at the top shows the battery and the time.

## Controls

| | Next / down | Previous / up | Back |
|---|---|---|---|
| Buttons | VOL− | VOL+ | POWER (in apps) |
| Touch | tap the right two-thirds, or swipe left | tap the left third, or swipe right | |
| Keys printed below the screen | right key | middle key | left key |

## Books

Put `.txt` files in a `books` folder at the root of the SD card. UTF-8 is expected, and older Windows
(CP1252) files are read too. Long file names and accented letters are fine. If the folder is empty, the firmware
writes a short `Welcome.txt` that explains the controls.

- The library lists the books, 10 per page.
- The position in each book is saved in `custom/progress.txt` and restored when you reopen it.
- Page turns use a fast partial update (~0.6 s). Every `full_every` pages, the whole screen refreshes once
  with a short black flash to clear e-ink ghosting.

Free books: Project Gutenberg's "Plain Text UTF-8" downloads.

## Clock

Shows the time in large digits, with the weekday, the date and a month calendar. The device sleeps between
minutes and redraws only the time each minute (partial update), with a full refresh on the hour and when the
date changes. The time comes from the real-time clock, which stock and the Dashboard keep set.

## Dashboard

Turns Wi-Fi on, using the networks **saved by stock** (it reads them, read-only), and then:

1. sets the clock from NTP and writes it to the real-time clock;
2. fetches the weather from Open-Meteo (no account or key) for the location in Settings.

Then Wi-Fi goes off again. The screen shows the current temperature, conditions and wind, and a 7-day forecast
with highs, lows and the chance of rain. It refreshes every `refresh` minutes (at least 5) and sleeps in between.
VOL+ refreshes now, POWER goes back.

(An iCal calendar was tried and removed. Older builds read an `ics` setting; this one deletes that line from
`config.txt` at start-up so the private link doesn't stay on the card.)

## Updating

Put the new `metalio-custom.bin`, renamed to `update.bin`, in the top folder of the SD card (USB file transfer
is the easy way). **Update from SD card** shows what it found (name, version, build date, and whether it's
the version already installed) and asks before going on. A running program can't overwrite its own flash
slot, and the other slot is stock's, so the install is done by stock: the file is renamed to
`Metalio-E-Ink4-Plus.bin`, the device restarts into stock, you choose **Upgrade**, and stock writes it into
the second slot and starts it.

## USB file transfer

Shares the SD card with a computer over the USB cable, like stock's Cloud > USB panel. The board has an
analog switch on GPIO36 that connects the USB-C data lines either to the chip's USB-Serial/JTAG (the COM
port; GPIO36 high) or to its high-speed USB controller (GPIO36 low), which TinyUSB runs as a mass-storage
device. While the drive is shown the COM port is gone, and the firmware can't use the card. Eject the drive
on the computer before pressing POWER.

## Sleep

After `sleep_after` seconds without input, the device light-sleeps. With `sleep_screen = 1`, the current
screen is saved to the card and a "Sleeping" screen is shown. Any button or a touch wakes it, and the saved
screen comes back about a second later. The press or touch that woke it is ignored. The Clock and the
Dashboard wake on their own timers and keep their own screens.

While asleep, the USB serial port stops working, so the device doesn't sleep while it's connected to a
computer (USB data, not just a charger). On a charger or battery it sleeps as usual.

## Settings

**On the device:** Settings on the home menu lists each setting with its current value. VOL+ and VOL− move,
and POWER or a tap steps to the next value. Weather location opens a number pad for latitude and longitude.
Done (or the left key below the screen) saves to `config.txt` on the card, keeping its comments. Everything can
be set on the device.

**In `custom/config.txt` on the SD card:** written with comments on first start. Lines are `key = value`, and `#` starts a comment.

| Key | Default | Meaning |
|---|---|---|
| `tz` | stock's UTC offset | POSIX time zone, e.g. `EST5EDT,M3.2.0,M11.1.0`, `GMT0BST,M3.5.0/1,M10.5.0`. Gives daylight saving, which stock's offset doesn't. |
| `clock24` | 1 | 24-hour (1) or 12-hour (0) clock |
| `week_start` | 1 | first day of the calendar week: 1 = Monday, 0 = Sunday |
| `lat`, `lon` | none | location for the weather |
| `units` | c | `c` (°C, km/h) or `f` (°F, mph) |
| `refresh` | 30 | minutes between Dashboard refreshes |
| `full_every` | 8 | reader page turns between full refreshes |
| `sleep_after` | 60 | seconds without input before sleeping; 0 = never |
| `sleep_screen` | 1 | show the "Sleeping" screen (1) or leave the last screen up (0) |
| `title` | Custom firmware | the title at the top of the home screen (Settings has a keyboard for it) |

Other files the firmware keeps in `custom/`: `progress.txt` (reading positions), `screen.bin` (the screen
saved during sleep) and `log.txt` (a short log of start-ups, sleeps, wakes and inputs, for debugging what
happens while USB is down).
