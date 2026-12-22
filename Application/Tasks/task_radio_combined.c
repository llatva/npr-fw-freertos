/**
  ******************************************************************************
  * @file    task_radio_combined.c
  * @brief   Radio RX processing task (port of radio_RX_FIFO_dequeue, L1L2_radio.cpp)
  ******************************************************************************
  * The radio ISR (radio_core.c) fills the RX FIFO; this task wakes up through a
  * task notification (or every tick as a fallback), FEC-decodes complete frames
  * and dispatches them. It also hosts the periodic TDMA_SlaveTimeout() poll that
  * the original ran from its main loop.
  ******************************************************************************
  */

#include "task_radio_combined.h"
#include "app_common.h"
#include "radio_core.h"
#include "w5500_driver.h"
#include "fec_codec.h"
#include "task_tdma.h"
#include "task_signaling.h"
#include "task_ethernet.h"
#include "FreeRTOS.h"
#include "task.h"
#include "queue.h"
#include "watchdog.h"
#include "pkt_store.h"
#include <stdio.h>
#include <string.h>

/* Protocol constants */
#define PROTOCOL_IPV4_ACCESS    0x02
#define PROTOCOL_SIGNALING      0x1E
#define PROTOCOL_TDMA_ALLOC     0x1F
#define PROTOCOL_NULL           0x00

/* Per-client reassembly: each LID fills one packet store slot (external SRAM when present).
 * The slot is handed to the Ethernet task on the last segment; a slot that sees no segment
 * for REASSEMBLY_STALE_MS is returned to the pool. */
#define REASSEMBLY_STALE_MS     2000U
static int8_t     rx_slot[RADIO_ADDR_TABLE_SIZE];
static TickType_t rx_slot_tick[RADIO_ADDR_TABLE_SIZE];
static uint16_t   size_received[RADIO_ADDR_TABLE_SIZE];
static uint8_t    prev_seg_counter[RADIO_ADDR_TABLE_SIZE];
static uint8_t    curr_pkt_counter[RADIO_ADDR_TABLE_SIZE];

/* Decoded frame (radio task only) */
static uint8_t data_RX[360];

static uint32_t fec_error_count;
static SemaphoreHandle_t push_mutex;          /* serialises Radio_SegmentAndPush() producers */
static TaskHandle_t radio_task_handle;

static void ForwardIPv4Packet(uint8_t LID);
static int  radio_RX_FIFO_dequeue(void);
static int  FDDup_RX_FIFO_dequeue(void);

/* ---- Reassembly slots -------------------------------------------------------- */
static void FreeStaleSlots(void)
{
    TickType_t now = xTaskGetTickCount();
    for (int i = 0; i < RADIO_ADDR_TABLE_SIZE; i++) {
        if (rx_slot[i] != PKT_SLOT_NONE &&
            (now - rx_slot_tick[i]) > pdMS_TO_TICKS(REASSEMBLY_STALE_MS)) {
            PktStore_Free(rx_slot[i]);
            rx_slot[i] = PKT_SLOT_NONE;
            size_received[i] = 0;
        }
    }
}

int8_t RadioTask_GetReassemblySlot(uint8_t lid, uint32_t *idle_ms)
{
    int8_t slot;
    if (lid >= RADIO_ADDR_TABLE_SIZE) return PKT_SLOT_NONE;
    slot = rx_slot[lid];
    if (idle_ms != NULL) {
        *idle_ms = (uint32_t)(xTaskGetTickCount() - rx_slot_tick[lid]) * portTICK_PERIOD_MS;
    }
    return slot;
}

void RadioTask_Init(W5500_Context_t *w5500_ctx)
{
    (void)w5500_ctx;
    push_mutex = xSemaphoreCreateMutex();
    for (int i = 0; i < RADIO_ADDR_TABLE_SIZE; i++) {
        rx_slot[i] = PKT_SLOT_NONE;
        rx_slot_tick[i] = 0;
        size_received[i] = 0;
        prev_seg_counter[i] = 0;
        curr_pkt_counter[i] = 0;
    }
}

/* ---- Task ------------------------------------------------------------------ */
void vRadioTask(void *argument)
{
    uint32_t idle_loops = 0;
    (void)argument;

    printf("RadioTask started\r\n");
    radio_task_handle = xTaskGetCurrentTaskHandle();
    Radio_SetRxNotifyTask(radio_task_handle);

    for (;;) {
        /* Woken by the ISR when a frame is complete; 1 tick fallback keeps the
         * TDMA slave timeout window (2 ms wide) serviced like the original main loop. */
        (void)ulTaskNotifyTake(pdTRUE, 1);
        Watchdog_TaskCheckin(radio_task_handle);

        for (int n = 0; n < 8; n++) {                       /* bounded burst per wake-up */
            int got = (is_TDMA_master && CONF_radio.master_FDD == 2)
                          ? FDDup_RX_FIFO_dequeue()
                          : radio_RX_FIFO_dequeue();
            if (!got) break;
        }

        if (!is_TDMA_master) {
            TDMA_SlaveTimeout();
        }
        if (++idle_loops >= 2000U) {                         /* ~2 s */
            idle_loops = 0;
            FreeStaleSlots();
        }
    }
}

