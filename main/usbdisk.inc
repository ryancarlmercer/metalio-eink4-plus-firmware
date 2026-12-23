/* USB file transfer: the SD card shows up on a computer as a USB drive, as stock's Cloud > USB panel does.
 *
 * The board's USB-C data lines go through an analog switch on GPIO36: high = the chip's USB-Serial/JTAG
 * (the COM port used for logs and flashing), low = the high-speed USB OTG controller (UTMI PHY), which
 * TinyUSB drives as a mass-storage device. Stock's sequence (usb_virtual_disk.cc) is followed: our own FAT
 * mount goes away first, TinyUSB gets the raw card, the device soft-disconnects, the switch flips, and it
 * connects. Leaving reverses it and remounts the card here. The COM port is gone while the drive is shown.
 * Included from app_ui.inc. */
#include "tinyusb.h"
#include "tinyusb_default_config.h"
#include "tinyusb_msc.h"
#include "hal/usb_serial_jtag_ll.h"
#include "driver/sdmmc_host.h"

#define PIN_USB_SWITCH 36

static void usb_route(bool to_usj)
{
    gpio_set_level(PIN_USB_SWITCH, to_usj ? 1 : 0);          /* level first, then output: no glitch on the bus */
    gpio_set_direction(PIN_USB_SWITCH, GPIO_MODE_OUTPUT);
    gpio_set_level(PIN_USB_SWITCH, to_usj ? 1 : 0);
}

static void draw_usb_screen(const char *l1, const char *l2, const char *l3)
{
    draw_header("USB file transfer");
    font_text_c(&font_body, SCR_W / 2, 470, l1, 3);
    if (l2) font_text_c(&font_body, SCR_W / 2, 530, l2, 3);
    if (l3) font_text_c(&font_small, SCR_W / 2, 610, l3, 2);
    draw_footer("POWER: stop");
}

static void app_usb_disk(void)
{
    esp_err_t err = ESP_OK;
    const char *fail = NULL;
    sdmmc_card_t *card = NULL;
    tinyusb_msc_storage_handle_t storage = NULL;
    bool tusb = false, msc = false, host = false;

    draw_usb_screen("Starting...", NULL, NULL);
    show_full();
    if (s_fatal != ESP_OK) return;

    /* 1. our FAT mount off; the card raw for TinyUSB */
    sd_unmount();
    sdmmc_host_t sh = SDMMC_HOST_DEFAULT();
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.clk = GPIO_NUM_24; slot.cmd = GPIO_NUM_25;
    slot.d0 = GPIO_NUM_20; slot.d1 = GPIO_NUM_21; slot.d2 = GPIO_NUM_22; slot.d3 = GPIO_NUM_23;
    slot.width = 4;
    slot.flags = SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    card = calloc(1, sizeof(*card));
    if (!card) { fail = "Out of memory"; goto out; }
    if ((err = sdmmc_host_init()) != ESP_OK) { fail = "SD card host failed"; goto out; }
    host = true;
    if ((err = sdmmc_host_init_slot(sh.slot, &slot)) != ESP_OK || (err = sdmmc_card_init(&sh, card)) != ESP_OK) {
        fail = "No SD card";
        goto out;
    }

    /* 2. TinyUSB mass storage on that card, handed to the USB host */
    tinyusb_msc_driver_config_t dc = { 0 };
    dc.user_flags.auto_mount_off = 1;
    if ((err = tinyusb_msc_install_driver(&dc)) != ESP_OK) { fail = "USB storage driver failed"; goto out; }
    msc = true;
    tinyusb_msc_storage_config_t sc = { 0 };
    sc.medium.card = card;
    sc.fat_fs.base_path = (char *)SD_MOUNT;
    sc.fat_fs.config.max_files = 4;
    sc.fat_fs.do_not_format = true;
    sc.mount_point = TINYUSB_MSC_STORAGE_MOUNT_USB;
    if ((err = tinyusb_msc_new_storage_sdmmc(&sc, &storage)) != ESP_OK) { fail = "USB storage failed"; storage = NULL; goto out; }

    tinyusb_config_t tc = TINYUSB_CONFIG_HIGH_SPEED(NULL, NULL);
    if ((err = tinyusb_driver_install(&tc)) != ESP_OK) { fail = "USB driver failed"; goto out; }
    tusb = true;

    /* 3. clean attach: disconnect, flip the cable over to the OTG controller, connect */
    ESP_LOGW(TAG, "USB file transfer: switching the cable to the USB drive (the COM port goes away)");
    tud_disconnect();
    vTaskDelay(pdMS_TO_TICKS(250));
    usb_route(false);
    vTaskDelay(pdMS_TO_TICKS(100));
    tud_connect();

    partial_prepare(0, HDR_H, SCR_W, SCR_H - HDR_H);
    draw_usb_screen("The SD card is now a drive", "on the computer.", "Eject it there before you press POWER.");
    partial_show();

    const int saved = s_sleep_after_s;
    s_sleep_after_s = 0;                                       /* no light sleep while the computer uses the card */
    event_t e;
    do e = wait_event(-1); while (e.type != EV_SELECT && e.type != EV_HOME);
    s_sleep_after_s = saved;

out:
    if (fail) ESP_LOGE(TAG, "USB file transfer: %s (%s)", fail, esp_err_to_name(err));
    /* 4. back: USB off, the cable to USB-Serial/JTAG, the card mounted here again */
    if (tusb) { tud_disconnect(); vTaskDelay(pdMS_TO_TICKS(150)); tinyusb_driver_uninstall(); }
    if (storage) tinyusb_msc_delete_storage(storage);
    if (msc) tinyusb_msc_uninstall_driver();
    if (host) sdmmc_host_deinit();
    free(card);
    usb_serial_jtag_ll_phy_enable_pad(false);
    usb_route(true);
    vTaskDelay(pdMS_TO_TICKS(250));
    usb_serial_jtag_ll_phy_set_defaults();
    usb_serial_jtag_ll_phy_enable_pad(true);
    vTaskDelay(pdMS_TO_TICKS(100));
    ESP_LOGW(TAG, "USB file transfer: ended, COM port back");
    cfg_load();                                                /* remounts the card; the computer may have changed files */
    s_sleep_screen_on = cfg_int("sleep_screen", 1) != 0;
    sdlog("USB file transfer %s", fail ? fail : "done");
    if (fail) {
        draw_message("USB file transfer", fail, NULL);
        show_full();
        vTaskDelay(pdMS_TO_TICKS(2500));
    }
}
