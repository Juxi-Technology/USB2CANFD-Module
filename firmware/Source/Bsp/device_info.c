//
// device_info: reset-cause capture and 0x8A device information
//

#include "device_info.h"

#include <string.h>

#include "main.h"
#include "FreeRTOS.h"
#include "task.h"
#include "portable.h"
#include "cmsis_os.h"

#include "can.h"
#include "usbd_cdc_if.h"
#include "watchdog.h"
#include "system.h"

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

/*
 * [Phase 21] 连续 IWDG 复位计数（独立 .noinit 记录，避免改动 Phase 7 的
 * device_info_noinit_t 布局）。魔数不同：旧固件升级后，即使旧结构魔数
 * 恰好残留，本记录的魔数也不会误匹配。
 */
#define BOOT_GUARD_NOINIT_MAGIC 0x4A585347UL /* "JXSG" */
#define BOOT_GUARD_CLEAR_MS 60000U

typedef struct
{
    uint32_t magic;
    uint32_t iwdg_streak;
} boot_guard_noinit_t;

__attribute__((section(".noinit"))) static boot_guard_noinit_t g_boot_guard;

/*
 * [Phase 22] 连续软件复位计数。独立魔数，避免与 IWDG guard 的布局/语义
 * 混淆；Error_Handler 在复位前递增，启动时只在非软件复位时清零。
 */
#define SOFT_RESET_GUARD_MAGIC 0x4A585346UL /* "JXSF" */

typedef struct
{
    uint32_t magic;
    uint32_t soft_streak;
} soft_guard_noinit_t;

__attribute__((section(".noinit"))) static soft_guard_noinit_t g_soft_guard;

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
    uint8_t iwdg_reset = ((csr & RCC_CSR_IWDGRSTF) != 0U) ? 1U : 0U;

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

    /*
     * [Phase 21] 连续 IWDG 复位计数：读 CSR 后、清 RMVF 前更新。
     * 非 IWDG 复位（上电、引脚、软件、BOR...）会打断连续链，清零。
     */
    if (g_boot_guard.magic == BOOT_GUARD_NOINIT_MAGIC)
    {
        if (iwdg_reset != 0U)
        {
            if (g_boot_guard.iwdg_streak != 0xFFFFFFFFUL)
                g_boot_guard.iwdg_streak++;
        }
        else
        {
            g_boot_guard.iwdg_streak = 0U;
        }
    }
    else
    {
        g_boot_guard.iwdg_streak = (iwdg_reset != 0U) ? 1U : 0U;
        g_boot_guard.magic = BOOT_GUARD_NOINIT_MAGIC;
    }

    /* [Phase 22] 软件复位连续链由 Error_Handler 在复位前递增；这里只在
     * 本次不是软件复位（或魔数失效）时清零，避免把上一次启动的记录带
     * 进新链。 */
    if (((csr & RCC_CSR_SFTRSTF) == 0U) ||
        (g_soft_guard.magic != SOFT_RESET_GUARD_MAGIC))
    {
        g_soft_guard.magic = SOFT_RESET_GUARD_MAGIC;
        g_soft_guard.soft_streak = 0U;
    }

    /* Clear the flags only after copying them. */
    RCC->CSR |= RCC_CSR_RMVF;
}

uint32_t device_info_iwdg_reset_streak(void)
{
    return g_boot_guard.iwdg_streak;
}

// [Phase 22] 由 Error_Handler() 在 NVIC_SystemReset() 之前调用。
void device_info_note_soft_reset(void)
{
    if (g_soft_guard.magic == SOFT_RESET_GUARD_MAGIC)
    {
        if (g_soft_guard.soft_streak != 0xFFFFFFFFUL)
            g_soft_guard.soft_streak++;
    }
    else
    {
        // magic 最后写：复位/掉电发生在写入途中时不会被误判为完整记录。
        g_soft_guard.soft_streak = 1U;
        g_soft_guard.magic = SOFT_RESET_GUARD_MAGIC;
    }
}

uint32_t device_info_soft_reset_streak(void)
{
    if (g_soft_guard.magic != SOFT_RESET_GUARD_MAGIC)
        return 0U;

    return g_soft_guard.soft_streak;
}

/*
 * [Phase 21] 正常运行 60 s 后清零连续 IWDG 复位计数，避免偶发的历史
 * 复位让设备在很久以后被误判为复位循环。使用 SysTick（osKernelGetTickCount）
 * 而不是 HAL_GetTick()：TIM15 停止时 HAL tick 会冻结，清零条件将永不满足。
 * 安全模式本启动周期内不主动清零；但任何非 IWDG 复位（软件复位、引脚
 * 复位、上电）都会按 device_info_init() 的连续链规则把 streak 清零，
 * 因此软件复位/重新上电可以退出安全模式。若复位后仍连续 IWDG 复位，
 * 会重新累计到阈值。
 */
void device_info_boot_guard_tick(void)
{
    if (system_is_safe_mode() != 0U)
        return;

    if (osKernelGetTickCount() < BOOT_GUARD_CLEAR_MS)
        return;

    // [Phase 23] 两条 streak 独立清零。旧实现先要求 iwdg_streak != 0，
    // 导致软复位后（iwdg_streak 必为 0）soft_streak 的 60 s 清零永远
    // 执行不到：偶发软复位会永久累计，第 3 次误入安全模式，直到断电/
    // 引脚复位。两个 .noinit 记录各有独立 magic，互不依赖。
    if (g_boot_guard.magic == BOOT_GUARD_NOINIT_MAGIC)
        g_boot_guard.iwdg_streak = 0U;
    if (g_soft_guard.magic == SOFT_RESET_GUARD_MAGIC)
        g_soft_guard.soft_streak = 0U;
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
