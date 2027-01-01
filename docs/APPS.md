# Using the custom firmware

## Home menu

| Item | What it does |
|---|---|
| Books | the reader: plain text and EPUB |
| Get books | send books from your phone, or browse, search and download them from Project Gutenberg or your own OPDS catalogue, over Wi-Fi (see below) |
| Notes | short text notes, kept as `.txt` files on the card |
| Flashcards | Anki-style decks: a few new cards a day, and each card comes back when it is due (see below) |
| Minesweeper | three board sizes, with squares big enough for a finger |
| Clock | large clock, date and a month calendar |
| Desk display | large clock, date, weather and one of your sleep pictures, upright or on its side (see below) |
| Dashboard | Wi-Fi: current weather and a 7-day forecast |
| Sleep pictures | see or delete your own pictures for the sleep screen (see below) |
| Settings | change the settings below on the device; saved to `config.txt` |
| Front light | in Settings (and the reader menu): brightness and warmth. Tapping the title bar of the home screen turns the light on or off |
| USB file transfer | the SD card appears as a drive on your computer (copy books, `update.bin`, edit `config.txt`). Eject it on the computer, then press POWER |
| System > Update | looks for a new version over Wi-Fi, or installs `update.bin` from the top folder of the card (see below) |
| System > About | battery (charge, voltage, current, temperature, capacity, health, cycles, time to full, use per day and days left), firmware, time and time zone, SD card, memory. Tapping the battery at the top right of the home screen opens it too. VOL+ there opens the display test (grey levels, fonts) |
| System > Boot stock firmware | saves a copy of this firmware to the SD card, then restarts into stock (see [DUAL-BOOT.md](DUAL-BOOT.md)) |
| Power off | switches the device off (as stock does: TCA9555 P13 pulsed 15 times). Hold POWER to turn it on; it comes back to this firmware |

VOL+ and VOL− move the highlight, POWER opens it. Tapping an item opens it too.
The status line at the top shows the battery and the time.

## Controls

| | Next / down | Previous / up | Back |
|---|---|---|---|
| Buttons | VOL− | VOL+ | POWER (in apps) |
| Touch | tap the right two-thirds, or swipe left | tap the left third, or swipe right | |
| Keys printed below the screen | right key | middle key | left key |

## Books

Put `.txt` or `.epub` files in a `books` folder at the root of the SD card, or in folders inside it (up to three deep, as
Calibre makes them). UTF-8 is expected, and older Windows
(CP1252) files are read too. Long file names and accented letters are fine. If the folder is empty, the firmware
writes a short `Welcome.txt` that explains the controls.

- The library shows the books' covers, 9 per page, or a plain list, 10 per page. Those you have opened come first, the latest at the top, with how far
  you are (a percentage, or "Finished" once the last page has been shown); the rest follow by title. It holds
  120 books, and leaves out any whose folder and file name together are longer than 143 bytes.
- **Find / sort**, at the top of the library: find books by words in the title or the author's name (part of a word is
  enough; capitals and accents don't matter; HOME brings all books back), and put them in another order: last read first,
  by title (without The, A or An), by author's last name, or newest on the card first. It also switches between covers and
  the list. Authors come from the EPUBs, which are asked once; text files have none and come last. "Newest" is the order in
  which the firmware first saw the books, kept in `custom/library.txt`, because a file's own date is often older.
- Small covers are made (0.6 to 1.2 s each) the first time a page of the library is shown, without opening the books, and kept as
  `custom/epub/<...>.thm`. The page comes up at once with plain covers and is filled in row by row; you can go on using
  it meanwhile. Text files, and EPUBs without a usable cover, keep a plain one with the title on it (an empty `.thm`
  means "has none"; delete it to try again).
- Hold a finger on a book for its own page: open it, mark it as finished or not, start it over, see its reading stats,
  or delete it (asked twice). Deleting removes the file, its converted copy, bookmarks and position; highlights stay.
- The position in each book is saved in `custom/progress.txt` and restored when you reopen it
  ("offset<TAB>file name" lines, the book read last at the end; a `+` after the offset = read to the end).
