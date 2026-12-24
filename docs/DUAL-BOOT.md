# Dual boot with the stock firmware

## Flash layout

16 MB flash. The partition table (at 0x8000) is the stock one and is never changed:

| Name | Offset | Size | Contents |
|---|---|---|---|
| nvs | 0x9000 | 16 KB | stock settings, incl. Wi-Fi password and cloud tokens |
| otadata | 0xd000 | 8 KB | which app slot boots |
| phy_init | 0xf000 | 4 KB | |
| model | 0x10000 | 400 KB | wake-word model (empty on our unit) |
| ota_0 | 0x80000 | 5 MB | **stock firmware** (≈5 MB, nearly full) |
| ota_1 | 0x580000 | 5 MB | **custom firmware** (empty from the factory) |
| resources | 0xa80000 | 400 KB | stock images |
| font_data | 0xae4000 | 5 MB | stock fonts |
| coredump | 0xfe4000 | 64 KB | |

Bootloader at 0x2000: plain ESP-IDF v6.1, no factory partition, **app rollback off**, no secure boot, no flash
encryption.

## How the bootloader picks a slot

`otadata` holds two 32-byte records, one per 4 KB sector. The bootloader takes the **valid record with the
highest sequence number** and boots slot `(seq − 1) % 2`. A record is valid when its CRC equals
`zlib.crc32(seq as 4 little-endian bytes, 0xffffffff)`. [`tools/otasel.py`](../tools/otasel.py) writes one,
always over the older sector, so the current choice survives if the write is interrupted.

## The working method: stock's own SD-card installer

Stock checks for `/sdcard/Metalio-E-Ink4-Plus.bin` at boot (`Application::TrySdCard`, in
`main/sysmgmt/update/firmware_update.cc` and `main/infra/ota/firmware_image.cc` of the stock source). If it's
there, it shows a dialog, and on **Upgrade** it:

1. checks only the image header magic, the app-description magic and ESP-IDF's normal image verification
   (no project-name or version check);
2. writes it to the next OTA slot, which is ota_1 while stock runs from ota_0;
3. selects ota_1 for boot, **deletes the file**, and reboots.

So any valid ESP32-S31 app image renamed to `Metalio-E-Ink4-Plus.bin` gets installed into ota_1 and booted,
and stock in ota_0 is untouched. Tested on stock v2.0.81 (the code was read in the public v2.0.94 source).

Going back: the custom firmware's **System > Boot stock firmware** entry writes otadata for ota_0 and resets the whole chip.

### Self-copy

Because stock deletes the file, the custom firmware puts it back. Before handing over to stock it
([`main/app_ui.inc`](../main/app_ui.inc), `sd_self_copy`):

1. verifies its own image in flash with `esp_image_verify` (to get the exact image length);
2. mounts the SD card with stock's settings (SDMMC slot 0, 4-bit, CLK 24, CMD 25, D0–D3 20–23, internal
   pull-ups);
3. writes `Metalio-E-Ink4-Plus.bin.part`, flushes, reads it back and compares it byte for byte with flash;
4. only then deletes any old `Metalio-E-Ink4-Plus.bin` and renames the new one into place;
5. unmounts and restarts into stock.

A 385 KB image takes about 0.4 s. If anything fails, it still boots stock and says so on screen.

Result: stock offers **Upgrade** (switch to custom, ~20 s) or **Cancel** (stay in stock, file kept) on every
boot.

### Limits

- Stock's **network update erases ota_1**. Copy the file to the card again afterwards.
- While the file is on the card, stock asks at every boot.

## Approaches that don't work (and why)

- **Custom firmware in ota_0, stock in ota_1, custom chains to stock.** Would work, but replaces stock where
  stock expects to be; stock's own updates would then overwrite *ours*. We never needed it.
- **Boot custom first and fall back to stock automatically.** Needs app rollback, which this bootloader has
  disabled. Without replacing the bootloader there's no "boot once" mechanism.
- **A launcher as a stock "app".** Stock runs ELF apps from SD (`/sdcard/metalio/e-ink/apps/<name>/`, API in
  `main/business/app_store/app_api.h`, ABI 1). The API has drawing, keys and refresh, but no reboot or
  boot-partition call, and the loader rejects imports outside the API.
- **Rebuilding stock from source and adding a menu entry.** It builds (see
  [STOCK-FIRMWARE.md](STOCK-FIRMWARE.md)), but the public source has the cloud endpoints blanked, so a rebuilt
  stock loses AI chat, the app store and network updates.
