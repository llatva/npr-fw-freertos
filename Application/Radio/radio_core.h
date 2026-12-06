/**
  ******************************************************************************
  * @file    radio_core.h
  * @brief   NPR-70 radio core: Si4463 ISR-driven RX/TX state machine
  ******************************************************************************
  * Port of ORIG-sources/SI4463.cpp (+ TX FIFO part of L1L2_radio.cpp).
  *
  * Execution model (mirrors the mbed original):
  *  - EXTI3 (Si4463 nIRQ) and the TIM2 compare channels (the former mbed
  *    Timeouts) run at the same NVIC priority (5) and therefore never preempt
  *    each other. SPI1 is owned by this "ISR domain".
  *  - Tasks only touch SPI1 through Radio_Lock()/Radio_Unlock() (masks the
  *    radio interrupts) and only while the radio is idle/off.
  *  - Tasks exchange data with the ISR domain through two SPSC FIFOs:
  *    RX FIFO (ISR -> radio task) and TX frame FIFO (tasks -> ISR).
  ******************************************************************************
  */

#ifndef RADIO_CORE_H
#define RADIO_CORE_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>
#include "FreeRTOS.h"
#include "task.h"

#define RADIO_OFFSET_SIZE        90     /* field-2 length offset programmed in the Si4463 */
#define RADIO_RX_FIFO_THRESHOLD  90
#define RADIO_TX_FIFO_THRESHOLD  90
#define RADIO_MAX_FIELD2_SIZE    345

/* ---- TX frame FIFO ---------------------------------------------------------
 * A frame is stored exactly like the original "rframe": [timer coarse][length][TDMA byte][FEC data]
 * i.e. total = length + 1 + RADIO_OFFSET_SIZE + 1 bytes (max 346).
 * Capacity is accounted in "blocks" of 128 bytes like the original so that the
 * TDMA queue-depth reporting (blocks / 3) keeps its meaning.
 */
#define RADIO_TX_FIFO_BYTES      6144U  /* power of two NOT required (indices wrap with modulo) */
#define RADIO_TX_FIFO_MAX_FRAME  352U

/* Lifecycle ----------------------------------------------------------------*/
void     Radio_CoreInit(void);               /* once, before scheduler: TIM2 CC setup, state reset   */
void     Radio_PrintHwDiag(void);            /* SPI1/GPIO register dump for bring-up debugging */
int      Radio_ConfigureAll(void);           /* reset + configure Si4463 (blocking, task context); 1=OK */
void     Radio_On(int need_disconnect, int need_reconfigure, int verbose);
void     Radio_Off(int need_disconnect);
void     Radio_OffIfNecessary(int need_disconnect);
void     Radio_RestartIfNecessary(int need_disconnect, int need_reconfigure, int verbose);
void     Radio_TxTest(uint32_t duration_ms); /* continuous carrier/modulated TX for the given time    */
int      Radio_IsTxTestRunning(void);

/* Apply FDD trigger pin mode (PA10) according to master/FDD configuration */
void     Radio_ApplyFddPinMode(void);

/* Configuration helpers (task context, radio must be off or locked) --------*/
int      Radio_SetPower(void);               /* write CONF_radio_PA_PWR */
void     Radio_ComputeFreqParams(void);
int      Radio_ReadTemperature(void);        /* deg C, 0xFFFF on failure */
void     Radio_PeriodicTemperatureCheck(void);   /* call every ~30 s from task context */

/* SPI1 ownership ------------------------------------------------------------*/
void     Radio_Lock(void);                   /* mask EXTI3 + TIM2 CC interrupts (nestable) */
void     Radio_Unlock(void);

/* Debug / status -------------------------------------------------------------*/
typedef struct {
    uint32_t rx_frames;          /* complete frames pushed to RX FIFO       */
    uint32_t rx_dropped;         /* dropped because RX FIFO was full        */
    uint32_t tx_frames;          /* frames started on air                   */
    uint32_t tx_purged;          /* TX FIFO frames purged as too old        */
    uint32_t tx_fifo_dropped;    /* producer rejected (FIFO full)           */
    uint32_t irq_count;
    uint32_t cts_timeouts;
    uint32_t last_cts_byte;      /* last byte read while polling CTS (0xFF = ready) */
    uint32_t tx_slot_skipped;    /* client slot not armed: computed too late */
} RadioStats_t;
extern volatile RadioStats_t radio_stats;

/* TX FIFO API -----------------------------------------------------------------*/
/** Append one rframe ([timer][len][TDMA][FEC...]). size = total bytes. 1=OK, 0=full/invalid. */
int      Radio_TxFifoWrite(const uint8_t *rframe, uint16_t size);
/** priority: 1 = normal (IP data), 0 = high (signaling). Returns 1 if full. */
int      Radio_TxFifoFull(int priority);
/** TX queue depth in "frames" as reported in the TDMA byte (blocks/3). */
uint32_t Radio_TxFifoDepth(void);
void     Radio_TxFifoFlush(void);

/* ISR entry points (called from stm32l4xx_it.c / HAL callbacks) ----------------*/
void     Radio_HwInterrupt(void);            /* EXTI3 */
void     Radio_TimerIRQ(void);               /* TIM2 CC1..CC4 */

/* Called by TDMA logic (task or ISR context) -----------------------------------*/
void     Radio_SchedulePrepaTx1(uint32_t delay_us);   /* former SI4463_prepa_TX_1_call.attach_us */
void     Radio_PrepaTx1(void);

/* RX notification: set by the ISR when a complete frame is in the RX FIFO ------*/
void     Radio_SetRxNotifyTask(TaskHandle_t task);

/* Generic helpers */
void     Radio_DelayUs(uint32_t us);

#ifdef __cplusplus
}
#endif

#endif /* RADIO_CORE_H */