/* ---- Helpers --------------------------------------------------------------- */
static void radio_save_RSSI_BER(uint8_t client_byte, uint8_t is_downlink, uint8_t RSSI_loc, uint32_t micro_BER)
{
    uint8_t client_ID = client_byte & 0x7F;

    if (is_TDMA_master && is_downlink == 0 && parity_bit_check[client_byte] && client_ID < RADIO_ADDR_TABLE_SIZE) {
        G_radio_addr_table_RSSI[client_ID] = (uint16_t)(26U * RSSI_loc + 0.9f * G_radio_addr_table_RSSI[client_ID]);
        G_radio_addr_table_BER[client_ID]  = (uint16_t)(1250U * micro_BER + 0.9f * G_radio_addr_table_BER[client_ID]);
    }
    if (!is_TDMA_master && is_downlink) {
        G_downlink_RSSI = (uint16_t)(26U * RSSI_loc + 0.9f * G_downlink_RSSI);
        G_downlink_BER  = (uint16_t)(1250U * micro_BER + 0.9f * G_downlink_BER);
    }
}

static inline uint8_t rxb(uint32_t idx)
{
    return RX_FIFO_data[idx & RX_FIFO_MASK];
}

/* ---- FDD up master: forward raw frames over UDP (Eth_FddUpSendRaw, task_ethernet.c) ---- */
static int FDDup_RX_FIFO_dequeue(void)
{
    uint32_t rd = RX_FIFO_RD_point;
    uint16_t len;

    if ((int32_t)(RX_FIFO_last_received - rd) <= 0) return 0;
    for (int i = 0; i < 5; i++) data_RX[i] = rxb(rd + i);
    len = (uint16_t)data_RX[4] + RADIO_OFFSET_SIZE;
    if (len > RADIO_MAX_FIELD2_SIZE) len = RADIO_MAX_FIELD2_SIZE;
    for (uint16_t i = 0; i < len; i++) data_RX[5 + i] = rxb(rd + 5 + i);
    RX_FIFO_RD_point = rd + 5U + len;
    Eth_FddUpSendRaw(data_RX, (uint16_t)(len + 5U));
    last_rframe_seen = GetMicrosecondTimer();
    return 1;
}

