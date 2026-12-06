/**
  ******************************************************************************
  * @file    task_tdma.c
  * @brief   TDMA logic (port of ORIG-sources/TDMA.cpp) and radio housekeeping task
  ******************************************************************************
  * The TDMA functions are plain functions called from the radio ISR domain
  * (master allocation, byte elaboration) or from the radio task (RX
  * interpretation, TA measurement, slave timeout), exactly like the original.
  *
  * vTDMATask performs the work of the original "slow" main-loop actions that
  * belong to the radio: boot-time Si4463 bring-up, status LED, and the 30 s
  * temperature supervision.
  ******************************************************************************
  */

#include "task_tdma.h"
#include "radio_core.h"
#include "fec_codec.h"
#include "watchdog.h"
#include "task_serial_cli.h"
#include "main.h"
#include <stdio.h>
#include <string.h>

/* ---- State (TDMA.cpp statics) ------------------------------------------------- */
static uint8_t  TDMA_table_uplink_st[RADIO_ADDR_TABLE_SIZE];
static int      TDMA_table_uplink_usage[RADIO_ADDR_TABLE_SIZE];
static int      TDMA_table_is_fast[RADIO_ADDR_TABLE_SIZE];
static uint32_t TDMA_table_RX_time[RADIO_ADDR_TABLE_SIZE];
static uint8_t  TDMA_table_up2date[RADIO_ADDR_TABLE_SIZE];
static uint8_t  TDMA_table_slots[RADIO_ADDR_TABLE_SIZE];
static uint32_t TDMA_table_offset[RADIO_ADDR_TABLE_SIZE];
static uint8_t  TDMA_frame_nb;
static uint32_t slave_alloc_RX_age = 2;
static uint8_t  my_multiframe_mask;
static uint8_t  my_multiframe_ID;

static void TDMA_MasterAllocationSlow(void);

void TDMA_InitAll(void)
{
    for (int i = 0; i < RADIO_ADDR_TABLE_SIZE; i++) {
        TDMA_table_uplink_st[i] = 0;
        TDMA_table_uplink_usage[i] = 32;
        TDMA_table_is_fast[i] = 1;
    }
}

uint8_t TDMA_ByteElaboration(uint8_t synchro)
{
    uint8_t b;
    if (is_TDMA_master) {
        b = 0x40;                                   /* downlink */
        b += (TDMA_frame_nb & 0x1F);
        if (synchro) { TDMA_frame_nb++; }
    } else {
        uint32_t uplink_buffer_size = Radio_TxFifoDepth();
        b = 0x00;                                   /* uplink */
        if (uplink_buffer_size > 30) { uplink_buffer_size = 30; }
        b += (uint8_t)(uplink_buffer_size & 0x1F);
    }
    if (synchro) { b += 0x20; }
    b += parity_bit_elab[b & 0x7F];
    return b;
}

int16_t TDMA_TA_MeasureSingleFrame(uint32_t frame_timer, uint8_t TDMA_byte,
                                   uint8_t client_byte, int frame_size_loc)
{
    int measured_offset = 0x7FFF;
    int TA_answer = 0x7FFF;
    uint8_t client_ID;
    uint8_t is_downlink = TDMA_byte & 0x40;

    if (((TDMA_byte & 0x20) == 0x20) && (is_downlink == 0) &&
        parity_bit_check[TDMA_byte] && parity_bit_check[client_byte]) {   /* first frame of the burst */
        client_ID = client_byte & 0x7F;
        if (CONF_radio.master_FDD == 1) {
            measured_offset = (int)frame_timer;
        } else {
            measured_offset = (int)(frame_timer - (TDMA_slave_last_master_top & 0xFFFFFF));
        }
        if (frame_size_loc < 114) {
            measured_offset = (int)(measured_offset + (114 - frame_size_loc) * 0.85f);
        }
        if (client_ID < RADIO_ADDR_TABLE_SIZE && CONF_radio_addr_table_status[client_ID]) {
            TA_answer = measured_offset - (int)(10 * TDMA_table_offset[client_ID]);
            if (TA_answer > -200 && TA_answer < 2000) {
                TDMA_table_TA[client_ID] = (int32_t)(0.9f * (float)TDMA_table_TA[client_ID] + (float)TA_answer);
            }
        } else if (client_ID == 0x7E) {
            TA_answer = measured_offset - (int)(10 * TDMA_offset_multi_frame);
        }
    }
    return (int16_t)TA_answer;
}

