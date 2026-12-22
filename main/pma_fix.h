/*
 * Cache fix for apps booted by the Metalio stock bootloader (ESP32-S31).
 * The bootloader locks PMA entry 7 (PSRAM), which ESP-IDF v6.1.1 uses for "flash: RX,
 * cacheable", so flash ends up uncached (~290x slower). Entry 15 is left unlocked:
 * mark flash 0x40000000 + 64 MB cacheable there. Call first thing in app_main.
 * Verified 2026-12-20: flash loop 2349 -> 8 cycles, mmap 650 -> 16024 KB/s.
 */
#pragma once
#include <stdbool.h>
#include "esp_attr.h"
#include "riscv/csr.h"

#define PMA_FIX_ADDR  ((0x40000000u >> 2) | ((0x04000000u >> 3) - 1))   /* 0x107fffff */
#define PMA_FIX_CFG   (PMA_NAPOT | PMA_EN | PMA_R | PMA_X)              /* 0xc0000015 */

static inline bool IRAM_ATTR pma_fix_flash_cacheable(void)
{
    if (RV_READ_CSR(0xBCF) & PMA_L) return false;       /* already locked: leave it */
    RV_WRITE_CSR(0xBDF, PMA_FIX_ADDR);
    RV_WRITE_CSR(0xBCF, PMA_FIX_CFG);
    asm volatile ("fence\n fence.i" ::: "memory");
    return RV_READ_CSR(0xBCF) == PMA_FIX_CFG && RV_READ_CSR(0xBDF) == PMA_FIX_ADDR;
}
