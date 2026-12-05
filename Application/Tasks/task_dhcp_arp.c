/**
 ******************************************************************************
 * @file    task_dhcp_arp.c
 * @brief   DHCP Server and ARP Proxy Task Implementation
 *          Handles DHCP IP allocation and ARP proxy for bridged Ethernet
 ******************************************************************************
 * @attention
 *
 * Copyright (c) 2024 STMicroelectronics / F4HDK NPR-70 Project
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 ******************************************************************************
 */

/* Includes ------------------------------------------------------------------*/
#include "task_dhcp_arp.h"
#include "FreeRTOS.h"
#include "task.h"
#include <string.h>
#include <stdio.h>

#include "app_common.h"
#include "w5500_driver.h"

/* Private defines -----------------------------------------------------------*/
#define DHCP_TASK_SOCKET            W5500_SOCK_DHCP  /* W5500 socket index for DHCP */
#define DHCP_SERVER_PORT            67
#define DHCP_CLIENT_PORT            68

/* DHCP Message Types */
#define DHCP_DISCOVER               1
#define DHCP_OFFER                  2
#define DHCP_REQUEST                3
#define DHCP_DECLINE                4
#define DHCP_ACK                    5
#define DHCP_NAK                    6
#define DHCP_RELEASE                7

/* Private typedef -----------------------------------------------------------*/

/**
 * @brief DHCP/ARP table entry
 */
typedef struct {
    uint8_t MAC[6];         /* MAC address */
    uint32_t IP;            /* IP address */
    uint8_t status;         /* 0=Free, 1=Allocating, 2=Allocated, 3=Timeout */
    uint32_t timestamp;     /* Last seen timestamp */
} DHCPARPEntry_t;

/* Private variables ---------------------------------------------------------*/
static DHCPARPEntry_t dhcp_arp_table[DHCP_ARP_TABLE_SIZE];
static DHCPARPStats_t stats = {0};
static W5500_Context_t *pw5500 = NULL;

/* External variables --------------------------------------------------------*/
extern SemaphoreHandle_t xSPI3Mutex;

/* Private function prototypes -----------------------------------------------*/
static int CompareMAC(uint8_t *MAC1, uint8_t *MAC2);
static void DHCPRelease(uint8_t *client_MAC);
static int LookforFreeLANIP(uint8_t *client_MAC, uint8_t *requested_IP, 
                            uint8_t *proposed_IP, int req_type);
static int DHCPServer(void);
static void ARPProxy(const uint8_t *frame);
static void ARPClientAnswerTreatment(const uint8_t *frame);
static void DHCPARPPeriodicFreeTable(void);
static void LinkBounceService(void);

/* Helper functions ----------------------------------------------------------*/

/**
 * @brief Convert 4-byte array to uint32_t IP address
 */
static uint32_t IP_char2int(uint8_t *ip_bytes) {
    return ((uint32_t)ip_bytes[0] << 24) |
           ((uint32_t)ip_bytes[1] << 16) |
           ((uint32_t)ip_bytes[2] << 8) |
           ((uint32_t)ip_bytes[3]);
}

/**
 * @brief Convert uint32_t IP address to 4-byte array
 */
static void IP_int2char(uint32_t ip, uint8_t *ip_bytes) {
    ip_bytes[0] = (ip >> 24) & 0xFF;
    ip_bytes[1] = (ip >> 16) & 0xFF;
    ip_bytes[2] = (ip >> 8) & 0xFF;
    ip_bytes[3] = ip & 0xFF;
}

/**
 * @brief Compare two MAC addresses
 */
static int CompareMAC(uint8_t *MAC1, uint8_t *MAC2) {
    for (int i = 0; i < 6; i++) {
        if (MAC1[i] != MAC2[i]) {
            return 0;
        }
    }
    return 1;
}

/* Public functions ----------------------------------------------------------*/

/**
 * @brief Initialize DHCP/ARP Task
 * @param w5500_ctx Pointer to W5500 driver context
 */
int DHCPARPTask_Init(W5500_Context_t *w5500_ctx) {
    // Reset table
    memset(dhcp_arp_table, 0, sizeof(dhcp_arp_table));
    memset(&stats, 0, sizeof(stats));
    
    // Store W5500 context pointer
    pw5500 = w5500_ctx;
    
    return 0;
}

/**
 * @brief DHCP/ARP Task main function
 */
