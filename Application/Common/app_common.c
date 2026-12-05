/**
  ******************************************************************************
  * @file    app_common.c
  * @brief   Common application variables and functions
  ******************************************************************************
  */

#include "app_common.h"
#include "stm32l4xx_hal.h"
#include "ext_sram_driver.h"

/* External handles (defined in main.c) */
extern TIM_HandleTypeDef htim2;
extern ExtSRAM_Context_t hsram;

/* Global configuration structures */
LAN_conf_T LAN_conf_applied = {
    .LAN_modem_IP = 0xC0A80A01,      /* 192.168.10.1 */
    .DHCP_range_start = 0xC0A80A10,  /* 192.168.10.16 */
    .DHCP_range_size = 16,
    .LAN_subnet_mask = 0xFFFFFF00,   /* 255.255.255.0 */
    .LAN_def_route = 0,
    .LAN_def_route_activ = 0,
    .LAN_DNS_activ = 0,
    .LAN_DNS_value = 0,
    .DHCP_server_active = 0
};

RadioConfig_t CONF_radio = {
    .modulation = 20,
    .default_state_ON_OFF = 0,
    .state_ON_OFF = 0,
    .master_FDD = 0,
    .long_preamble_duration_for_TA = 1000,
    .addr_table_status = {0},
    .addr_table_IP_begin = {0}
};

/* Radio address table (separate arrays) */
char CONF_radio_my_callsign[16] = "MYCALL";
char CONF_radio_master_callsign[16] = "MASTER";
uint32_t CONF_radio_addr_table_IP_begin[RADIO_ADDR_TABLE_SIZE] = {0};
uint32_t CONF_radio_addr_table_IP_size[RADIO_ADDR_TABLE_SIZE] = {0};
char CONF_radio_addr_table_callsign[RADIO_ADDR_TABLE_SIZE][16] = {{0}};
uint8_t CONF_radio_addr_table_status[RADIO_ADDR_TABLE_SIZE] = {0};
uint32_t CONF_radio_addr_table_date[RADIO_ADDR_TABLE_SIZE] = {0};
uint32_t CONF_radio_IP_start = 0xC0A80A00;  /* 192.168.10.0 */
uint32_t CONF_radio_IP_size = 256;
uint32_t CONF_radio_IP_size_requested = 16;
uint8_t CONF_radio_static_IP_requested = 0;

/* Radio signal quality arrays */
volatile uint16_t radio_addr_table_RSSI[RADIO_ADDR_TABLE_SIZE] = {0};
volatile uint16_t radio_addr_table_BER[RADIO_ADDR_TABLE_SIZE] = {0};

/* Global state variables */
volatile uint8_t is_TDMA_master = 0;
volatile uint8_t is_SRAM_ext = 0;
volatile uint8_t is_telnet_active = 0;
volatile uint8_t is_telnet_routed = 0;          /* Telnet traffic routing */
volatile uint8_t my_client_radio_connexion_state = 0;
uint8_t my_radio_client_ID = 0;  /* Default client ID */

/* RX FIFO - Move to SRAM2 to save main SRAM1 space (512 bytes saved) */
uint8_t RX_FIFO_data[RX_FIFO_SIZE] PLACE_IN_SRAM2;
volatile uint16_t RX_FIFO_WR_point = 0;
volatile uint16_t RX_FIFO_RD_point = 0;
volatile uint16_t RX_FIFO_last_received = 0;
volatile uint16_t RX_size_remaining = 0;

/* TDMA timing */
volatile uint32_t TDMA_slave_last_master_top = 0;
volatile int32_t TDMA_table_TA[RADIO_ADDR_TABLE_SIZE] = {0};

/* TDMA allocation and timing (master mode) */
volatile uint32_t time_max_TX_burst = 0;            /* Maximum TX burst time in microseconds */
volatile uint32_t offset_time_TX_slave = 0;         /* Client TX timing offset */
volatile uint32_t TDMA_offset_multi_frame = 0;      /* Multi-frame timing offset */
volatile uint8_t master_allocated_slots = 0;        /* Number of slots allocated to master */

/* TDMA configuration parameters (timing in microseconds) */
uint32_t CONF_TDMA_frame_duration = 100000;         /* 100ms frame duration */
uint32_t CONF_TDMA_slot_duration = 6840;            /* Individual slot duration */
uint32_t CONF_reduced_TDMA_slot_duration = 3130;    /* Reduced slot duration */
uint32_t CONF_TDMA_slot_margin = 300;               /* Margin between slots */
uint32_t CONF_TR_margain = 1300;                    /* TX/RX transition margin */
uint32_t CONF_TA_margain = 2000;                    /* Timing advance margin */
uint32_t CONF_delay_prepTX1_2_TX = 530;             /* Delay from prep to TX */