/* ---- Main RX dequeue (port of radio_RX_FIFO_dequeue) ------------------------ */
static int radio_RX_FIFO_dequeue(void)
{
    uint32_t rd, frame_timer, loc_micro_BER = 0;
    uint8_t  RSSI, TDMA_byte, is_downlink, client_ID_byte, protocol_byte;
    int      rframe_lgth, size_w_FEC, size_wo_FEC;
    int32_t  TA_local = 100000;
    uint32_t timer_snapshot;
    uint8_t  protocol = 0;

    if ((int32_t)(RX_FIFO_last_received - RX_FIFO_RD_point) <= 0) {
        return 0;
    }
    timer_snapshot = GetMicrosecondTimer();

    rd = RX_FIFO_RD_point;
    frame_timer = (uint32_t)rxb(rd) | ((uint32_t)rxb(rd + 1) << 8) | ((uint32_t)rxb(rd + 2) << 16);
    RSSI = rxb(rd + 3);
    rframe_lgth = (int)rxb(rd + 4) + RADIO_OFFSET_SIZE;
    if (rframe_lgth > RADIO_MAX_FIELD2_SIZE) rframe_lgth = RADIO_MAX_FIELD2_SIZE;
    TDMA_byte = rxb(rd + 5);
    is_downlink = TDMA_byte & 0x40;
    client_ID_byte = rxb(rd + 6);
    protocol_byte = rxb(rd + 7);
    RX_FIFO_RD_point = rd + 6U;                 /* FEC data starts here (after TDMA byte) */

    size_w_FEC = rframe_lgth - 1;

    if (is_TDMA_master) {
        TA_local = TDMA_TA_MeasureSingleFrame(frame_timer, TDMA_byte, client_ID_byte, size_w_FEC);
        if ((uint32_t)(timer_snapshot - last_rframe_seen) > (CONF_radio_timeout + 1000000U)) {
            last_rframe_seen = timer_snapshot;
            vTaskDelay(pdMS_TO_TICKS(20));          /* let the client switch to RX */
            Radio_SchedulePrepaTx1(0);              /* restart the TDMA cycle from the ISR domain */
        }
    }
    last_rframe_seen = timer_snapshot;

    size_wo_FEC = FEC_Decode(data_RX, size_w_FEC, &loc_micro_BER);   /* advances RX_FIFO_RD_point */
    radio_save_RSSI_BER(client_ID_byte, is_downlink, RSSI, loc_micro_BER);

    if (size_wo_FEC > 0) {
        uint8_t client_addr = data_RX[0] & 0x7F;      /* inside FEC, parity bit not needed */
        uint8_t LID = is_TDMA_master ? client_addr : 0;
        int     client_ID_filter = 0;
        protocol = data_RX[1];

        if (is_TDMA_master) {
            if (is_downlink == 0 && client_addr < RADIO_ADDR_TABLE_SIZE && CONF_radio_addr_table_status[client_addr]) {
                client_ID_filter = 1;
            }
            if (is_downlink == 0 && client_addr == 0x7E) {
                client_ID_filter = 1;
            }
        } else if ((client_addr == my_radio_client_ID || client_addr == 0x7F) && is_downlink) {
            client_ID_filter = 1;
        }

        if (client_ID_filter) {
            if (protocol == PROTOCOL_IPV4_ACCESS && LID < RADIO_ADDR_TABLE_SIZE) {
                int     segment_size = size_wo_FEC - 3;
                uint8_t segmenter_byte = data_RX[2];
                uint8_t pkt_counter = (segmenter_byte & 0xF0) >> 4;
                uint8_t is_last_seg = segmenter_byte & 0x08;
                uint8_t seg_counter = segmenter_byte & 0x07;
                uint16_t cap = GetActiveEthernetPacketDataSize() - 14U;

                if (segment_size <= 0) {
                    size_received[LID] = 0;
                } else if (seg_counter == 0) {                          /* beginning of a new packet */
                    size_received[LID] = 0;
                    if (segment_size <= (int)cap) {
                        if (rx_slot[LID] == PKT_SLOT_NONE) {            /* else reuse the aborted packet's slot */
                            rx_slot[LID] = PktStore_Alloc();            /* failure counted by the store */
                        }
                        if (rx_slot[LID] != PKT_SLOT_NONE &&
                            PktStore_Write(rx_slot[LID], 14U, data_RX + 3, (uint16_t)segment_size) == HAL_OK) {
                            curr_pkt_counter[LID] = pkt_counter;
                            size_received[LID] = (uint16_t)segment_size;
                        }
                    }
                } else if (seg_counter == (uint8_t)(prev_seg_counter[LID] + 1) &&
                           pkt_counter == curr_pkt_counter[LID] &&
                           rx_slot[LID] != PKT_SLOT_NONE && size_received[LID] > 0 &&
                           (size_received[LID] + segment_size) <= (int)cap &&
                           PktStore_Write(rx_slot[LID], (uint16_t)(14U + size_received[LID]),
                                          data_RX + 3, (uint16_t)segment_size) == HAL_OK) {   /* following segment */
                    size_received[LID] = (uint16_t)(size_received[LID] + segment_size);
                } else {                                                 /* continuity / write error */
                    size_received[LID] = 0;
                }
                prev_seg_counter[LID] = seg_counter;
                if (rx_slot[LID] != PKT_SLOT_NONE) {
                    rx_slot_tick[LID] = xTaskGetTickCount();
                }

                if (is_last_seg && size_received[LID] > 0) {
                    ForwardIPv4Packet(LID);
                    RX_radio_IPv4_counter++;
                    size_received[LID] = 0;
                }
            } else if (protocol == PROTOCOL_SIGNALING) {
                Signaling_ProcessRxFrame(data_RX, size_wo_FEC, TA_local);
            } else if (protocol == PROTOCOL_TDMA_ALLOC && !is_TDMA_master) {
                TDMA_SlaveAllocExploitation(data_RX, size_wo_FEC);
            } else if (protocol == PROTOCOL_NULL) {
                /* nothing */
            }
        }
    } else {
        fec_error_count++;
    }
    TDMA_ByteRxInterp(TDMA_byte, client_ID_byte, protocol_byte, frame_timer);
    return 1;
}

/**
 * @brief Hand a reassembled frame (14-byte header space + IPv4) to the Ethernet task.
 * @note  Only the slot descriptor is queued; on success the Ethernet task owns (and frees)
 *        the slot. On a full queue the packet is dropped and the slot kept for the next one.
 *        The Ethernet task is the single owner of W5500 socket 0.
 */