void vDHCPARPTask(void *argument) {
    TickType_t xLastWakeTime;
    const TickType_t xPeriod = pdMS_TO_TICKS(100);   // 100 ms poll (was 1 s)
    uint32_t periodic_counter = 0;
    
    xLastWakeTime = xTaskGetTickCount();
    
    printf("[DHCP/ARP] Task started\r\n");
    
    for (;;) {
        // Wait for next period
        vTaskDelayUntil(&xLastWakeTime, xPeriod);

        LinkBounceService();
        
        // Run DHCP server if enabled: drain the socket (bounded), a DORA exchange needs 2 round trips
        if (LAN_conf_applied.DHCP_server_active) {
            for (int n = 0; n < 4 && DHCPServer(); n++) { }
        }
        
        // Periodic table maintenance every 10 seconds
        periodic_counter++;
        if (periodic_counter >= 100) {
            periodic_counter = 0;
            DHCPARPPeriodicFreeTable();
        }
    }
}

/**
 * @brief Get DHCP/ARP task statistics
 */
void DHCPARPTask_GetStats(DHCPARPStats_t *pstats) {
    if (pstats != NULL) {
        taskENTER_CRITICAL();
        memcpy(pstats, &stats, sizeof(DHCPARPStats_t));
        taskEXIT_CRITICAL();
    }
}

/* Ethernet link bounce after an address change (original W5500_re_configure_periodic_call):
 * the PHY is held down for LINK_BOUNCE_TICKS x 100 ms so LAN hosts drop stale ARP entries. */
#define LINK_BOUNCE_TICKS   20U
static volatile uint8_t link_bounce_request = 0;
static uint32_t link_bounce_ticks = 0;

static void LinkBounceService(void)
{
    if (link_bounce_request) {
        link_bounce_request = 0;
        if (W5500_WriteByte(pw5500, W5500_PHYCFGR, W5500_COMMON_REG_BLOCK, 0x70) == HAL_OK) {   /* PHY power down */
            link_bounce_ticks = LINK_BOUNCE_TICKS;
            printf("[LAN] address changed: Ethernet link down for 2 s\r\n");
        }
    } else if (link_bounce_ticks > 0U && --link_bounce_ticks == 0U) {
        (void)W5500_WriteByte(pw5500, W5500_PHYCFGR, W5500_COMMON_REG_BLOCK, 0xF8);           /* auto-negotiation */
    }
}

static uint32_t IP_bytes2int(const uint8_t *b)
{
    return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | (uint32_t)b[3];
}

/**
 * @brief Apply current LAN configuration to W5500 network registers
 * @note  Called once at Ethernet task start (original W5500_initial_configure) and after
 *        every LAN change. A change of an already programmed IP or netmask also bounces
 *        the Ethernet link (handled by the DHCP/ARP task).
 */
int DHCPARPTask_ApplyNetworkConfig(void) {
    uint8_t ip_bytes[4];
    uint8_t cur_ip[4] = {0}, cur_mask[4] = {0};
    uint32_t gateway, old_ip, old_mask;

    if (pw5500 == NULL) {
        return -1;
    }

    /* As the original: the modem's own IP stack (telnet/SNMP/DHCP replies) only uses the
     * default route on a master with telnet routing enabled. */
    gateway = (LAN_conf_applied.LAN_def_route_activ && is_telnet_routed && is_TDMA_master)
                  ? LAN_conf_applied.LAN_def_route : 0U;

    (void)W5500_ReadData(pw5500, W5500_SIPR0, W5500_COMMON_REG_BLOCK, cur_ip, 4);
    (void)W5500_ReadData(pw5500, W5500_SUBR0, W5500_COMMON_REG_BLOCK, cur_mask, 4);
    old_ip = IP_bytes2int(cur_ip);
    old_mask = IP_bytes2int(cur_mask);

    IP_int2char(gateway, ip_bytes);
    if (W5500_WriteData(pw5500, W5500_GAR0, W5500_COMMON_REG_BLOCK, ip_bytes, 4) != HAL_OK) {
        return -1;
    }

    IP_int2char(LAN_conf_applied.LAN_subnet_mask, ip_bytes);
    if (W5500_WriteData(pw5500, W5500_SUBR0, W5500_COMMON_REG_BLOCK, ip_bytes, 4) != HAL_OK) {
        return -1;
    }

    if (W5500_WriteData(pw5500, W5500_SHAR0, W5500_COMMON_REG_BLOCK, CONF_modem_MAC, 6) != HAL_OK) {
        return -1;
    }

    IP_int2char(LAN_conf_applied.LAN_modem_IP, ip_bytes);
    if (W5500_WriteData(pw5500, W5500_SIPR0, W5500_COMMON_REG_BLOCK, ip_bytes, 4) != HAL_OK) {
        return -1;
    }

    if (old_ip != 0U &&
        (old_ip != LAN_conf_applied.LAN_modem_IP || old_mask != LAN_conf_applied.LAN_subnet_mask)) {
        link_bounce_request = 1;
    }
    return 0;
}

