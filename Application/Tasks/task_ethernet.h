/**
  ******************************************************************************
  * @file    task_ethernet.h
  * @brief   Header for combined Ethernet RX/TX task
  ******************************************************************************
  */

#ifndef TASK_ETHERNET_H
#define TASK_ETHERNET_H

#include "w5500_driver.h"

/* Function prototypes */
void EthernetTask_Init(W5500_Context_t *w5500_ctx);
void vEthernetTask(void *argument);

/* FDD-up master: forward a raw radio frame ([timer 3][RSSI][len][TDMA][FEC]) as a UDP datagram
 * to CONF_master_down_IP (socket 4, port 6718 -> 6716 as in the original). Radio task context. */
void Eth_FddUpSendRaw(const uint8_t *raw, uint16_t size);

#endif /* TASK_ETHERNET_H */