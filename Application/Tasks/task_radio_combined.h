/*
 * task_radio_combined.h
 * Radio RX processing task: drains the RX FIFO filled by the radio ISR
 * (radio_core.c), FEC-decodes, reassembles IPv4 segments and dispatches
 * signaling / TDMA frames. Port of radio_RX_FIFO_dequeue() (L1L2_radio.cpp).
 */
#ifndef TASK_RADIO_COMBINED_H
#define TASK_RADIO_COMBINED_H

#include "app_common.h"
#include "w5500_driver.h"

/* Initialize the radio RX task state */
void RadioTask_Init(W5500_Context_t *w5500_ctx);

/* FreeRTOS task entry */
void vRadioTask(void *argument);

/* Reassembly buffers shared with other modules (CLI diagnostics) */
extern uint8_t *ethernet_buffer[RADIO_ADDR_TABLE_SIZE];
extern uint32_t buffer_last_used_ms[RADIO_ADDR_TABLE_SIZE];

/* Segment an IPv4 packet / Ethernet payload and queue it for radio TX.
 * Port of segment_and_push(). Returns 1 if queued, 0 if dropped. */
int Radio_SegmentAndPush(const uint8_t *data_unsegmented, int total_size,
                         uint8_t client_addr, uint8_t protocol);

/* Feed a raw radio frame (UDP-tunnelled FDD downlink) into the RX path.
 * Port of FDDdown_RX_pckt_treat(): 'frame' = [timer(3)][RSSI][len][TDMA][FEC..]. */
void Radio_InjectRawFrame(const uint8_t *frame, uint16_t size);

#endif /* TASK_RADIO_COMBINED_H */