void TDMA_init_TA(uint8_t client_ID, int TA_input)
{
    if (client_ID < RADIO_ADDR_TABLE_SIZE && TA_input > -200 && TA_input < 2000) {
        TDMA_table_TA[client_ID] = 10 * TA_input;
    }
}

void TDMA_TopMeasure(void)
{
    TDMA_slave_last_master_top = TIM2->CNT;
}

void TDMA_FddUpTopMeasure(void)
{
    TDMA_slave_last_master_top = TIM2->CNT;
    RX_top_FDD_up_counter++;
}

/* Arm the client burst. A slot is always less than one TDMA frame ahead; a larger
 * value means the deadline already passed and the 24-bit difference wrapped (it would
 * fire ~16 s later, in someone else's slot), so the burst is skipped instead. */
static int slave_arm_burst(uint32_t delay_us)
{
    if (delay_us >= CONF_TDMA_frame_duration) {
        radio_stats.tx_slot_skipped++;
        return 0;
    }
    Radio_SchedulePrepaTx1(delay_us);
    return 1;
}

void TDMA_ByteRxInterp(uint8_t TDMA_byte, uint8_t client_ID_byte, uint8_t protocol, uint32_t RX_time)
{
    uint8_t client_ID, uplink_buffer_size;
    uint8_t TDMA_synchro = TDMA_byte & 0x20;
    uint8_t is_downlink = TDMA_byte & 0x40;
    uint32_t loc_time;
    (void)protocol;

    client_ID = client_ID_byte & 0x7F;
    if (!parity_bit_check[TDMA_byte]) {
        return;
    }
    if (is_TDMA_master) {
        if (is_downlink == 0) {                              /* only uplink frames */
            uplink_buffer_size = TDMA_byte & 0x1F;
            if (client_ID < RADIO_ADDR_TABLE_SIZE && parity_bit_check[client_ID_byte]) {
                TDMA_table_uplink_st[client_ID] = uplink_buffer_size;
                TDMA_table_up2date[client_ID] = 1;
                if (uplink_buffer_size > 1) {                /* force to fast slots */
                    TDMA_table_uplink_usage[client_ID] = 32;
                    TDMA_table_is_fast[client_ID] = 1;
                }
                if (TDMA_synchro) {
                    TDMA_table_RX_time[client_ID] = RX_time;
                }
            }
        }
    } else {
        TDMA_frame_nb = TDMA_byte & 0x1F;
        if (TDMA_synchro && is_downlink) {
            TDMA_slave_last_master_top = RX_time;
            if (slave_alloc_RX_age < 2 && CONF_radio.state_ON_OFF) {
                if ((TDMA_frame_nb & my_multiframe_mask) == (my_multiframe_ID & my_multiframe_mask)) {
                    loc_time = TIM2->CNT;
                    time_next_TX_slave = (RX_time + offset_time_TX_slave) & 0xFFFFFF;
                    if (slave_arm_burst((time_next_TX_slave - loc_time - CONF_delay_prepTX1_2_TX) & 0xFFFFFF)) {
                        slave_alloc_RX_age++;
                        slave_new_burst_tx_pending = 1;
                    }
                }
            }
        }
    }
}

/* Allow one more burst if no TOP was received from the master (called from the radio task) */
void TDMA_SlaveTimeout(void)
{
    uint32_t loc_time = TIM2->CNT;
    /* 24-bit modular age: TDMA_slave_last_master_top holds a 24-bit RX timestamp on clients */
    uint32_t master_top_age = (loc_time - TDMA_slave_last_master_top) & 0xFFFFFF;

    if (master_top_age > (CONF_TDMA_frame_duration + 8000) && master_top_age < (CONF_TDMA_frame_duration + 10000)) {
        if (slave_alloc_RX_age < 2 && slave_new_burst_tx_pending == 0 && CONF_radio.state_ON_OFF) {
            TDMA_frame_nb = (TDMA_frame_nb + 1) & 0x1F;
            if ((TDMA_frame_nb & my_multiframe_mask) == (my_multiframe_ID & my_multiframe_mask)) {
                time_next_TX_slave = (TDMA_slave_last_master_top + CONF_TDMA_frame_duration + offset_time_TX_slave) & 0xFFFFFF;
                if (slave_arm_burst((time_next_TX_slave - loc_time - CONF_delay_prepTX1_2_TX) & 0xFFFFFF)) {
                    slave_alloc_RX_age++;
                    slave_new_burst_tx_pending = 1;
                }
            }
        }
    }
}

