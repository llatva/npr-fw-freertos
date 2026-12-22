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

/* ICMP echo over the radio (CLI "ping"). Send from the CLI task, then poll for the reply. */
int Eth_PingSend(uint32_t dst_ip, uint16_t id, uint16_t seq);        /* 0 ok, -1 no radio route/link, -2 TX refused */
int Eth_PingGetReply(uint32_t *src_ip, uint8_t *ttl, uint32_t *rtt_ms);   /* 1 = reply received */

/* CLI diagnostics: packet store slot of the radio -> LAN packet waiting for an ARP answer
 * (PKT_SLOT_NONE = none) */
int8_t Eth_GetHeldSlot(void);

#endif /* TASK_ETHERNET_H */