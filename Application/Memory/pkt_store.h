/**
  ******************************************************************************
  * @file    pkt_store.h
  * @brief   Packet slot store: radio -> LAN packets wait here, not in internal RAM
  ******************************************************************************
  * A slot holds one Ethernet frame (14-byte header space + IPv4 datagram, at most
  * PKT_SLOT_DATA_SIZE bytes). Two backends, chosen once at boot:
  *   - external: PKT_EXT_SLOT_COUNT slots in the 23LC1024 SPI SRAM (see the map below)
  *   - internal: PKT_INT_SLOT_COUNT slots allocated once from the FreeRTOS heap, used
  *     when the external SRAM is absent or fails the boot test
  *
  * Ownership: a slot has exactly one owner at a time. The radio task allocates and
  * fills it, hands it to the Ethernet task through xEthernetTxQueue (PktDesc_t),
  * and the Ethernet task frees it (or keeps it while an ARP answer is pending).
  * Only task context may call these functions (the external backend takes xSPI3Mutex).
  *
  * External SRAM map (128 KB):
  *   0x00000-0x00FFF  reserved (boot self-test)
  *   0x01000-0x10FFF  packet slot pool, 32 x 2 KB
  *   0x11000-0x1FFFF  unused (reserved for TX staging / logging)
  ******************************************************************************
  */

#ifndef PKT_STORE_H
#define PKT_STORE_H

#include "stm32l4xx_hal.h"
#include "ext_sram_driver.h"
#include <stdint.h>

#define PKT_SLOT_DATA_SIZE      1600U       /* = ETHERNET_PACKET_DATA_SIZE_EXTERNAL */
#define PKT_EXT_POOL_BASE       0x01000UL
#define PKT_EXT_SLOT_STRIDE     2048UL
#define PKT_EXT_SLOT_COUNT      32U         /* bitmap is 32 bits wide */
#define PKT_EXT_TEST_END        (PKT_EXT_POOL_BASE + PKT_EXT_SLOT_COUNT * PKT_EXT_SLOT_STRIDE)
#define PKT_INT_SLOT_COUNT      3U
#define PKT_DESC_QUEUE_DEPTH    8U          /* xEthernetTxQueue depth */
#define PKT_SLOT_NONE           ((int8_t)-1)

/* Item of xEthernetTxQueue: a filled slot handed from the radio task to the Ethernet task */
typedef struct {
    int8_t   slot;
    uint8_t  lid;
    uint16_t len;           /* bytes in the slot, including the 14-byte header space */
} PktDesc_t;

typedef struct {
    uint8_t  external;      /* 1 = external SRAM backend, 0 = internal fallback */
    uint8_t  total;         /* slots in the pool (0 = store unusable) */
    volatile uint8_t free_now;
    volatile uint8_t min_free;
    volatile uint32_t alloc_fail;   /* packet dropped: no free slot */
    volatile uint32_t queue_full;   /* packet dropped: xEthernetTxQueue full */
    volatile uint32_t io_err;       /* SPI error / SPI3 lock timeout on the external SRAM */
    volatile uint32_t io_max_us;    /* slowest single read/write, incl. waiting for SPI3 */
} PktStoreStats_t;

/**
 * @brief Select the backend. With sram_present, the region 0x00000..PKT_EXT_TEST_END is
 *        pattern-tested first (detects a missing, failing or aliasing chip).
 * @note  Call before the scheduler starts. Destroys the external SRAM content.
 * @return 1 if the external SRAM backend is in use, 0 for the internal fallback
 */
int PktStore_Init(ExtSRAM_Context_t *sram, int sram_present);

int8_t PktStore_Alloc(void);                 /* PKT_SLOT_NONE if none free (counted) */
void   PktStore_Free(int8_t slot);
HAL_StatusTypeDef PktStore_Write(int8_t slot, uint16_t offset, const uint8_t *src, uint16_t len);
HAL_StatusTypeDef PktStore_Read(int8_t slot, uint16_t offset, uint8_t *dst, uint16_t len);
void   PktStore_CountQueueFull(void);
const PktStoreStats_t *PktStore_GetStats(void);

#endif /* PKT_STORE_H */
