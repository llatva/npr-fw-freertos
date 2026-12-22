/**
  ******************************************************************************
  * @file    pkt_store.c
  * @brief   Packet slot store (external SPI SRAM, internal heap fallback)
  ******************************************************************************
  */

#include "pkt_store.h"
#include "app_common.h"
#include "FreeRTOS.h"
#include "task.h"
#include <stdio.h>
#include <string.h>

static ExtSRAM_Context_t *ext_sram;
static uint8_t           *int_pool;          /* internal backend: total x PKT_SLOT_DATA_SIZE */
static volatile uint32_t  free_mask;         /* bit n set = slot n free */
static PktStoreStats_t    stats;

/* Address-dependent pattern: a chip that aliases (wraps) or has a stuck address line
 * returns another address's byte and fails the comparison. */
static inline uint8_t test_pattern(uint32_t addr)
{
    return (uint8_t)(addr ^ (addr >> 8) ^ (addr >> 16) ^ 0xA5U);
}

static int ext_pool_test(void)
{
    uint8_t buf[128];
    uint32_t addr, i;

    /* Write the whole region first, then read it back, so aliasing is detected */
    for (addr = 0; addr < PKT_EXT_TEST_END; addr += sizeof(buf)) {
        for (i = 0; i < sizeof(buf); i++) buf[i] = test_pattern(addr + i);
        if (ExtSRAM_Write(ext_sram, buf, addr, sizeof(buf)) != HAL_OK) return 0;
    }
    for (addr = 0; addr < PKT_EXT_TEST_END; addr += sizeof(buf)) {
        if (ExtSRAM_Read(ext_sram, buf, addr, sizeof(buf)) != HAL_OK) return 0;
        for (i = 0; i < sizeof(buf); i++) {
            if (buf[i] != test_pattern(addr + i)) {
                printf("PktStore: external SRAM test failed at 0x%05lX\r\n", (unsigned long)(addr + i));
                return 0;
            }
        }
    }
    return 1;
}

int PktStore_Init(ExtSRAM_Context_t *sram, int sram_present)
{
    memset(&stats, 0, sizeof(stats));
    ext_sram = sram;
    int_pool = NULL;

    if (sram_present && sram != NULL && ext_pool_test()) {
        stats.external = 1;
        stats.total = (uint8_t)PKT_EXT_SLOT_COUNT;
    } else {
        stats.external = 0;
        int_pool = (uint8_t *)pvPortMalloc(PKT_INT_SLOT_COUNT * PKT_SLOT_DATA_SIZE);   /* never freed */
        stats.total = (int_pool != NULL) ? (uint8_t)PKT_INT_SLOT_COUNT : 0U;
    }

    free_mask = (stats.total >= 32U) ? 0xFFFFFFFFUL : ((1UL << stats.total) - 1UL);
    stats.free_now = stats.total;
    stats.min_free = stats.total;

    if (stats.external) {
        printf("PktStore: external SRAM, %u slots x %u B\r\n", (unsigned)stats.total, (unsigned)PKT_SLOT_DATA_SIZE);
    } else if (stats.total > 0U) {
        printf("PktStore: no usable external SRAM, internal pool %u slots x %u B\r\n",
               (unsigned)stats.total, (unsigned)PKT_SLOT_DATA_SIZE);
    } else {
        printf("PktStore: ERROR no external SRAM and internal pool allocation failed\r\n");
    }
    return stats.external;
}

int8_t PktStore_Alloc(void)
{
    int8_t slot = PKT_SLOT_NONE;

    taskENTER_CRITICAL();
    if (free_mask != 0U) {
        slot = (int8_t)__builtin_ctz(free_mask);
        free_mask &= ~(1UL << (uint32_t)slot);
        stats.free_now--;
        if (stats.free_now < stats.min_free) stats.min_free = stats.free_now;
    }
    taskEXIT_CRITICAL();

    if (slot == PKT_SLOT_NONE) stats.alloc_fail++;
    return slot;
}

void PktStore_Free(int8_t slot)
{
    if (slot < 0 || (uint8_t)slot >= stats.total) return;
    taskENTER_CRITICAL();
    if ((free_mask & (1UL << (uint32_t)slot)) == 0U) {       /* ignore a double free */
        free_mask |= (1UL << (uint32_t)slot);
        stats.free_now++;
    }
    taskEXIT_CRITICAL();
}

static HAL_StatusTypeDef slot_access(int8_t slot, uint16_t offset, uint8_t *buf, uint16_t len, int write)
{
    HAL_StatusTypeDef st;
    uint32_t t0, dt;

    if (slot < 0 || (uint8_t)slot >= stats.total || buf == NULL || len == 0U ||
        (uint32_t)offset + len > PKT_SLOT_DATA_SIZE) {
        return HAL_ERROR;
    }
    if (!stats.external) {
        uint8_t *p = int_pool + (uint32_t)slot * PKT_SLOT_DATA_SIZE + offset;
        if (write) memcpy(p, buf, len); else memcpy(buf, p, len);
        return HAL_OK;
    }

    t0 = GetMicrosecondTimer();
    {
        uint32_t addr = PKT_EXT_POOL_BASE + (uint32_t)slot * PKT_EXT_SLOT_STRIDE + offset;
        st = write ? ExtSRAM_Write(ext_sram, buf, addr, len) : ExtSRAM_Read(ext_sram, buf, addr, len);
    }
    dt = GetMicrosecondTimer() - t0;
    if (dt > stats.io_max_us) stats.io_max_us = dt;
    if (st != HAL_OK) stats.io_err++;
    return st;
}

HAL_StatusTypeDef PktStore_Write(int8_t slot, uint16_t offset, const uint8_t *src, uint16_t len)
{
    return slot_access(slot, offset, (uint8_t *)src, len, 1);
}

HAL_StatusTypeDef PktStore_Read(int8_t slot, uint16_t offset, uint8_t *dst, uint16_t len)
{
    return slot_access(slot, offset, dst, len, 0);
}

void PktStore_CountQueueFull(void)
{
    stats.queue_full++;
}

const PktStoreStats_t *PktStore_GetStats(void)
{
    return &stats;
}