void TDMA_MasterAllocation(void)
{
    static uint8_t TDMA_alloc_frame_raw[150];
    int size_wo_FEC, size_w_FEC, i, allocated_slots, nb_fast_clients;
    uint32_t loc_time_offset, downlink_buffer_size;
    int32_t local_TA;
    uint8_t rframe_length;
    uint8_t loc_client_needs[RADIO_ADDR_TABLE_SIZE];
    uint8_t loc_master_needs, remaining_needs;

    for (i = 0; i < RADIO_ADDR_TABLE_SIZE; i++) {
        if (CONF_radio_addr_table_status[i] && TDMA_table_uplink_usage[i] > 0) {
            TDMA_table_is_fast[i] = 1;
            TDMA_table_uplink_usage[i]--;
        }
    }
    if ((TDMA_frame_nb & 0x3) == 0) {                /* once every 4 frames */
        TDMA_MasterAllocationSlow();
    }

    /* 1) master downlink buffer size */
    downlink_buffer_size = Radio_TxFifoDepth();
    if (downlink_buffer_size > 30) { downlink_buffer_size = 30; }

    /* 2) no TDMA uplink received from a client -> lower its need */
    for (i = 0; i < RADIO_ADDR_TABLE_SIZE; i++) {
        if (CONF_radio_addr_table_status[i] && TDMA_table_up2date[i] == 0 && TDMA_table_uplink_st[i] > 0) {
            TDMA_table_uplink_st[i]--;
        }
        TDMA_table_up2date[i] = 0;
    }

    /* 3) init allocation table: 1 slot to master and to each fast client */
    loc_master_needs = (uint8_t)downlink_buffer_size;
    master_allocated_slots = 1;
    if (loc_master_needs > 0) { loc_master_needs--; }
    allocated_slots = 1;
    nb_fast_clients = 0;
    for (i = 0; i < RADIO_ADDR_TABLE_SIZE; i++) {
        loc_client_needs[i] = 0;
        if (CONF_radio_addr_table_status[i] && TDMA_table_is_fast[i]) {
            nb_fast_clients++;
            loc_client_needs[i] = TDMA_table_uplink_st[i];
            TDMA_table_slots[i] = 1;
            if (loc_client_needs[i] > 0) { loc_client_needs[i]--; }
            allocated_slots++;
        }
    }

    /* 4) 1st allocation pass, round robin */
    remaining_needs = 1;
    while (allocated_slots < 15 && remaining_needs > 0) {
        if (loc_master_needs > 0 && allocated_slots < 15) {
            master_allocated_slots++; loc_master_needs--; allocated_slots++;
        }
        if (loc_master_needs > 0 && allocated_slots < 15 && nb_fast_clients > 1) {   /* master counts twice with >1 client */
            master_allocated_slots++; loc_master_needs--; allocated_slots++;
        }
        remaining_needs = loc_master_needs;
        for (i = 0; i < RADIO_ADDR_TABLE_SIZE; i++) {
            if (CONF_radio_addr_table_status[i] && TDMA_table_is_fast[i] && loc_client_needs[i] > 0 && allocated_slots < 15) {
                TDMA_table_slots[i]++;
                loc_client_needs[i]--;
                allocated_slots++;
                remaining_needs += loc_client_needs[i];
            }
        }
    }

    /* 5) 2nd pass: distribute what is left, even without needs */
    while (allocated_slots < 15) {
        master_allocated_slots++;
        allocated_slots++;
        for (i = 0; i < RADIO_ADDR_TABLE_SIZE; i++) {
            if (CONF_radio_addr_table_status[i] && TDMA_table_is_fast[i] && allocated_slots < 15) {
                TDMA_table_slots[i]++;
                allocated_slots++;
            }
        }
    }

    /* 6) timings */
    time_max_TX_burst = (CONF_reduced_TDMA_slot_duration + CONF_TDMA_slot_margin)
                      + (master_allocated_slots * CONF_TDMA_slot_duration)
                      + ((master_allocated_slots - 1) * CONF_TDMA_slot_margin);
    loc_time_offset = time_max_TX_burst + CONF_TDMA_slot_margin + CONF_TR_margain + CONF_TA_margain;
    for (i = 0; i < RADIO_ADDR_TABLE_SIZE; i++) {
        if (CONF_radio_addr_table_status[i] && TDMA_table_is_fast[i]) {
            local_TA = TDMA_table_TA[i];
            if (local_TA > -2000 && local_TA < 20000) {
                TDMA_table_offset[i] = (loc_time_offset / 10) - (local_TA / 100);
            } else {
                TDMA_table_offset[i] = (loc_time_offset / 10);
            }
            loc_time_offset += TDMA_table_slots[i] * (CONF_TDMA_slot_duration + CONF_TDMA_slot_margin);
        }
    }
    /* multi-frame slots (slow clients) x4 */
    TDMA_offset_multi_frame = loc_time_offset / 10;
    for (i = 0; i < 4 && i < RADIO_ADDR_TABLE_SIZE; i++) {
        if (CONF_radio_addr_table_status[i] && TDMA_table_is_fast[i] == 0) {
            local_TA = TDMA_table_TA[i];
            if (local_TA > -2000 && local_TA < 20000) {
                TDMA_table_offset[i] = TDMA_offset_multi_frame - (local_TA / 100);
            } else {
                TDMA_table_offset[i] = TDMA_offset_multi_frame;
            }
        }
    }
    loc_time_offset += CONF_TDMA_slot_duration + CONF_TDMA_slot_margin;
    TDMA_offset_multi_frame = loc_time_offset / 10;
    for (i = 4; i < RADIO_ADDR_TABLE_SIZE; i++) {
        if (CONF_radio_addr_table_status[i] && TDMA_table_is_fast[i] == 0) {
            local_TA = TDMA_table_TA[i];
            if (local_TA > -2000 && local_TA < 20000) {
                TDMA_table_offset[i] = TDMA_offset_multi_frame - (local_TA / 100);
            } else {
                TDMA_table_offset[i] = TDMA_offset_multi_frame;
            }
        }
    }

    /* ** TDMA allocation frame construction ** */
    TDMA_alloc_frame_raw[0] = 0xFF;                  /* broadcast */
    TDMA_alloc_frame_raw[1] = 0x1F;                  /* protocol = TDMA allocation */
    size_wo_FEC = 2;
    for (i = 0; i < RADIO_ADDR_TABLE_SIZE; i++) {
        if (!CONF_radio_addr_table_status[i]) { continue; }
        TDMA_alloc_frame_raw[size_wo_FEC++] = (uint8_t)i;
        TDMA_alloc_frame_raw[size_wo_FEC++] = TDMA_table_offset[i] & 0xFF;
        TDMA_alloc_frame_raw[size_wo_FEC++] = (TDMA_table_offset[i] & 0xFF00) >> 8;
        if (TDMA_table_is_fast[i] == 1) {
            TDMA_alloc_frame_raw[size_wo_FEC++] = TDMA_table_slots[i] & 0xF;
            TDMA_alloc_frame_raw[size_wo_FEC++] = 0;
        } else {
            TDMA_alloc_frame_raw[size_wo_FEC++] = 1;
            TDMA_alloc_frame_raw[size_wo_FEC++] = 0x20 + (i & 0x03);   /* multi-frame period 2, ID i&3 */
        }
    }
    /* Discovery slot (multi-frame) */
    TDMA_alloc_frame_raw[size_wo_FEC++] = 0x7E;
    TDMA_alloc_frame_raw[size_wo_FEC++] = TDMA_offset_multi_frame & 0xFF;
    TDMA_alloc_frame_raw[size_wo_FEC++] = (TDMA_offset_multi_frame & 0xFF00) >> 8;
    TDMA_alloc_frame_raw[size_wo_FEC++] = 1;
    TDMA_alloc_frame_raw[size_wo_FEC++] = 0x23;
    TDMA_alloc_frame_raw[size_wo_FEC++] = 0xFF;      /* end of TDMA frame */
    if (size_wo_FEC < 66) { size_wo_FEC = 66; }
    size_w_FEC = FEC_SizeWithEncoding(size_wo_FEC);
    rframe_length = (uint8_t)(size_w_FEC + 1 - RADIO_OFFSET_SIZE);

    TX_TDMA_intern_data[0] = 0;                      /* coarse timer, unused */
    TX_TDMA_intern_data[1] = rframe_length;
    (void)FEC_Encode(TDMA_alloc_frame_raw, TX_TDMA_intern_data + 3, size_wo_FEC);
}