/**
 * @brief Reset DHCP table
 */
void DHCP_ResetTable(void) {
    taskENTER_CRITICAL();
    for (int i = 0; i < DHCP_ARP_TABLE_SIZE; i++) {
        dhcp_arp_table[i].status = 0;
    }
    taskEXIT_CRITICAL();
}

/**
 * @brief Resolve an IPv4 address to a MAC (port of lookfor_MAC_from_IP()).
 * @note  With the DHCP server active on a client the DHCP leases are authoritative.
 *        Otherwise the ARP cache is used: fresh entries (< timeout/2) are returned
 *        directly, older ones are returned but refreshed with an ARP request, and a
 *        miss triggers an ARP request and returns 0 (caller holds the frame, see
 *        Eth_FlushTempBuffer()). Must be called from the Ethernet task (socket 0 owner).
 */
int DHCP_ARP_LookforMACFromIP(uint8_t *MAC_out, uint32_t IP_addr) {
    int found = 0;
    int need_request = 0;
    int dhcp_mode = (LAN_conf_applied.DHCP_server_active == 1) && !is_TDMA_master;
    uint32_t now = GetMicrosecondTimer();

    taskENTER_CRITICAL();
    for (int i = 0; i < DHCP_ARP_TABLE_SIZE; i++) {
        uint8_t st = dhcp_arp_table[i].status;
        if (dhcp_arp_table[i].IP != IP_addr) continue;
        if (dhcp_mode) {
            if (st != 2) continue;
            memcpy(MAC_out, dhcp_arp_table[i].MAC, 6);
            found = 1;
        } else if (st == 2 || st == 3) {
            uint32_t age_s = (now - dhcp_arp_table[i].timestamp) / 1000000UL;
            if (age_s < DHCP_ARP_TIMEOUT) {
                memcpy(MAC_out, dhcp_arp_table[i].MAC, 6);
                found = 1;
                if (age_s >= DHCP_ARP_TIMEOUT / 2) need_request = 1;   /* refresh */
            } else {
                found = 0;
                need_request = 1;
            }
        }
    }
    if (!dhcp_mode && !found) need_request = 1;
    taskEXIT_CRITICAL();

    if (need_request) {
        ARP_ClientRequest(IP_addr);
    }
    return found;
}

/**
 * @brief Print DHCP/ARP table entries
 */
void DHCP_ARP_PrintEntries(void) {
    uint8_t loc_IP_char[4];
    uint32_t current_time = GetMicrosecondTimer();
    uint32_t age_sec;
    
    printf("\r\nDHCP/ARP Table:\r\n");
    
    taskENTER_CRITICAL();
    for (int i = 0; i < DHCP_ARP_TABLE_SIZE; i++) {
        if (dhcp_arp_table[i].status != 0) {
            IP_int2char(dhcp_arp_table[i].IP, loc_IP_char);
            age_sec = (current_time - dhcp_arp_table[i].timestamp) / 1000000;
            
            printf("   %d: stat:%d IP:%d.%d.%d.%d MAC:%02X:%02X:%02X:%02X:%02X:%02X age:%lusec\r\n",
                   i, dhcp_arp_table[i].status,
                   loc_IP_char[0], loc_IP_char[1], loc_IP_char[2], loc_IP_char[3],
                   dhcp_arp_table[i].MAC[0], dhcp_arp_table[i].MAC[1],
                   dhcp_arp_table[i].MAC[2], dhcp_arp_table[i].MAC[3],
                   dhcp_arp_table[i].MAC[4], dhcp_arp_table[i].MAC[5],
                   age_sec);
        }
    }
    taskEXIT_CRITICAL();
}

/* Private functions ---------------------------------------------------------*/

/**
 * @brief Release DHCP allocation for client
 */
static void DHCPRelease(uint8_t *client_MAC) {
    for (int i = 0; i < DHCP_ARP_TABLE_SIZE; i++) {
        if (CompareMAC(dhcp_arp_table[i].MAC, client_MAC) && dhcp_arp_table[i].status) {
            dhcp_arp_table[i].status = 0;
        }
    }
}

/**
 * @brief Look for free LAN IP address
 * @param client_MAC Client MAC address
 * @param requested_IP Requested IP address
 * @param proposed_IP Output: proposed IP address
 * @param req_type Request type (1=DISCOVER, 3=REQUEST)
 * @retval 0=failed, 1=OK, 3=offer
 */