/* Scratch for RadioTx_Enqueue (SRAM2, serialized by a critical section) */
static RadioRxPacket_t radio_tx_scratch PLACE_IN_SRAM2;

/* TDMA TX buffers (in SRAM2 to save space) */
uint8_t TX_TDMA_intern_data[400] PLACE_IN_SRAM2;    /* TDMA allocation frame buffer */

/* Statistics */
volatile uint32_t RSSI_total_stat = 0;
volatile uint32_t RSSI_stat_pkt_nb = 0;
volatile uint32_t RX_Eth_IPv4_counter = 0;
volatile uint32_t TX_radio_IPv4_counter = 0;
volatile uint32_t RX_radio_IPv4_counter = 0;
volatile uint8_t connect_rejection_reason = 0;

/* Temperature monitoring */
volatile uint8_t G_need_temperature_check = 0;
volatile uint8_t G_temperature_SI4463 = 0;

/* Configuration parameters */
int CONF_signaling_period = 3;              /* Default 3 seconds */
uint32_t CONF_radio_timeout_small = 1000000; /* 1 second in microseconds */
uint8_t CONF_radio_network_ID = 0;          /* Default network ID 0 */
uint16_t CONF_frequency_HD = 17000;         /* Default 437.000 MHz (17MHz offset from 420MHz) */
int16_t CONF_freq_shift = 0;                /* Frequency shift in kHz (default 0) */
uint8_t CONF_radio_PA_PWR = 0x7F;           /* RF power (default 127 = max) */
uint32_t CONF_master_down_IP = 0;           /* Master FDD down IP address */
uint8_t CONF_modem_MAC[6] = {0x4E, 0x46, 0x50, 0x52, 0x00, 0x01}; /* NFPR:00:01 */

/* Downlink signal quality */
volatile uint8_t downlink_RSSI = 0;
volatile uint16_t downlink_BER = 0;
volatile uint16_t G_downlink_RSSI = 0;
volatile uint16_t G_downlink_BER = 0;

/* Radio address table statistics */
volatile uint16_t G_radio_addr_table_RSSI[RADIO_ADDR_TABLE_SIZE] = {0};
volatile uint16_t G_radio_addr_table_BER[RADIO_ADDR_TABLE_SIZE] = {0};

/* TIM2 microsecond timer overflow counter */
volatile uint32_t g_microsecond_timer_overflow = 0;

/* Active buffer sizes - always use external SRAM (now mandatory) */
uint16_t RX_FIFO_SIZE_ACTIVE = RX_FIFO_SIZE_EXTERNAL;

/**
 * @brief Get active RX FIFO size (always external SRAM size)
 */
uint16_t GetActiveRxFifoSize(void) {
    /* External SRAM is mandatory, always return external size */
    return RX_FIFO_SIZE_EXTERNAL;
}

/**
 * @brief Get active radio packet data size (always external SRAM size)
 */
uint16_t GetActiveRadioPacketDataSize(void) {
    /* External SRAM is mandatory, always return external size */
    return RADIO_PACKET_DATA_SIZE_EXTERNAL;
}

/**
 * @brief Get active ethernet packet data size (always external SRAM size)
 */
uint16_t GetActiveEthernetPacketDataSize(void) {
    /* External SRAM is mandatory, always return external size */
    return ETHERNET_PACKET_DATA_SIZE_EXTERNAL;
}

/**
 * @brief Get current microsecond timestamp from TIM2
 * @return Current timestamp in microseconds (32-bit counter)
 */
uint32_t GetMicrosecondTimer(void)
{
    /* TIM2 is a 32-bit free-running 1 MHz counter; a single aligned read is atomic
     * and safe from ISR context (no critical section needed). */
    uint32_t timer_value = __HAL_TIM_GET_COUNTER(&htim2);

    return timer_value;
}

/**
 * @brief Copy a payload into the radio TX queue without a large stack frame.
 * @note  Callable from any task; the shared scratch item is protected by a short
 *        critical section (memcpy + zero-timeout queue send).
 */
