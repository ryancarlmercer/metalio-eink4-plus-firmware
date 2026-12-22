# Lessons: what cost the most time

In rough order of how long each took to find. Details are in the other docs.

1. **Flash ran uncached.** The stock bootloader locks the PMA entry ESP-IDF v6.1.1 uses for flash caching;
   code ran ~290× slower with no error anywhere. Our first panel tests "faded" the screen instead of drawing.
   Measure clock and flash speed first ([DISPLAY.md §0](DISPLAY.md)).
2. **Full-width grey bands came from two different causes**, both looking like timing:
   - a row callback too slow for the bounce buffer (fix: prerender, plain copy, log fill times);
   - the frame start: gate clock not started the way the panel expects. v1–v7 got everything else right and
     still banded. Copying stock's free-running CKV start, LCD first, 21.0 µs lead, fixed it.
3. **RMT loop mode silently off with channel divider 1** on the S31. Four runs.
4. **Pixel order inside a byte is mirrored.** Hidden for days because every test pattern had edges on multiples
   of 4. Make test patterns with odd positions early.
5. **Greys saturate fast.** 8–10 frames is full black; our first grey ladder used 15–120 frames and looked
   uniform. Calibrate from 1 frame up.
6. **TPS65185 ENABLE = 0x3F** after power-good, or the panel's driver chips have no supply.
7. **USB force-download flag** after `--after no-reset` meant "no output" from apps that never ran.
8. **Stock sleeps** and the COM port disappears; wake the device before flashing.
9. Read stock **live over JTAG without halting** when unsure what a register should be: it's faster than
   guessing and changes nothing on the device.
10. **Look for public source before reverse-engineering.** Stock's source turned out to be public (MIT) after
    we'd decoded its frame start from machine code.

## Method that worked

- Check every new driver with the panel power **off** first (frame time, rows filled, CKV pulse count),
  then do short powered runs with a watchdog and power-off on every path.
- Each test build returns the boot slot to stock at start-up, so any failure lands in stock.
- Photograph the screen after each powered test and compare with what the pattern should be.