static int LookforFreeLANIP(uint8_t *client_MAC, uint8_t *requested_IP,
                            uint8_t *proposed_IP, int req_type) {
    int answer = 0;
    int i_previous_alloc = -1;
    int match_previous_alloc = 0;
    int new_alloc_entry = 0;
    uint8_t new_status = 0;
    uint32_t proposed_IP_int = 0xFFFFFFFF;
    uint32_t req_IP_int = IP_char2int(requested_IP);
    
    // 1.1) Look for client MAC in DHCP table
    for (int i = 0; i < DHCP_ARP_TABLE_SIZE; i++) {
        if (CompareMAC(dhcp_arp_table[i].MAC, client_MAC) && dhcp_arp_table[i].status) {
            i_previous_alloc = i;
        }
    }
    
    // 1.2) Check if matches previous allocation
    if (i_previous_alloc != -1) {
        match_previous_alloc = (dhcp_arp_table[i_previous_alloc].IP == req_IP_int);
        
        if (match_previous_alloc) {
            // Total match with previous allocation
            answer = 1;
            if (req_type == 1) {
                dhcp_arp_table[i_previous_alloc].status = 1;
            }
            if (req_type == 3) {
                dhcp_arp_table[i_previous_alloc].status = 2;
                dhcp_arp_table[i_previous_alloc].timestamp = GetMicrosecondTimer();
            }
        }
    }
    
    // 1.3) Check if requested IP is inside range
    int requ_IP_inside_range = 0;
    if ((req_IP_int >= LAN_conf_applied.DHCP_range_start) &&
        (req_IP_int < (LAN_conf_applied.DHCP_range_start + LAN_conf_applied.DHCP_range_size))) {
        requ_IP_inside_range = 1;
    }
    
    // 1.4) Check if requested IP is free
    int req_IP_free = 1;
    for (int i = 0; i < DHCP_ARP_TABLE_SIZE; i++) {
        if ((dhcp_arp_table[i].IP == req_IP_int) &&
            (dhcp_arp_table[i].status == 2) &&
            (i != i_previous_alloc)) {
            req_IP_free = 0;
        }
    }
    
    // 1.5) Synthesis
    int req_IP_agreed = (requ_IP_inside_range && req_IP_free);
    
    // 2.1) Free previous DHCP entry if needed
    if ((i_previous_alloc != -1) && (!match_previous_alloc) && req_IP_agreed) {
        dhcp_arp_table[i_previous_alloc].status = 0;
    }
    
    // 2.2) Look for unallocated IP
    if ((req_type == 1) && (!req_IP_agreed) && (i_previous_alloc == -1)) {
        for (int i = LAN_conf_applied.DHCP_range_size - 1; i >= 0; i--) {
            uint32_t IP_tested = LAN_conf_applied.DHCP_range_start + i;
            int OK_loc = 1;
            
            for (int j = 0; j < DHCP_ARP_TABLE_SIZE; j++) {
                if ((IP_tested == dhcp_arp_table[j].IP) && (dhcp_arp_table[j].status == 2)) {
                    OK_loc = 0;
                }
            }
            
            if (OK_loc) {
                proposed_IP_int = IP_tested;
                new_alloc_entry = 1;
                IP_int2char(proposed_IP_int, proposed_IP);
                new_status = 1;
                answer = 3;
                break;
            }
        }
    }
    
    // 2.3) Answer with previous allocation
    if ((req_type == 1) && (!req_IP_agreed) && (i_previous_alloc != -1)) {
        IP_int2char(dhcp_arp_table[i_previous_alloc].IP, proposed_IP);
        new_status = (req_type == 1) ? 1 : 2;
        if (req_type == 3) {
            dhcp_arp_table[i_previous_alloc].timestamp = GetMicrosecondTimer();
        }
        dhcp_arp_table[i_previous_alloc].status = new_status;
        answer = 3;
    }
    
    // 2.4) New IP agreed, but doesn't match previous allocation
    if ((i_previous_alloc != -1) && (!match_previous_alloc) && req_IP_agreed) {
        memcpy(proposed_IP, requested_IP, 4);
        new_alloc_entry = 1;
        new_status = (req_type == 1) ? 1 : 2;
        answer = 1;
    }
    
    // 2.5) New IP agreed and matches previous allocation
    if ((i_previous_alloc != -1) && match_previous_alloc && req_IP_agreed) {
        memcpy(proposed_IP, requested_IP, 4);
        new_status = (req_type == 1) ? 1 : 2;
        if (req_type == 3) {
            dhcp_arp_table[i_previous_alloc].timestamp = GetMicrosecondTimer();
        }
        dhcp_arp_table[i_previous_alloc].status = new_status;
        answer = 1;
    }
    
    // 2.6) New IP agreed, no previous allocation
    if ((i_previous_alloc == -1) && req_IP_agreed) {
        memcpy(proposed_IP, requested_IP, 4);
        new_alloc_entry = 1;
        new_status = (req_type == 1) ? 1 : 2;
        answer = 1;
    }
    
    // Create new DHCP entry if needed
    if (new_alloc_entry) {
        int free_DHCP_slot = -1;
        for (int i = DHCP_ARP_TABLE_SIZE - 1; i >= 0; i--) {
            if (dhcp_arp_table[i].status != 2) {
                free_DHCP_slot = i;
            }
        }
        
        if (free_DHCP_slot != -1) {
            dhcp_arp_table[free_DHCP_slot].status = new_status;
            if (new_status == 2) {
                dhcp_arp_table[free_DHCP_slot].timestamp = GetMicrosecondTimer();
            }
            dhcp_arp_table[free_DHCP_slot].IP = IP_char2int(proposed_IP);
            memcpy(dhcp_arp_table[free_DHCP_slot].MAC, client_MAC, 6);
        }
    }
    
    return answer;
}