static void TDMA_MasterAllocationSlow(void)
{
    for (int i = 0; i < RADIO_ADDR_TABLE_SIZE; i++) {
        if (CONF_radio_addr_table_status[i] && TDMA_table_uplink_usage[i] == 0) {
            TDMA_table_is_fast[i] = 0;
        }
        if (CONF_radio_addr_table_status[i] == 0) {
            TDMA_table_uplink_st[i] = 0;
            TDMA_table_uplink_usage[i] = 32;
            TDMA_table_is_fast[i] = 1;
        }
    }
}

void TDMA_NULL_frame_init(int size)
{
    static uint8_t null_frame[256];              /* only used inside the critical section */
    int size_w_FEC;
    uint8_t rframe_length;

    if (size > 250) { size = 250; }
    size_w_FEC = FEC_SizeWithEncoding(size);
    rframe_length = (uint8_t)(size_w_FEC + 1 - RADIO_OFFSET_SIZE);

    /* Build in place, but keep the ISR from transmitting a half-built frame. The
     * encode takes a few tens of microseconds for the normal 70-byte frame. */
    UBaseType_t s = taskENTER_CRITICAL_FROM_ISR();
    memset(null_frame, 0, sizeof(null_frame));
    null_frame[0] = my_radio_client_ID + parity_bit_elab[my_radio_client_ID & 0x7F];
    null_frame[1] = 0x00;                        /* protocol = NULL frame */
    TX_TDMA_intern_data[0] = 0;
    TX_TDMA_intern_data[1] = rframe_length;
    (void)FEC_Encode(null_frame, TX_TDMA_intern_data + 3, size);
    taskEXIT_CRITICAL_FROM_ISR(s);
}