static void ForwardIPv4Packet(uint8_t LID)
{
    PktDesc_t desc;

    desc.slot = rx_slot[LID];
    desc.lid  = LID;
    desc.len  = (uint16_t)(size_received[LID] + 14U);
    if (xQueueSend(xEthernetTxQueue, &desc, 0) == pdTRUE) {
        rx_slot[LID] = PKT_SLOT_NONE;
    } else {
        PktStore_CountQueueFull();
    }
}

/* ---- TX side: segment_and_push() ------------------------------------------- */
int Radio_SegmentAndPush(const uint8_t *data_unsegmented, int total_size,
                         uint8_t client_addr, uint8_t protocol)
{
    static uint8_t packet_counter;
    static uint8_t data_wo_FEC[260 + 3];
    static uint8_t rframe_TX[352];
    int size_remaining, size_sent = 0, ok = 0;
    uint8_t segment_counter = 0;

    if (push_mutex == NULL) return 0;
    if (total_size <= 0 || total_size >= 1510) return 0;
    if (xSemaphoreTake(push_mutex, pdMS_TO_TICKS(20)) != pdTRUE) return 0;

    size_remaining = (total_size < 63) ? 63 : total_size;

    if (Radio_TxFifoFull(1) == 0) {
        TX_radio_IPv4_counter++;
        ok = 1;
        while (size_remaining > 0) {
            int segment_size, size_to_send, size_wo_FEC, size_w_FEC, rframe_length;
            uint8_t is_last_segment, segmenter_byte;
            uint32_t ts = GetMicrosecondTimer();

            if (size_remaining <= 252) { segment_size = size_remaining; is_last_segment = 0x08; }
            else                       { segment_size = 252;            is_last_segment = 0x00; }
            size_to_send = (segment_size < 63) ? 63 : segment_size;

            size_wo_FEC = size_to_send + 3;
            size_w_FEC = FEC_SizeWithEncoding(size_wo_FEC);
            rframe_length = size_w_FEC + 1 - RADIO_OFFSET_SIZE;
            if (rframe_length < 0) rframe_length = 0;

            rframe_TX[0] = (ts >> 16) & 0xFF;
            rframe_TX[1] = (uint8_t)rframe_length;
            rframe_TX[2] = 0x01;                                     /* TDMA byte (set at TX time) */

            segmenter_byte = (uint8_t)((packet_counter & 0x0F) * 0x10 + is_last_segment + (segment_counter & 0x07));
            data_wo_FEC[0] = client_addr + parity_bit_elab[client_addr & 0x7F];
            data_wo_FEC[1] = protocol;
            data_wo_FEC[2] = segmenter_byte;
            {   /* copy payload, zero-pad the short tail so padding is deterministic */
                int avail = total_size - size_sent;
                int n = (avail < 0) ? 0 : ((avail < size_to_send) ? avail : size_to_send);
                if (n > 0) memcpy(data_wo_FEC + 3, data_unsegmented + size_sent, n);
                if (n < size_to_send) memset(data_wo_FEC + 3 + n, 0, size_to_send - n);
            }
            size_sent += size_to_send;
            size_w_FEC = FEC_Encode(data_wo_FEC, rframe_TX + 3, size_wo_FEC);
            if (!Radio_TxFifoWrite(rframe_TX, (uint16_t)(size_w_FEC + 3))) {
                ok = 0;                                              /* FIFO full mid-packet: receiver resyncs on counter */
                break;
            }
            size_remaining -= segment_size;
            segment_counter++;
        }
        packet_counter++;
    }
    xSemaphoreGive(push_mutex);
    return ok;
}

/* ---- FDD down master: inject a raw frame as if it came from the radio --------- */
void Radio_InjectRawFrame(const uint8_t *frame, uint16_t size)
{
    uint16_t len;
    uint32_t wr;

    if (frame == NULL || size < 6U) return;
    len = (uint16_t)(5U + frame[4] + RADIO_OFFSET_SIZE);
    if (len > 5U + RADIO_MAX_FIELD2_SIZE || size < len) return;
    if ((RX_FIFO_WR_point - RX_FIFO_RD_point) + len > RX_FIFO_SIZE) return;     /* full: drop */

    wr = RX_FIFO_WR_point;
    for (uint16_t i = 0; i < len; i++) {
        RX_FIFO_data[(wr + i) & RX_FIFO_MASK] = frame[i];
    }
    RX_FIFO_WR_point = wr + len;
    RX_FIFO_last_received = wr + len;
    if (radio_task_handle != NULL) xTaskNotifyGive(radio_task_handle);
}