/**
 * @brief DHCP server main function
 */
static int DHCPServer(void) {
    /* Move large buffers to SRAM2 to save main SRAM1 space (1000 bytes saved) */
    static uint8_t RX_data[600] PLACE_IN_SRAM2;
    static uint8_t DHCP_answer[400] PLACE_IN_SRAM2;
    uint8_t client_MAC[6];
    uint8_t session_ID[4];
    uint8_t requested_IP[4] = {0, 0, 0, 0};
    uint8_t proposed_IP[4];
    uint8_t message_type_client = 0;
    uint8_t message_type_server;
    int RX_size, size_UDP;
    int index_opt_answer = 240;
    int loc_status;
    
    // Check for received data on DHCP socket
    RX_size = W5500_GetRxSize(pw5500, DHCP_TASK_SOCKET);
    
    if (RX_size > 0) {
        // Read UDP packet (8-byte header + payload)
        uint32_t src_ip;
        uint16_t src_port;
        size_UDP = (int)W5500_ReadUDP(pw5500, DHCP_TASK_SOCKET, RX_data, sizeof(RX_data), &src_ip, &src_port) + 8;
        
        /* BOOTP header (236) + cookie (4) + at least one option; shorter is not DHCP */
        if (size_UDP >= 8 + 240 + 3 && RX_data[8] == 1) {  // Valid DHCP request
            // Extract client MAC address
            memcpy(client_MAC, RX_data + 36, 6);
            
            // Extract session ID (XID)
            memcpy(session_ID, RX_data + 12, 4);
            
            // Extract requested IP
            memcpy(requested_IP, RX_data + 20, 4);
            
            // Parse DHCP options
            int option_pos = 248;
            uint8_t option_type, option_size;
            
            do {
                if (option_pos + 2 > size_UDP) break;               /* options run past the datagram */
                option_type = RX_data[option_pos];
                option_size = RX_data[option_pos + 1];
                if (option_type != 255 && option_pos + 2 + option_size > size_UDP) break;
                if (option_type == 50 && option_size < 4) break;
                
                switch (option_type) {
                    case 53:  // DHCP Message Type
                        message_type_client = RX_data[option_pos + 2];
                        break;
                    case 50:  // Requested IP Address
                        memcpy(requested_IP, RX_data + option_pos + 2, 4);
                        break;
                    case 54:  // DHCP Server Identifier
                        // Not used in this implementation
                        break;
                }
                
                option_pos += option_size + 2;
            } while ((option_type != 255) && (option_pos < size_UDP));
            
            // Build DHCP answer base
            memset(DHCP_answer, 0, 400);
            DHCP_answer[0] = 0x02;  // Boot Reply
            DHCP_answer[1] = 0x01;  // Ethernet
            DHCP_answer[2] = 0x06;  // Hardware address length
            DHCP_answer[3] = 0x00;  // Hops
            memcpy(DHCP_answer + 4, session_ID, 4);  // Transaction ID
            memcpy(DHCP_answer + 28, client_MAC, 6);  // Client MAC
            DHCP_answer[236] = 0x63;  // Magic cookie
            DHCP_answer[237] = 0x82;
            DHCP_answer[238] = 0x53;
            DHCP_answer[239] = 0x63;
            
            // Look for IP allocation
            loc_status = LookforFreeLANIP(client_MAC, requested_IP, proposed_IP, message_type_client);
            
            // Handle DHCP Discover
            if (message_type_client == DHCP_DISCOVER) {
                memcpy(DHCP_answer + 16, proposed_IP, 4);
                
                message_type_server = DHCP_OFFER;
                
                // Build options
                DHCP_answer[index_opt_answer++] = 53;  // Message Type
                DHCP_answer[index_opt_answer++] = 1;
                DHCP_answer[index_opt_answer++] = message_type_server;
                
                DHCP_answer[index_opt_answer++] = 1;  // Subnet Mask
                DHCP_answer[index_opt_answer++] = 4;
                IP_int2char(LAN_conf_applied.LAN_subnet_mask, DHCP_answer + index_opt_answer);
                index_opt_answer += 4;
                
                if (LAN_conf_applied.LAN_def_route_activ) {
                    DHCP_answer[index_opt_answer++] = 3;  // Router
                    DHCP_answer[index_opt_answer++] = 4;
                    IP_int2char(LAN_conf_applied.LAN_def_route, DHCP_answer + index_opt_answer);
                    index_opt_answer += 4;
                }
                
                if (LAN_conf_applied.LAN_DNS_activ) {
                    DHCP_answer[index_opt_answer++] = 6;  // DNS Server
                    DHCP_answer[index_opt_answer++] = 4;
                    IP_int2char(LAN_conf_applied.LAN_DNS_value, DHCP_answer + index_opt_answer);
                    index_opt_answer += 4;
                }
                
                DHCP_answer[index_opt_answer++] = 51;  // Lease Time
                DHCP_answer[index_opt_answer++] = 4;
                DHCP_answer[index_opt_answer++] = (DHCP_ARP_TIMEOUT >> 8) & 0xFF;
                DHCP_answer[index_opt_answer++] = DHCP_ARP_TIMEOUT & 0xFF;
                DHCP_answer[index_opt_answer++] = 0;
                DHCP_answer[index_opt_answer++] = 0;
                
                DHCP_answer[index_opt_answer++] = 54;  // DHCP Server ID
                DHCP_answer[index_opt_answer++] = 4;
                IP_int2char(LAN_conf_applied.LAN_modem_IP, DHCP_answer + index_opt_answer);
                index_opt_answer += 4;
                
                DHCP_answer[index_opt_answer++] = 255;  // End
                
                // Send DHCP OFFER packet (broadcast to 255.255.255.255:68)
                W5500_SendUDP(pw5500, DHCP_TASK_SOCKET, DHCP_answer, index_opt_answer, 
                              0xFFFFFFFF, DHCP_CLIENT_PORT);
                
                taskENTER_CRITICAL();
                stats.dhcp_offers++;
                taskEXIT_CRITICAL();
            }
            
            // Handle DHCP Request
            if ((message_type_client == DHCP_REQUEST) && (loc_status != 0)) {
                memcpy(DHCP_answer + 16, proposed_IP, 4);
                
                message_type_server = DHCP_ACK;
                
                // Build options (same as OFFER)
                DHCP_answer[index_opt_answer++] = 53;
                DHCP_answer[index_opt_answer++] = 1;
                DHCP_answer[index_opt_answer++] = message_type_server;
                
                DHCP_answer[index_opt_answer++] = 1;
                DHCP_answer[index_opt_answer++] = 4;
                IP_int2char(LAN_conf_applied.LAN_subnet_mask, DHCP_answer + index_opt_answer);
                index_opt_answer += 4;
                
                if (LAN_conf_applied.LAN_def_route_activ) {
                    DHCP_answer[index_opt_answer++] = 3;
                    DHCP_answer[index_opt_answer++] = 4;
                    IP_int2char(LAN_conf_applied.LAN_def_route, DHCP_answer + index_opt_answer);
                    index_opt_answer += 4;
                }
                
                if (LAN_conf_applied.LAN_DNS_activ) {
                    DHCP_answer[index_opt_answer++] = 6;
                    DHCP_answer[index_opt_answer++] = 4;
                    IP_int2char(LAN_conf_applied.LAN_DNS_value, DHCP_answer + index_opt_answer);
                    index_opt_answer += 4;
                }
                
                DHCP_answer[index_opt_answer++] = 51;
                DHCP_answer[index_opt_answer++] = 4;
                DHCP_answer[index_opt_answer++] = (DHCP_ARP_TIMEOUT >> 8) & 0xFF;
                DHCP_answer[index_opt_answer++] = DHCP_ARP_TIMEOUT & 0xFF;
                DHCP_answer[index_opt_answer++] = 0;
                DHCP_answer[index_opt_answer++] = 0;
                
                DHCP_answer[index_opt_answer++] = 54;
                DHCP_answer[index_opt_answer++] = 4;
                IP_int2char(LAN_conf_applied.LAN_modem_IP, DHCP_answer + index_opt_answer);
                index_opt_answer += 4;
                
                DHCP_answer[index_opt_answer++] = 255;
                
                // Send DHCP ACK packet (broadcast to 255.255.255.255:68)
                W5500_SendUDP(pw5500, DHCP_TASK_SOCKET, DHCP_answer, index_opt_answer, 
                              0xFFFFFFFF, DHCP_CLIENT_PORT);
                
                taskENTER_CRITICAL();
                stats.dhcp_acks++;
                taskEXIT_CRITICAL();
            }
            
            // Handle DHCP Request NAK
            if ((message_type_client == DHCP_REQUEST) && (loc_status == 0)) {
                message_type_server = DHCP_NAK;
                
                DHCP_answer[index_opt_answer++] = 53;
                DHCP_answer[index_opt_answer++] = 1;
                DHCP_answer[index_opt_answer++] = message_type_server;
                DHCP_answer[index_opt_answer++] = 255;
                
                // Send DHCP NAK packet (broadcast to 255.255.255.255:68)
                W5500_SendUDP(pw5500, DHCP_TASK_SOCKET, DHCP_answer, index_opt_answer, 
                              0xFFFFFFFF, DHCP_CLIENT_PORT);
                
                taskENTER_CRITICAL();
                stats.dhcp_naks++;
                taskEXIT_CRITICAL();
            }
            
            // Handle DHCP Release
            if (message_type_client == DHCP_RELEASE) {
                DHCPRelease(client_MAC);
                
                taskENTER_CRITICAL();
                stats.dhcp_releases++;
                taskEXIT_CRITICAL();
            }
        }
        return 1;       /* a datagram was consumed */
    }
    return 0;
}

