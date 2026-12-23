# Using the custom firmware

## Home menu

| Item | What it does |
|---|---|
| Books | the reader: plain text and EPUB |
| Free books | browse, search and download books from Project Gutenberg over Wi-Fi (see below) |
| Clock | large clock, date and a month calendar |
| Dashboard | Wi-Fi: current weather and a 7-day forecast |
| Settings | change the settings below on the device; saved to `config.txt` |
| Front light | in Settings (and the reader menu): brightness and warmth. Tapping the title bar of the home screen turns the light on or off |
| USB file transfer | the SD card appears as a drive on your computer (copy books, `update.bin`, edit `config.txt`). Eject it on the computer, then press POWER |
| Update from SD card | installs `update.bin` from the top folder of the card (see below) |
| About | battery (charge, voltage, current, temperature, capacity, health, cycles, time to full, use per day and days left), firmware, time and time zone, SD card, memory. Tapping the battery at the top right of the home screen opens it too. VOL+ there opens the display test (grey levels, fonts) |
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

Put `.txt` or `.epub` files in a `books` folder at the root of the SD card. UTF-8 is expected, and older Windows
(CP1252) files are read too. Long file names and accented letters are fine. If the folder is empty, the firmware
writes a short `Welcome.txt` that explains the controls.

- The library lists the books, 10 per page.
- The position in each book is saved in `custom/progress.txt` and restored when you reopen it.
- Page turns use a fast partial update (~0.6 s). Every `full_every` pages, the whole screen refreshes once
  with a short black flash to clear e-ink ghosting.

