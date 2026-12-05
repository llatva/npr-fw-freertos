/**
  ******************************************************************************
  * @file    task_tdma.h
  * @brief   TDMA logic (port of ORIG-sources/TDMA.cpp) and radio housekeeping task
  ******************************************************************************
  */

#ifndef TASK_TDMA_H
#define TASK_TDMA_H

#ifdef __cplusplus
extern "C" {
#endif

#include "app_common.h"
#include "stm32l4xx_hal.h"

/* Housekeeping task: radio bring-up, LED, periodic temperature check */
void vTDMATask(void *argument);
void TDMATask_Init(void);

/* --- TDMA algorithm (ISR or task context, as in the original) --- */
void    TDMA_InitAll(void);
uint8_t TDMA_ByteElaboration(uint8_t synchro);
int16_t TDMA_TA_MeasureSingleFrame(uint32_t frame_timer, uint8_t tdma_byte,
                                   uint8_t client_byte, int frame_size);
void    TDMA_init_TA(uint8_t client_ID, int TA_input);
void    TDMA_TopMeasure(void);
void    TDMA_FddUpTopMeasure(void);
void    TDMA_ByteRxInterp(uint8_t tdma_byte, uint8_t client_ID_byte,
                          uint8_t protocol, uint32_t rx_time);
void    TDMA_SlaveTimeout(void);
void    TDMA_MasterAllocation(void);
void    TDMA_SlaveAllocExploitation(const uint8_t *unFECdata, int unFECsize);

/** Build the client NULL frame ([timer][len][TDMA][FEC]) in TX_TDMA_intern_data. */
void    TDMA_NULL_frame_init(int size);
BaseType_t TDMA_QueueNullFrame(uint8_t size);

/* External TIM2 handle */
extern TIM_HandleTypeDef htim2;

#ifdef __cplusplus
}
#endif

#endif /* TASK_TDMA_H */