/* ---- ARP (port of DHCP_ARP.cpp ARP_proxy / ARP_client_request / ARP_client_answer_treatment)
 * All ARP frames are complete Ethernet frames sent on the MACRAW socket by the Ethernet
 * task. Offsets are frame-relative: ptype [16..17], opcode [20..21], sender MAC [22],
 * sender IP [28], target MAC [32], target IP [38]. */

/** Proxy-ARP: answer for IPs that live on the other side of the radio link. */
static void ARPProxy(const uint8_t *frame) {
    uint32_t client_IP    = IP_char2int((uint8_t *)frame + 28);   /* request sender */
    uint32_t requested_IP = IP_char2int((uint8_t *)frame + 38);   /* request target */
    int answer_needed = 0;
    uint8_t reply[42];

    if (requested_IP == LAN_conf_applied.LAN_modem_IP) {
        return;                                    /* only answer for non-modem IPs */
    }
    if (is_TDMA_master) {
        /* Master (and FDD down) answers for every IP in the radio range */
        if ((requested_IP >= CONF_radio_IP_start) &&
            (requested_IP < (CONF_radio_IP_start + CONF_radio_IP_size))) {
            answer_needed = 1;
        }
    } else {
        /* Client answers for IPs inside the subnet that are not in its own range */
        int in_subnet = (requested_IP & LAN_conf_applied.LAN_subnet_mask) ==
                        (LAN_conf_applied.LAN_modem_IP & LAN_conf_applied.LAN_subnet_mask);
        int in_client = (requested_IP >= LAN_conf_applied.DHCP_range_start) &&
                        (requested_IP < (LAN_conf_applied.DHCP_range_start +
                                         LAN_conf_applied.DHCP_range_size));
        if (in_subnet && !in_client) answer_needed = 1;
    }
    if (!answer_needed) return;

    memcpy(reply + 0, frame + 22, 6);              /* dest MAC = requester */
    memcpy(reply + 6, CONF_modem_MAC, 6);          /* src MAC  = modem */
    reply[12] = 0x08; reply[13] = 0x06;            /* ARP */
    reply[14] = 0x00; reply[15] = 0x01;            /* HW type Ethernet */
    reply[16] = 0x08; reply[17] = 0x00;            /* IPv4 */
    reply[18] = 0x06; reply[19] = 0x04;
    reply[20] = 0x00; reply[21] = 0x02;            /* reply */
    memcpy(reply + 22, CONF_modem_MAC, 6);         /* sender MAC = modem */
    IP_int2char(requested_IP, reply + 28);         /* sender IP  = proxied IP */
    memcpy(reply + 32, frame + 22, 6);             /* target MAC = requester */
    IP_int2char(client_IP, reply + 38);

    if (Eth_SendRawFrame(reply, sizeof(reply)) == 0) {
        taskENTER_CRITICAL();
        stats.arp_replies++;
        taskEXIT_CRITICAL();
    }
}