- Page turns use a fast partial update (~0.6 s). Every `full_every` pages, the whole screen refreshes once
  with a short black flash to clear e-ink ghosting.

**EPUB.** The first time an EPUB is opened, it is converted to plain text (a few seconds; "Preparing this
book…") and saved in `custom/epub/` as `<file name>.<file size>.txt`; after that it opens at once. Chapters
come in reading (spine) order. Bold, italics, headings (larger and bold), centred and right-aligned text, block quotes
the line breaks of verse, pictures, and links within the book are kept; other styling is left out. The library shows each EPUB's own title (`dc:title`), read once and cached with its author and language in
`custom/epub/titles.txt`. Copy-protected (DRM) EPUBs can't be opened. Replacing a
book with a different file converts it again (the cache is keyed by size); delete `custom/epub/` to clear it.

How it works in internal RAM alone (the chip's 16 MB of PSRAM isn't turned on, see [HARDWARE.md](HARDWARE.md)): the zip's central directory is read from the card entry by entry,
chapters are inflated through a 32 KB window by the ROM's `tinfl_decompress`, and the XHTML is parsed byte by
byte as it comes out, so memory use stays near 92 KB whatever the book's size (see `main/epub.inc`). That is more than is free
with the library open or after Wi-Fi, so the conversion borrows the framebuffer's 208 KB; the e-ink panel keeps
showing "Preparing this book…" meanwhile. The chapter list is saved beside the text as `<...>.toc`
("offset<TAB>name" lines), the styles as `<...>.fmt` and the cover as `<...>.cov`; books converted by an older
version are converted once more to make them. Since pictures were added, that can shift the text by a few bytes;
the converter keeps a list of where, and moves the saved position and bookmarks to match (`ep_moved`).

**Pictures** (`main/pics.inc`). A picture is the character U+FFFC on a line of its own in the converted text. `.pic` has a
32-bit record for each: where it is in the text and in the zip, and its size, read from the first bytes of the file so that
pages can be laid out without decoding anything. A picture is decoded the first time a page with it is shown ("Preparing a
picture…"), with the code for covers and the framebuffer's memory, and kept in `.pix` for the next time. It is made as large
as fits, at most twice its own size. Hold a finger on one to see it on the whole screen, turned if it is wider than high.
JPEG and PNG only; ornaments under 100×48 pixels are left out, and a picture whose text alternative is a single capital (a
drawn first letter) becomes that letter.

**Links and footnotes** (`main/marks.inc`). Links to other places in the book are underlined. Tapping a footnote mark (a
number, `[12]`, `*`) opens the note in a box over the page, with a button to go there. Other links go straight to their
place. After that "Back" at the bottom left, or HOME, returns to the page you left; four page turns later it is dropped. The
links are in `.lnk`: records of three 32-bit words, the first and last byte of the link's text and its target.

**Styles** (`main/epub.inc`) are kept out of the text: `.fmt` is a list of 32-bit words, the text offset in the low
24 bits and the style from there on in the high 8. They come from the tags and from `font-weight`, `font-style` and
`text-align` in the book's style sheets, for selectors like `p`, `.it`, `p.center` and `.poem p`. The reader finds a
page's first word with a binary search in the file.

**Covers** (`main/cover.inc`): the picture the EPUB names as its cover (JPEG, baseline or progressive, or PNG) is
scaled to the screen's width and dithered to the 4 grey levels at conversion. Covers that use little of the
brightness range (cloth bindings, faded scans) are stretched first. It is decoded by rows in about 50 KB:
only the brightness, each 8×8 JPEG block turned directly into the size needed. A progressive JPEG's scans are
collected in a temporary file and added up; its refinement scans are skipped. Interlaced PNGs, CMYK JPEGs and GIFs aren't
supported.

Free books: Project Gutenberg's EPUB or "Plain Text UTF-8" downloads.

**Reader menu.** POWER, or a tap on the top strip of the page, opens a menu:

- Chapters (EPUB): the book's chapters with their position in percent, the current one marked. Tap one, or
  VOL+/VOL− and POWER, to go there. Names come from the EPUB's table of contents (NCX, else the EPUB 3 `nav`),
  and for a chapter without one, its first `h1`–`h3` heading.
- Search this book: type a word or a few words. Capitals, accents, curly quotes and line breaks don't matter. The
  results show the words around each place and its position in percent, starting at the one nearest your page;
  pick one to go there, where it is underlined.
- Dictionary: type a word to see its meaning (below).
- Text and page: how the text looks, with a sample of the page you're on under the choices. The page re-flows and
  keeps your place.
  - Font: Lato, Literata (a serif made for e-books) or Atkinson Hyperlegible (letters that are hard to mix up).
  - Text size (small, medium, large, extra large), line spacing (tight, normal, loose, very loose) and margins
    (narrow, normal, wide).
  - Right edge: straight or uneven. For a straight one the spaces of each line are widened, except in headings, centred
    text and a paragraph's last line.
  - Long words: split with a hyphen where a line would otherwise be left with a lot of space, or kept whole. The places
    come from TeX's patterns for American English (`main/hyph.h`, `tools/mkhyph.py`), so only books in English, or that
    don't say, are split. Never in headings, names in CAPITALS, words with an accent, or the last line of a page.
    Lines may also end after a dash between words.
- Page (in the same place): portrait, landscape with the printed keys on the left (device turned clockwise) or on the right, or
  "turns with the device": the accelerometer is read once a second while a book is open, with stock's
  thresholds (550 mg on one axis, 150 mg more than on the other), and the page turns after two equal readings.
  In landscape the page uses the full 1216-pixel width; taps (left third back, the rest forward, top strip for
  the menu) and swipes follow the rotation, and VOL+/VOL− still turn pages. The menu and its screens, the
  Sleeping screen and Powered off stay portrait. (Drawing works in view coordinates: `fb_px`/`fb_get`,
  partial-update rectangles and touch points are turned back into portrait in `gfx.inc` and `touch_poll`.)
- Go to: a bar with the position in percent, and −10 / −1 / +1 / +10 buttons.
- Add or remove a bookmark on the current page (a ribbon marks it at the top corner), and Bookmarks: a list
  with the start of each page; tap one to jump there, or its X to delete it. Bookmarks are kept in
  `custom/bookmarks.txt`.
- Highlights: the same kind of list (see below).
- Reading stats (see below).
- Front light, and Close the book. The HOME key below the screen also closes the book.

**Highlights.** Hold a finger on a word and choose "Highlight…" under its meaning. The sentence is selected; tap another word
to move the nearer end there, turn the page with the keys for a passage that goes on, or choose Paragraph. Save (or
POWER) keeps it, shaded on the page. Each book has its own list, `highlights/<book file name>.txt` on the card: plain text with
the position, the date and the passage, to read or copy on a computer. A highlight is at most 4000 bytes, a book at most 200.

**Reading stats** (`main/stats.inc`): time and pages for the book, the time left in the chapter and the book, and minutes a
day for the last two weeks. The page's footer shows the time left too (`read_left = 0` hides it). The estimate uses your own speed in this book, or in all books until it has
5 minutes to go by; pages turned within 4 seconds or left for over 3 minutes don't count towards it. A page left open counts
for 3 minutes at most. Kept in `custom/stats.txt`.

**Dictionary.** Hold a finger on a word for about half a second and a box shows its meaning; any tap or button closes
it, except its Highlight button. It needs `custom/dictionary.txt` on the card: download [dictionary.txt](https://github.com/ryancarlmercer/metalio-eink4-plus-firmware/releases/download/v0.5.0/dictionary.txt)
(13 MB, from the v0.5.0 release), or make it from [Open English WordNet](https://github.com/globalwordnet/english-wordnet)
with `tools/mkdict.py`. Regular endings
(cities, stopped, making) are worked out on the reader and irregular ones (went) are in the file. WordNet covers nouns,
verbs, adjectives and adverbs, so words like "the" and "of" aren't found. The file is sorted and looked up with a
binary search on the card, with no index in memory (`main/textfind.h`, `main/lookup.inc`); a look-up takes about 40 ms.
Copy the file to the `custom` folder with USB file transfer. The box turns with the device, like the page.

## Get books

Books over Wi-Fi (`main/gutenberg.inc`, `main/phone.inc`). The first screen asks where to look:

- **From your phone**: see below;
- **Most popular**, **Newest**, **Random**, **Categories** (24 of Gutenberg's bookshelves) and **Search**
  (title or author), all from Project Gutenberg;
- **My library**: your own OPDS catalogue, such as a Calibre content server on your network. In Calibre, choose
  Connect/share > Start Content server; it shows an address like `192.168.1.20:8080`. Type that in **My library's
  address** (with or without `http://`; `/opds` is added), or a catalogue's full address. Folders ("By author") open as lists.
  Catalogues that need a password aren't supported. Only books with an EPUB are listed.
  Tried with Calibre 9.21.

Lists show 8 books at a time; More > and < Back, a swipe or the keys below the screen page through them.
Picking a book shows its title and author; "Download and read" saves the EPUB to `books/` and opens it. A book
already on the card opens straight away. While a book is open the list waits on the card
(`custom/freebooks0.tmp`), so coming back needs no Wi-Fi.

- Every list is an OPDS (Atom) feed, parsed as it arrives; `<link rel="next">` gives the next page:
  `https://www.gutenberg.org/ebooks/search.opds/?sort_order=downloads` (or `release_date`, `random`),
  `?query=WORDS`, and `https://www.gutenberg.org/ebooks/bookshelf/NUMBER.opds?sort_order=downloads`.
- A Gutenberg entry has `<id>.../ebooks/NUMBER.opds</id>`, `<title>` and `<content>` (the author); the book is
  `https://www.gutenberg.org/cache/epub/NUMBER/pgNUMBER.epub`, saved as `Title (pgNUMBER).epub`. In other
  catalogues the book is the acquisition link of type `application/epub+zip`.
- The "Authors" and "Subjects" entries in Gutenberg's search results link to pages that are 404; skipped.
- gutendex.com (JSON) did not answer within 40 s, and Standard Ebooks' OPDS feed answers 401 (needs a login).
- Every fetch connects to Wi-Fi with the framebuffer given back (as the Dashboard does), so it takes a few
  seconds.

### From your phone

The reader joins your Wi-Fi and serves a small web page. Scan the QR code on its screen with a phone (or type the
address below it in any browser) on the **same Wi-Fi network**, choose EPUB or `.txt` files, paste an article, or type a note, and
send. An article (any text) becomes a `.txt` book in `books/Articles`, named by its title or first line. Press POWER or HOME on the reader when you're done; it also stops after 10 minutes without use. Then it lists
what arrived.

- It takes about 1 MB per second: an 11 MB book in 10 s, of which 2.5 s was the card.
- The screen can't change while books arrive, because Wi-Fi uses the framebuffer's memory. The phone shows the progress.
- Files are only ever added: one with the name of a book already on the card is refused, and nothing can be read or
  deleted from the phone.
- The address ends in a random 4-digit code, new each time; after 50 wrong guesses the page stops answering. It is
  plain HTTP, so others on the same network could see what is sent. Use it on a network you trust.
- Guest networks often keep devices apart, and then the page won't open.

## Notes

`main/notes.inc`. Notes are `.txt` files in the `notes` folder of the card, up to 4000 characters each, titled by their
first line. Tap in the text, or press VOL+/VOL−, to move the cursor. They are saved 5 seconds after the last key and
on leaving. The X beside a note asks before deleting it. Each key takes a screen update of about 0.6 s, so for
anything long, type it on a phone and send it with Get books > From your phone.

## Flashcards

A deck is studied the way Anki does it (`main/cards.inc`). A card shows its front; a tap, VOL− or POWER shows the answer, then
you choose **Again**, **Hard**, **Good** or **Easy**. Each button says when the card would come back. VOL+ is Again, VOL− and
POWER are Good. **Undo** takes back the last answer (so does the middle key below the screen), and **Set aside** puts a card away
until you bring it back from the "Done for today" screen, which also offers 10 more new cards.

**Pictures in a deck are not shown, and sound is not played.** Only the text of a card comes over, with "(picture)" where a
picture was, so decks built on pictures (flags, maps, anatomy) are of little use here.

**Getting decks**
- **Anki decks (.apkg)**, such as the free ones at ankiweb.net/shared/decks: download one on your phone, open **Get books > From
  your phone**, and choose it under Flashcards. The phone takes the cards out of it (`main/anki.js`) and sends only the text.
  Several cards from one note, cloze deletions and both the older and newer file formats are understood. Sound, pictures and your
  progress in Anki are not brought over; the page says how many cards have pictures or letters the reader can't show. The reader's fonts
  cover Western European languages only.
- **Text files** (.txt, .tsv, .csv): one card a line, the front, a tab, then the back. Send them the same way or copy them to the
  card's `cards` folder. Anki's "Notes in Plain Text" export is this too.
- **Words you look up** (*tested on a PC only so far*): hold a word while reading, then **Make a card** under its meaning. The front is the word and the
  sentence it was in. They collect in the deck "My words", one card a word. The Dictionary in the reader menu has the button too.

**The schedule** is Anki's classic one (SM-2) with its usual settings: 1 and 10 minutes while learning, then a day, then longer
and longer. The day starts at 4:00. The button under the decks sets how many new cards a day each deck gives (`cards_new` in
`config.txt`, 20 to begin with).

Progress is kept in `custom/cards`, apart from the decks, so a deck can be changed or sent again without losing it. A card is
recognised by Anki's id for it, or else by its front. A deck can be of any length, with up to 3000 cards started. **X** beside a deck
deletes it and its progress, after asking.

## Minesweeper

`main/mines.inc`, with the rules in `main/mines.h`. Easy is 7×9 squares (9 mines), Medium 8×11 (14), Hard 10×13 (25). The
Dig and Flag buttons, or VOL+/VOL−, choose what a tap does; holding a square always flags it. The first dig is never
a mine. POWER opens the menu. A game is kept while you use other screens, but not over a restart.

## Clock

Shows the time in large digits, with the weekday, the date and a month calendar. The device sleeps between
minutes and redraws only the time each minute (partial update), with a full refresh on the hour and when the
date changes. The time comes from the real-time clock, which stock and the Dashboard keep set.

## Desk display

For a reader on a stand (`main/desk.inc`): the time in large digits, the date, the weather with four days of forecast, and one of
your sleep pictures, another one every hour. It turns with the device, within a minute. Without pictures it shows this month's
calendar. VOL+ / VOL−, or a tap on the picture, shows another one; POWER or a tap elsewhere goes back.

The time changes every minute, and the device sleeps in between unless the front light is on. The weather is fetched as often as the
Dashboard's (`refresh`), with the same location. Fetching it uses Wi-Fi, so for all day long keep the device on a charger.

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

## After a crash

A crash, or an error the firmware can't recover from, restarts this firmware. Three in a row, each within a
minute of starting, hand over to stock. "Boot stock firmware" and installing an update also go to stock.
Going to stock resets the whole chip with the LP watchdog (`restart_into_stock` in `main/app_ui.inc`), because
after a plain `esp_restart()` stock sometimes can't start its PSRAM ([LESSONS.md](LESSONS.md), 18).

## Updating

**Update > Check over Wi-Fi** asks GitHub for this project's latest release, shows its version beside the one
installed, and downloads it if you say so. The file goes to `custom/update-wifi.bin`; it is read back from the
card and compared with the size and SHA-256 GitHub gives for it, then installed as below. It only looks when you
ask; there is no check in the background. The code is in `main/update.inc`, and the reader for GitHub's answer in
`main/release.h` (plain C, so it can be tested on a computer). A fork needs its own address in `UPD_API`.

**Update > Install from SD card** is for a file of your own. Put the new `metalio-custom.bin`, renamed to
`update.bin`, in the top folder of the SD card (USB file transfer is the easy way). It shows what it found (name, version, build date, and whether it's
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
screen is saved to the card and the cover of the book you read last is shown, with its title, how far you are and
the battery. Without a cover (a `.txt` book, or an EPUB that has none), or with `sleep_screen = 2`, it is a plain
"Sleeping" screen. Any button or a touch wakes it, and the saved
screen comes back about a second later. The press or touch that woke it is ignored. The Clock and the
Dashboard wake on their own timers and keep their own screens.

**Your own sleep pictures** (`main/sleeppic.inc`; `sleep_screen = 3`, or **Settings > While asleep, show > My pictures**).
Put JPEG or PNG files in the card's `sleep` folder; every sleep shows another one, at random. Or send them with **Get books >
From your phone**, which crops them to the screen first and switches this setting on. A picture fills the screen if that cuts
off less than a third of it; others are shown whole on white. 684 x 1216 pixels fits exactly. The first time a picture is
chosen it is converted to 4 greys, which delays that sleep a little (a press meanwhile wakes the device); the result is kept
in `custom/sleep`. With no usable picture in the folder, the book's cover is shown.

**Sleep pictures** on the home menu (also in Settings) shows them all as small previews, nine on a page, and converts new ones there so that the next
sleep starts at once (about 6 seconds each). Tap one (or POWER) to see it on the whole screen; VOL+ / VOL- or a swipe goes to
the one before or after it. **Delete picture** asks first, then removes the file from the card.

The USB serial port stops working during light sleep. After any sleep longer than 2 s the firmware reconnects
it (GPIO36 switch low for 300 ms, then high, and a USB PHY reset), so the computer sees the COM port drop and
come back and flashing works again without a restart.

**Connected to a computer**, the device stays awake: no sleep screen and no automatic power-off, so flashing and
logs keep working. With **Settings > When connected to a computer > Sleep and power off as usual** (`usb_sleep = 1`)
it sleeps there too; wake it with a button before flashing. The Clock and the Dashboard stay awake on a computer
either way, or the COM port would drop at every update. A plain charger never keeps it awake.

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
Each change applies at once and is saved to `config.txt` on the card, keeping its comments. Done (or the left key below the screen) leaves. Everything can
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
| `usb_sleep` | 0 | 1 = also sleep and power off while connected to a computer |
| `cards_new` | 20 | new flashcards a day in each deck |
| `off_after` | 60 | minutes without input before powering off (15, 30, 60, 120, 240); 0 = never |
| `sleep_screen` | 1 | while asleep, show the cover of the book you're reading (1), your own pictures (3), a plain "Sleeping" screen (2) or the last screen (0) |
| `light` | 0 | front light brightness, 0–100 (0 = off) |
| `light_warmth` | 50 | 0 = all cool LEDs, 100 = all warm, 50 = both fully |
| `library` | covers | Books shows covers (`covers`) or a list (`list`) |
| `lib_sort` | recent | order of the books: `recent` (last read first), `title`, `author`, `added` (newest first) |
| `read_font` | lato | reader font: `lato`, `literata`, `atkinson` |
| `read_size` | m | reader text size: `s`, `m`, `l`, `xl` |
| `read_margins` | normal | reader margins: `narrow`, `normal`, `wide` |
| `read_spacing` | normal | reader line spacing: `tight`, `normal`, `loose`, `wide` (very loose) |
| `read_align` | justify | right edge of the text: straight (`justify`) or uneven (`left`) |
| `read_hyphen` | 1 | long English words may be split at the end of a line (1) or not (0) |
| `read_left` | 1 | show the time left in the chapter at the bottom of the page (config.txt only) |
| `read_orient` | portrait | reader page: `portrait`, `left` (landscape, keys on the left), `right`, `auto` (turns with the device) |
| `opds_url` | none | address of your own OPDS catalogue, for Get books > My library |
| `vcom` | 1200 | screen voltage (VCOM) in mV: 1200, 1600 or 2000, the levels of stock's "Black depth"; anything else counts as 1200. Not shown to reduce the greying of white areas; changes how dark blacks and greys look |
| `title` | Custom firmware | the title at the top of the home screen (Settings has a keyboard for it) |

Other files the firmware keeps in `custom/`: `progress.txt` (reading positions), `bookmarks.txt` (byte offset and book name per line), `stats.txt` (reading time per day and book), `screen.bin` (the screen
saved during sleep) and `log.txt` (a short log of start-ups, sleeps, wakes and inputs, for debugging what
happens while USB is down).
