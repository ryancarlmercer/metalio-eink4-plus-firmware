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

11. **The button interrupt line is shared with the accelerometer**, which stock leaves latching a "moved"
    interrupt. Once the device was picked up, GPIO2 stayed low with the button inputs idle, so the firmware
    never slept, or woke at once and kept falling back asleep. The board config in stock's source
    (`boards/metalio-e-ink4-plus/config.h`) said so in a comment. Read the board config for every pin you use.
12. **USB is dead after light sleep.** The COM port stays listed but every open fails. Logs stop at the first
    sleep, and flashing needs a restart into stock first. Log to the SD card for anything after a sleep.
    "Don't sleep while USB is connected" didn't hold: Windows suspends a COM port no program has open, and
    the charger can't tell a computer from a wall plug. The fix was to flip the GPIO36 USB switch after each
    wake, so the port reconnects.
15. Opening the COM port with .NET `SerialPort` (DTR and RTS off) still reset the chip. To watch a running device without
    restarting it, use pyserial and set `dtr = False` and `rts = False` *before* `open()` (as `listen.py` does
    before its deliberate reset pulse).
13. **Waking is not the same as reading the input.** Going straight back to sleep when the first poll after a
    wake finds nothing made waking take 2–6 s (10–15 wake/sleep cycles). Stay awake a few seconds after a wake.
14. A C string like `"\xE2\x80\x9CBut"` is wrong: the hex escape swallows the following hex digits (`B`).
    End the literal after the escape (`"\xE2\x80\x9C" "But"`).
16. **Don't give picolibc a buffer with `setvbuf()`.** ESP-IDF 6 uses picolibc; writing an EPUB's text through
    a static 4 KB buffer given to `setvbuf()` wrote past it, into the variable after it (the read-only copy of
    stock's NVS partition). It crashed only later, at the next NVS read (Wi-Fi), with the letter "A" as a
    pointer. Buffer output yourself.
17. **Switch Wi-Fi off in order.** `esp_wifi_disconnect()` then `esp_wifi_deinit()` crashed now and then: the
    disconnect event makes lwIP release the DHCP lease from its own task, after the driver was freed (a load
    fault in `wifi_transmit_wrap`). Call `esp_netif_dhcpc_stop()` first, wait for the disconnect event, then
    stop and deinit (and `esp_netif_dhcpc_start()` again before the next connect).
18. **Stock can fail to start after a software restart.** Twice, stock logged "PSRAM chip is not connected",
    aborted and kept restarting until the device was switched off and on: once after a panic, once after an
    ordinary `esp_restart()`. Both came after Wi-Fi use; other plain restarts were fine, and the cause wasn't
    found. Resetting the whole chip instead (LP watchdog, `WDT_STAGE_ACTION_RESET_RTC`) started stock normally the
    one time it has been tried after Wi-Fi. And a crash now restarts this firmware, not stock.
19. **Free memory isn't usable memory.** After Wi-Fi 298 KB was free, but in pieces of 31 KB at most, so a
    framebuffer in six 35 KB pieces couldn't be allocated. It is now 36 pieces of 19 rows, and a 72 KB block is
    held while Wi-Fi runs and freed afterwards, which leaves a 74–80 KB piece. Log the largest free block, not
    just the total.
20. **Add up what a feature needs against what is free when it runs**, not at start-up. "Not enough memory" on
    some EPUBs had nothing to do with those books: converting takes 92 KB, and the open library had taken 23 KB.
    An e-ink panel keeps its picture without a framebuffer, so its 208 KB can be lent out.
21. **Test a start from a real power-off, not only resets.** A reset leaves the TCA9555 as stock set it up; cutting
    the power puts it back to all inputs (`cfg=0xff`). Up to v0.3.0 the custom firmware refused to touch panel power
    in that state, stopped three times and handed over to stock. It now sets the expander up itself, writing the
    output levels before the directions (the latches start high, which would switch panel power on).
22. **Check who woke you.** Asleep inside a book with auto-rotate on, the device woke 5 ms later through GPIO2 with
    no button pressed: the accelerometer was still measuring, and it shares that line. The firmware now stops it
    during sleep, and goes back to sleep after a wake with no button down and no touch.
23. **A button can be down when you start.** After a power-off, POWER is still held as the firmware starts. Taking
    that reading as the idle level turned letting go into a press, which opened the first menu item.
24. **"Slow hardware" can be a default.** Books sent over Wi-Fi crawled. The log showed the radio asleep for half the
    session (ESP-IDF's default modem power saving), and lwIP's receive window was the default 5760 bytes, so the
    sender kept waiting. With `esp_wifi_set_ps(WIFI_PS_NONE)`, a 17280-byte window and 16 KB writes to the card
    (`write()`, not `fwrite()`), 11.2 MB took 10.3 s, 2.5 s of it on the card. The three were changed together, so how much
    each one gave isn't known.

## Method that worked

- Check every new driver with the panel power **off** first (frame time, rows filled, CKV pulse count),
  then do short powered runs with a watchdog and power-off on every path.
- The early test builds returned the boot slot to stock at start-up, so any failure landed in stock (but see 18).
- Photograph the screen after each powered test and compare with what the pattern should be.