BaseType_t RadioTx_Enqueue(const uint8_t *payload, uint16_t length)
{
    BaseType_t rc;

    if (payload == NULL || xRadioTxQueue == NULL ||
        length == 0 || length > RADIO_PACKET_DATA_SIZE_EXTERNAL) {
        return pdFAIL;
    }

    taskENTER_CRITICAL();
    radio_tx_scratch.timestamp = 0;
    radio_tx_scratch.rssi = 0;
    radio_tx_scratch.length = length;
    memcpy(radio_tx_scratch.data, payload, length);
    rc = xQueueSend(xRadioTxQueue, &radio_tx_scratch, 0);
    taskEXIT_CRITICAL();

    return rc;
}

/**
 * @brief Initialize global variables
 */
void InitializeGlobalVariables(void)
{
    int i;
    
    /* Set active FIFO size to external SRAM size (mandatory) */
    RX_FIFO_SIZE_ACTIVE = RX_FIFO_SIZE_EXTERNAL;
    
    /* Reset FIFO pointers */
    RX_FIFO_WR_point = 0;
    RX_FIFO_RD_point = 0;
    RX_FIFO_last_received = 0;
    RX_size_remaining = 0;
    
    /* Clear external SRAM RX FIFO area */
    /* Note: This runs before scheduler, so ExtSRAM may not be init'd yet.
     * The actual clearing should happen after SRAM init in main.c */
    if (is_SRAM_ext) {
        /* Clear external SRAM RX FIFO area - use external size */
        uint8_t zero_buf[256] = {0};
        for (uint32_t addr = 0; addr < RX_FIFO_SIZE_EXTERNAL; addr += 256) {
            ExtSRAM_Write(&hsram, zero_buf, SRAM_RX_FIFO_BASE_ADDR + addr, 256);
        }
    }
    /* RX_FIFO_data (SRAM2) is the fallback when no external SRAM is fitted */
    
    /* Reset radio address table */
    for (i = 0; i < RADIO_ADDR_TABLE_SIZE; i++) {
        CONF_radio.addr_table_status[i] = 0;
        CONF_radio.addr_table_IP_begin[i] = 0;
        TDMA_table_TA[i] = 0;
    }
    
    /* Reset statistics */
    RSSI_total_stat = 0;
    RSSI_stat_pkt_nb = 0;
    RX_Eth_IPv4_counter = 0;
    TX_radio_IPv4_counter = 0;
    RX_radio_IPv4_counter = 0;
    
    /* Reset state variables */
    is_TDMA_master = 0;
    is_telnet_active = 0;
    my_client_radio_connexion_state = 0;
    G_need_temperature_check = 0;
    TDMA_slave_last_master_top = 0;
}

/* RX FIFO accessors: external SRAM when fitted (is_SRAM_ext), otherwise the
 * internal SRAM2 array. Offsets are already reduced modulo the FIFO size. */
void RX_FIFO_Write(uint16_t offset, const uint8_t *data, uint16_t length) {
    if (is_SRAM_ext) {
        ExtSRAM_Write(&hsram, data, SRAM_RX_FIFO_BASE_ADDR + offset, length);
    } else if ((uint32_t)offset + length <= RX_FIFO_SIZE) {
        memcpy(&RX_FIFO_data[offset], data, length);
    }
}

void RX_FIFO_Read(uint16_t offset, uint8_t *data, uint16_t length) {
    if (is_SRAM_ext) {
        ExtSRAM_Read(&hsram, data, SRAM_RX_FIFO_BASE_ADDR + offset, length);
    } else if ((uint32_t)offset + length <= RX_FIFO_SIZE) {
        memcpy(data, &RX_FIFO_data[offset], length);
    }
}

void RX_FIFO_WriteByte(uint16_t offset, uint8_t byte) {
    if (is_SRAM_ext) {
        ExtSRAM_Write(&hsram, &byte, SRAM_RX_FIFO_BASE_ADDR + offset, 1);
    } else if (offset < RX_FIFO_SIZE) {
        RX_FIFO_data[offset] = byte;
    }
}

uint8_t RX_FIFO_ReadByte(uint16_t offset) {
    uint8_t byte = 0;
    if (is_SRAM_ext) {
        ExtSRAM_Read(&hsram, &byte, SRAM_RX_FIFO_BASE_ADDR + offset, 1);
    } else if (offset < RX_FIFO_SIZE) {
        byte = RX_FIFO_data[offset];
    }
    return byte;
}

/************************ (C) COPYRIGHT NPR-70 FreeRTOS Port *****END OF FILE****/
