# The stock firmware

- Installed on our unit: **v2.0.81**, built 2026-11-18 with ESP-IDF v6.1, about 5038 KB in the 5120 KB slot.
- It's based on the open-source [xiaozhi-esp32](https://github.com/78/xiaozhi-esp32) assistant firmware,
  with LVGL for the UI and [epdiy](https://github.com/vroland/epdiy) for the panel.
- **Source is public**, MIT licence: <https://github.com/CloudZao/Metalio-E-INK4-Plus> (v2.0.94 at the time).
  Board pins are in `main/boards/metalio-e-ink4-plus/config.h`.
  ([CloudZao/MetalioClaw4](https://github.com/CloudZao/MetalioClaw4) is a different device, ESP32-P4.)

## Building it

- Needs **ESP-IDF v6.1 exactly**. v6.1.1 fails on `gdma_get_alignment_constraints`.
- Apply the repository's `patches/esp-idf/sdmmc-preserve-write-error.patch` to that ESP-IDF copy.
- The ESP-IDF Python environment needs `Pillow`, `numpy`, `qoi-conv` and `packaging`.
- `python tools/firmware/build_board.py 470 --build-dir <dir>` gives `Metalio-E-Ink4-Plus.bin`
  (v2.0.94: 5,190,960 bytes, 51 KB free in the slot).

There's no v2.0.81 commit (history goes v2.0.80 → v2.0.82), and the build's bootloader differs from the one on
the device. The **cloud endpoints are blank** in the public source, so a self-built stock has no AI chat, app
store or network OTA.

## Things stock does that matter to us

- **Wi-Fi credentials** live in stock's `nvs` partition. Custom firmware can read them at run time (the plan for
  the dashboard), so the password never has to be typed or stored anywhere else.
- **SD firmware install** at boot: see [DUAL-BOOT.md](DUAL-BOOT.md).
- **USB mass-storage mode** in its settings shows the SD card to a PC.
- It **sleeps** when idle and drops off USB: wake it with a button before flashing over USB.
- On boot it logs its key map: `MetalioKeys: ... P1=0xB7` (all keys up).
- Its AI websocket server and OTA URL are settings in NVS, so the assistant can be pointed at a self-hosted
  [xiaozhi server](https://github.com/xinnan-tech/xiaozhi-esp32-server) without changing firmware.
