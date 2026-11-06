//
// device_info: reset-cause capture and 0x8A device information
//

#include "device_info.h"

#include <string.h>

#include "main.h"
#include "FreeRTOS.h"
#include "task.h"
#include "portable.h"

#include "can.h"
#include "usbd_cdc_if.h"
#include "watchdog.h"

#define DEVICE_INFO_NOINIT_MAGIC 0x4A584449UL /* "JXDI" */

typedef struct
{
    uint32_t magic;
    uint32_t rcc_csr;
    uint8_t reset_cause;
    uint8_t boot_count;
    uint16_t reserved;
} device_info_noinit_t;

/*
 * .noinit is not cleared by the startup code (see STM32G431CBTX_FLASH.ld).
 * It survives a warm reset when SRAM retention holds; the magic only guards
 * against reading random SRAM after a power-on. The current boot's CSR is
 * written unconditionally, so a lost magic does not lose the current cause.
 */
__attribute__((section(".noinit"))) static device_info_noinit_t g_boot;

static uint8_t decode_reset_cause(uint32_t csr)
{
    uint8_t cause = 0U;

    if ((csr & RCC_CSR_OBLRSTF) != 0U)
        cause |= SLCAN_BIN_RESET_CAUSE_OPTION_BYTE;
    if ((csr & RCC_CSR_PINRSTF) != 0U)
        cause |= SLCAN_BIN_RESET_CAUSE_PIN;
    if ((csr & RCC_CSR_BORRSTF) != 0U)
        cause |= SLCAN_BIN_RESET_CAUSE_BOR;
    if ((csr & RCC_CSR_SFTRSTF) != 0U)
        cause |= SLCAN_BIN_RESET_CAUSE_SOFTWARE;
    if ((csr & RCC_CSR_IWDGRSTF) != 0U)
        cause |= SLCAN_BIN_RESET_CAUSE_IWDG;
    if ((csr & RCC_CSR_WWDGRSTF) != 0U)
        cause |= SLCAN_BIN_RESET_CAUSE_WWDG;
    if ((csr & RCC_CSR_LPWRRSTF) != 0U)
        cause |= SLCAN_BIN_RESET_CAUSE_LOW_POWER;

    if (cause == 0U)
        cause = SLCAN_BIN_RESET_CAUSE_UNKNOWN;

    return cause;
}

void device_info_init(void)
{
    uint32_t csr = RCC->CSR;
    uint8_t cause = decode_reset_cause(csr);

    if (g_boot.magic == DEVICE_INFO_NOINIT_MAGIC)
    {
        if (g_boot.boot_count < 0xFFU)
            g_boot.boot_count++;
    }
    else
    {
        g_boot.boot_count = 1U;
    }

    g_boot.magic = DEVICE_INFO_NOINIT_MAGIC;
    g_boot.rcc_csr = csr;
    g_boot.reset_cause = cause;

    /* Clear the flags only after copying them. */
    RCC->CSR |= RCC_CSR_RMVF;
}

uint8_t device_info_reset_cause(void)
{
    return g_boot.reset_cause;
}

uint32_t device_info_reset_csr(void)
{
    return g_boot.rcc_csr;
}

void device_info_fill(slcan_bin_device_info_t *info)
{
    const char *version = JUXI_REPORTED_FW_VERSION;
    size_t version_len;

    if (info == NULL)
        return;

    memset(info, 0, sizeof(*info));
    info->reset_cause = g_boot.reset_cause;
    info->iwdg_enabled = watchdog_is_enabled();

    version_len = strlen(version);
    if (version_len > sizeof(info->fw_version))
        version_len = sizeof(info->fw_version);
    memcpy(info->fw_version, version, version_len);

    info->heap_free = (uint32_t)xPortGetFreeHeapSize();
    info->heap_min = (uint32_t)xPortGetMinimumEverFreeHeapSize();
    info->stack_canrx = can_get_canrx_stack_free();
    info->stack_usbrx = cdc_get_usbrx_stack_free();
    info->uptime_ms = HAL_GetTick();
}