/** Ask the LAN who owns IP_requested (we are the sender). */
void ARP_ClientRequest(uint32_t IP_requested) {
    uint8_t pkt[42];

    memset(pkt, 0xFF, 6);                          /* broadcast */
    memcpy(pkt + 6, CONF_modem_MAC, 6);
    pkt[12] = 0x08; pkt[13] = 0x06;
    pkt[14] = 0x00; pkt[15] = 0x01;
    pkt[16] = 0x08; pkt[17] = 0x00;
    pkt[18] = 0x06; pkt[19] = 0x04;
    pkt[20] = 0x00; pkt[21] = 0x01;                /* request */
    memcpy(pkt + 22, CONF_modem_MAC, 6);
    IP_int2char(LAN_conf_applied.LAN_modem_IP, pkt + 28);
    memset(pkt + 32, 0, 6);
    IP_int2char(IP_requested, pkt + 38);
    (void)Eth_SendRawFrame(pkt, sizeof(pkt));
}

/** Learn the sender of an ARP reply addressed to us, then release a held frame. */
static void ARPClientAnswerTreatment(const uint8_t *frame) {
    uint32_t sender_IP = IP_char2int((uint8_t *)frame + 28);
    uint32_t target_IP = IP_char2int((uint8_t *)frame + 38);
    const uint8_t *sender_MAC = frame + 22;

    if (target_IP == LAN_conf_applied.LAN_modem_IP) {
        int idx = -1;
        taskENTER_CRITICAL();
        for (int i = 0; i < DHCP_ARP_TABLE_SIZE; i++) {
            if (dhcp_arp_table[i].IP == sender_IP && dhcp_arp_table[i].status != 0) idx = i;
        }
        if (idx < 0) {
            for (int i = DHCP_ARP_TABLE_SIZE - 1; i >= 0; i--) {
                if (dhcp_arp_table[i].status == 0) idx = i;
            }
        }
        if (idx >= 0) {
            memcpy(dhcp_arp_table[idx].MAC, sender_MAC, 6);
            dhcp_arp_table[idx].IP = sender_IP;
            dhcp_arp_table[idx].status = 2;
            dhcp_arp_table[idx].timestamp = GetMicrosecondTimer();
            stats.arp_learned++;
        }
        taskEXIT_CRITICAL();
    }
    Eth_FlushTempBuffer(sender_IP);
}