/** Queue a NULL frame through the normal TX FIFO (diagnostics, 'test tx'). */
BaseType_t TDMA_QueueNullFrame(uint8_t size)
{
    static uint8_t raw[256];
    static uint8_t rframe[352];
    int sz = size, size_w_FEC, rframe_length;
    BaseType_t rc = pdFAIL;

    if (sz < 66) { sz = 66; }
    if (sz > 250) { sz = 250; }
    if (Radio_TxFifoFull(0)) {
        return pdFAIL;
    }
    taskENTER_CRITICAL();                         /* guards the shared static scratch buffers */
    memset(raw, 0, sizeof(raw));
    raw[0] = my_radio_client_ID + parity_bit_elab[my_radio_client_ID & 0x7F];
    raw[1] = 0x00;
    size_w_FEC = FEC_SizeWithEncoding(sz);
    rframe_length = size_w_FEC + 1 - RADIO_OFFSET_SIZE;
    rframe[0] = (uint8_t)((GetMicrosecondTimer() >> 16) & 0xFF);
    rframe[1] = (uint8_t)rframe_length;
    rframe[2] = 0x00;
    size_w_FEC = FEC_Encode(raw, rframe + 3, sz);
    if (Radio_TxFifoWrite(rframe, (uint16_t)(size_w_FEC + 3))) { rc = pdPASS; }
    taskEXIT_CRITICAL();
    return rc;
}