**EPUB.** The first time an EPUB is opened, it is converted to plain text (a few seconds; "Preparing this
book…") and saved in `custom/epub/` as `<file name>.<file size>.txt`; after that it opens at once. Chapters
come in reading (spine) order, paragraphs and headings keep their breaks, and images, styles and links are
left out. The library shows each EPUB's own title (`dc:title`), read once and cached in
`custom/epub/titles.txt`, and is sorted by title. Copy-protected (DRM) EPUBs can't be opened. Replacing a
book with a different file converts it again (the cache is keyed by size); delete `custom/epub/` to clear it.

How it works with no PSRAM in use: the zip's central directory is read from the card entry by entry,
chapters are inflated through a 32 KB window by the ROM's `tinfl_decompress`, and the XHTML is parsed byte by
byte as it comes out, so memory use stays near 75 KB whatever the book's size (see `main/epub.inc`).

Free books: Project Gutenberg's EPUB or "Plain Text UTF-8" downloads.

**Reader menu.** POWER, or a tap on the top strip of the page, opens a menu:

- Text size (small, medium, large, extra large) and margins (narrow, normal, wide). The page re-flows and
  keeps your place.
- Page: portrait, or landscape with the printed keys on the left (device turned clockwise) or on the right.
  In landscape the page uses the full 1216-pixel width; taps (left third back, the rest forward, top strip for
  the menu) and swipes follow the rotation, and VOL+/VOL− still turn pages. The menu and its screens, the
  Sleeping screen and Powered off stay portrait. (Drawing works in view coordinates: `fb_px`/`fb_get`,
  partial-update rectangles and touch points are turned back into portrait in `gfx.inc` and `touch_poll`.)
- Go to: a bar with the position in percent, and −10 / −1 / +1 / +10 buttons.
- Add or remove a bookmark on the current page (a ribbon marks it at the top corner), and Bookmarks: a list
  with the start of each page; tap one to jump there, or its X to delete it. Bookmarks are kept in
  `custom/bookmarks.txt`.
- Front light, and Close the book. The HOME key below the screen also closes the book.

## Free books

Project Gutenberg's free books over Wi-Fi (`main/gutenberg.inc`). It opens on the most popular books; Search
(top right) takes a title or author (saving it empty goes back to the popular list). More > and < Back, a
swipe or the keys below the screen page through 8 at a time, fetching the next 25 when needed. Picking a book
shows its title and author; "Download and read" saves the EPUB without images to `books/Title (pgNUMBER).epub`
and opens it. A book already on the card opens straight away.

- Lists come from Gutenberg's OPDS catalogue, `https://www.gutenberg.org/ebooks/search.opds/?sort_order=downloads`
  or `?query=WORDS`, with `&start_index=N` (25 a page, under 60 KB, answers in under a second). Each `<entry>`
  has `<id>.../ebooks/NUMBER.opds</id>`, `<title>` and `<content>` (the author); entries whose id is not a book
  number (search results start with "Authors" and "Subjects") are skipped. It is parsed as it arrives.
- gutendex.com (JSON) was tried first and did not answer within 40 s.
- The book is `https://www.gutenberg.org/cache/epub/NUMBER/pgNUMBER.epub`, streamed to the card.
- Every fetch connects to Wi-Fi with the framebuffer given back (as the Dashboard does), so each page of the
  list takes a few seconds.

## Clock

Shows the time in large digits, with the weekday, the date and a month calendar. The device sleeps between
minutes and redraws only the time each minute (partial update), with a full refresh on the hour and when the
date changes. The time comes from the real-time clock, which stock and the Dashboard keep set.

## Dashboard

Turns Wi-Fi on, trying the networks set up here first (Settings > Wi-Fi network), then those **saved by
stock** (it reads them, read-only), and then:

1. sets the clock from NTP and writes it to the real-time clock;
2. fetches the weather from Open-Meteo (no account or key) for the location in Settings.

Then Wi-Fi goes off again. The screen shows the current temperature, conditions and wind, and a 7-day forecast
with highs, lows and the chance of rain. It refreshes every `refresh` minutes (at least 5) and sleeps in between.
VOL+ refreshes now, POWER goes back.

**Wi-Fi network** (in Settings) scans and lists the networks in range, strongest first, with signal bars
and a "lock" on secured ones. Tap one, type its password (filled in if this firmware or stock already knows
it), and Save: the device tests the connection, sets the clock while it's on, and saves the network to
`custom/wifi.txt` on the card ("name<TAB>password" lines, most recent first, up to 6). The password is kept in
plain text there, as stock keeps its own copy unencrypted in its settings, so delete that file before giving
the card to someone. Wi-Fi needs the framebuffer's RAM, so the screen is drawn before and after each scan or
test, never during.

The on-screen keyboard (title, passwords) has Shift (one capital), **#+=** for symbols, Space and Delete; it
takes up to 63 characters and shows the end of long text.

(An iCal calendar was tried and removed. Older builds read an `ics` setting; this one deletes that line from
`config.txt` at start-up so the private link doesn't stay on the card.)

## Updating

Put the new `metalio-custom.bin`, renamed to `update.bin`, in the top folder of the SD card (USB file transfer
is the easy way). **Update from SD card** shows what it found (name, version, build date, and whether it's
the version already installed) and asks before going on. A running program can't overwrite its own flash
slot, and the other slot is stock's, so the install is done by stock: the file is renamed to
`Metalio-E-Ink4-Plus.bin`, the device restarts into stock, you choose **Upgrade**, and stock writes it into
the second slot and starts it.

Stock offers that same Upgrade at every start-up while a `Metalio-E-Ink4-Plus.bin` is on the card. If that
file is an older build than the one running (say this one was flashed over USB), accepting the prompt would
quietly put the old build back. So at start-up this firmware replaces an older copy with itself; a newer
copy (a staged update) is left alone.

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

The USB serial port stops working during light sleep. After any sleep longer than 2 s the firmware reconnects
it (GPIO36 switch low for 300 ms, then high, and a USB PHY reset), so the computer sees the COM port drop and
come back and flashing works again without a restart. The device also stays awake while a program holds the
COM port open; Windows suspends a port nobody has open, so plugged in alone is not enough to keep it awake.
The front light is switched off during sleep, and a timed wait with the light on stays awake instead.

**Auto power-off.** After `off_after` minutes without a button press or touch (default 60), the sleeping
device wakes on a timer and switches itself off, showing "Powered off". Hold POWER to start it again; it
comes back to this firmware. The Clock and the Dashboard never power off. On USB or charger power the power
chip may keep it on; then it shows "Still on" and doesn't try again until the next input.

**Battery use.** Around each sleep (at most every 15 minutes) the firmware adds a line to
`custom/battery.csv`: unix time, percent, mV, mA. About uses the log since the last charge (at least 2 hours
of it) to show the percent used per day and the days left at that rate.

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
| `week_start` | 1 | first day of the calendar week: 1 = Monday, 0 = Sunday (config.txt only) |
| `lat`, `lon` | none | location for the weather |
| `units` | c | `c` (°C, km/h) or `f` (°F, mph) |
| `refresh` | 30 | minutes between Dashboard refreshes |
| `full_every` | 8 | reader page turns between full refreshes |
| `sleep_after` | 60 | seconds without input before sleeping; 0 = never |
| `off_after` | 60 | minutes without input before powering off (15, 30, 60, 120, 240); 0 = never |
| `sleep_screen` | 1 | show the "Sleeping" screen (1) or leave the last screen up (0) |
| `light` | 0 | front light brightness, 0–100 (0 = off) |
| `light_warmth` | 50 | 0 = all cool LEDs, 100 = all warm, 50 = both fully |
| `read_size` | m | reader text size: `s`, `m`, `l`, `xl` |
| `read_margins` | normal | reader margins: `narrow`, `normal`, `wide` |
| `read_orient` | portrait | reader page: `portrait`, `left` (landscape, keys on the left), `right` |
| `title` | Custom firmware | the title at the top of the home screen (Settings has a keyboard for it) |

Other files the firmware keeps in `custom/`: `progress.txt` (reading positions), `bookmarks.txt` (byte offset and book name per line), `screen.bin` (the screen
saved during sleep) and `log.txt` (a short log of start-ups, sleeps, wakes and inputs, for debugging what
happens while USB is down).