/**
 * @brief Entry point for ARP frames received on the MACRAW socket
 * @param frame Complete Ethernet frame (header included, MACRAW length prefix removed)
 */
void ARP_RxPacketTreatment(const uint8_t *frame, int size) {
    uint16_t ptype, opcode;

    if (size < 42) return;
    ptype  = (uint16_t)((frame[16] << 8) | frame[17]);
    opcode = (uint16_t)((frame[20] << 8) | frame[21]);
    if (ptype != 0x0800) return;

    if (opcode == 0x0001) {                        /* request */
        if (IP_char2int((uint8_t *)frame + 28) != IP_char2int((uint8_t *)frame + 38)) {
            taskENTER_CRITICAL(); stats.arp_requests++; taskEXIT_CRITICAL();
            ARPProxy(frame);                       /* gratuitous ARP is ignored */
        }
    } else if (opcode == 0x0002) {                 /* reply */
        /* Only learn when we are not a DHCP server (the DHCP table is authoritative) */
        if (LAN_conf_applied.DHCP_server_active == 0 || is_TDMA_master) {
            ARPClientAnswerTreatment(frame);
        }
    }
}

/**
 * @brief Periodic table cleanup
 */
static void DHCPARPPeriodicFreeTable(void) {
    uint32_t current_time = GetMicrosecondTimer();
    uint32_t timeout_us = DHCP_ARP_TIMEOUT * 1000000UL;
    int freed = 0;
    
    taskENTER_CRITICAL();
    for (int i = 0; i < DHCP_ARP_TABLE_SIZE; i++) {
        uint32_t age = current_time - dhcp_arp_table[i].timestamp;
        if (dhcp_arp_table[i].status == 2 && age > timeout_us) {
            dhcp_arp_table[i].status = 3;           /* timeout stage 1 (as in the original) */
            freed++;
        } else if (dhcp_arp_table[i].status == 3 && age > 2U * timeout_us && age < 0x80000000UL) {
            /* The 32-bit µs age wraps after ~71 min; drop stale entries well before that
             * so a wrapped age can never make an old MAC look fresh again. */
            dhcp_arp_table[i].status = 0;
        }
    }
    
    if (freed > 0) {
        stats.table_timeouts += freed;
    }
    
    // Update current table entry count
    stats.table_entries = 0;
    for (int i = 0; i < DHCP_ARP_TABLE_SIZE; i++) {
        if (dhcp_arp_table[i].status != 0) {
            stats.table_entries++;
        }
    }
    taskEXIT_CRITICAL();
}