void TDMA_SlaveAllocExploitation(const uint8_t *unFECdata, int unFECsize)
{
    static const uint8_t LUT_multif_mask[16] = { 0, 1, 3, 7, 15, 31, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    int i = 2;                                       /* byte 0: address, byte 1: protocol */
    uint8_t loc_client_ID = unFECdata[2];

    while (loc_client_ID != 0xFF && i < unFECsize) {
        if (loc_client_ID == my_radio_client_ID) {
            uint32_t loc_TDMA_offset = (uint32_t)(unFECdata[i + 1] + (unFECdata[i + 2] << 8)) * 10U;
            uint8_t slot_len = 0x0F & unFECdata[i + 3];
            offset_time_TX_slave = loc_TDMA_offset;
            time_max_TX_burst = (slot_len * CONF_TDMA_slot_duration) + ((slot_len - 1) * CONF_TDMA_slot_margin);
            my_multiframe_ID = 0x0F & unFECdata[i + 4];
            my_multiframe_mask = LUT_multif_mask[(0xF0 & unFECdata[i + 4]) >> 4];
            slave_alloc_RX_age = 0;
        }
        i += 5;
        loc_client_ID = unFECdata[i];
    }
}

/* ============================================================================ */
/* Housekeeping task                                                            */
/* ============================================================================ */

void TDMATask_Init(void)
{
    TDMA_InitAll();
}

#define RADIO_BRINGUP_ATTEMPTS   3
#define RADIO_BRINGUP_GRACE_MS   5000U

static void radio_bringup(void)
{
    TaskHandle_t self = xTaskGetCurrentTaskHandle();
    int ok = 0;

    for (int attempt = 1; attempt <= RADIO_BRINGUP_ATTEMPTS && !ok; attempt++) {
        ok = Radio_ConfigureAll();
        if (!ok) {
            printf("ERROR: Si4463 initialization failed (attempt %d/%d, last CTS byte 0x%02X, CTS timeouts %lu)\r\n",
                   attempt, RADIO_BRINGUP_ATTEMPTS, (unsigned)radio_stats.last_cts_byte,
                   (unsigned long)radio_stats.cts_timeouts);
            vTaskDelay(pdMS_TO_TICKS(200));
        }
    }
    if (ok) {
        printf("Si4463 configured successfully.\r\n");
    } else {
        /* As the original: reboot after 5 s unless someone is typing on the console,
         * so a unit with a dead radio stays reachable for diagnosis. */
        uint32_t rx_before = SerialCLI_RxByteCount();
        printf("Rebooting in 5 s - press any key on the serial console to stay up.\r\n");
        for (uint32_t ms = 0; ms < RADIO_BRINGUP_GRACE_MS; ms += 100U) {
            Watchdog_TaskCheckin(self);
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        if (SerialCLI_RxByteCount() == rx_before) {
            printf("No console input: rebooting.\r\n");
            vTaskDelay(pdMS_TO_TICKS(50));
            NVIC_SystemReset();
        }
        printf("Console input seen: staying up with the radio not configured.\r\n");
    }
    TDMA_NULL_frame_init(70);
    if (CONF_radio.default_state_ON_OFF && ok) {
        Radio_On(1, 0, 1);
    }
}

void vTDMATask(void *argument)
{
    uint32_t slow_ticks = 0;
    (void)argument;

    printf("TDMA task started\r\n");
    radio_bringup();

    for (;;) {
        uint32_t now = GetMicrosecondTimer();

        Watchdog_TaskCheckin(xTaskGetCurrentTaskHandle());

        /* Status LED (original main loop) */
        if (is_TDMA_master) {
            HAL_GPIO_WritePin(LED_CONNECTED_PORT, LED_CONNECTED_PIN,
                              (CONF_radio.state_ON_OFF && ((now >> 19) & 1U)) ? GPIO_PIN_SET : GPIO_PIN_RESET);
        } else {
            HAL_GPIO_WritePin(LED_CONNECTED_PORT, LED_CONNECTED_PIN,
                              (my_client_radio_connexion_state == 2) ? GPIO_PIN_SET : GPIO_PIN_RESET);
        }

        vTaskDelay(pdMS_TO_TICKS(100));

        if (++slow_ticks >= 300U) {                  /* 30 s */
            slow_ticks = 0;
            Radio_PeriodicTemperatureCheck();
        }
    }
}
