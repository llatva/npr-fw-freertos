/*
  ******************************************************************************
  * @file    cli_commands.c
  * @brief   Common CLI command processing implementation
  ******************************************************************************
  */

/* Includes ------------------------------------------------------------------*/
#include "cli_commands.h"
#include "app_common.h"
#include "config_flash.h"
#include "pkt_store.h"
#include "task_radio_combined.h"
#include "radio_core.h"
#include "task_monitor.h"
#include "task_tdma.h"
#include "task_dhcp_arp.h"
#include "task_signaling.h"
#include "task_ethernet.h"
#include "main.h"
#include "FreeRTOS.h"
#include "task.h"
#include "queue.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

/* Private defines -----------------------------------------------------------*/
#define CMD_RESULT_NORMAL  0
#define CMD_RESULT_EXIT    1
#define CMD_RESULT_REBOOT  2

/* Bitmask describing runtime side effects required after a successful set command. */
#define CLI_SET_APPLY_NONE                     0x0000U
#define CLI_SET_APPLY_NETCFG                   0x0001U
#define CLI_SET_APPLY_DHCP_RESET               0x0002U
#define CLI_SET_APPLY_RADIO_QUEUE_RESET        0x0004U
#define CLI_SET_APPLY_CLIENT_RECONNECT         0x0008U
#define CLI_SET_APPLY_RADIO_RECONFIG_REQUIRED  0x0010U

/* Private function prototypes -----------------------------------------------*/
static void CLI_AppendText(char *buffer, uint16_t buffer_size, int *len, const char *text);
static void CLI_ApplySetSideEffects(uint32_t flags, char *buffer, uint16_t buffer_size, int *len);
static int CLI_RunNullFrameTxTest(uint16_t frame_count, uint16_t *queued, uint16_t *dropped);

/* Private functions ---------------------------------------------------------*/

static void CLI_AppendText(char *buffer, uint16_t buffer_size, int *len, const char *text) {
    int written;

    if (buffer == NULL || len == NULL || text == NULL) {
        return;
    }

    if (*len < 0) {
        *len = 0;
    }

    if ((uint16_t)*len >= (buffer_size - 1U)) {
        return;
    }

    written = snprintf(buffer + *len, buffer_size - (uint16_t)*len, "%s", text);
    if (written > 0) {
        *len += written;
    }
}

static void CLI_ApplySetSideEffects(uint32_t flags, char *buffer, uint16_t buffer_size, int *len) {
    /* Apply network-layer changes immediately when safe to keep runtime state aligned with CLI config. */
    if ((flags & CLI_SET_APPLY_NETCFG) != 0U) {
        if (DHCPARPTask_ApplyNetworkConfig() == 0) {
            CLI_AppendText(buffer, buffer_size, len, "LAN parameters applied to W5500.\r\n");
            if ((flags & CLI_SET_APPLY_DHCP_RESET) != 0U) {
                DHCP_ResetTable();
                CLI_AppendText(buffer, buffer_size, len, "DHCP/ARP table reset.\r\n");
            }
        } else {
            CLI_AppendText(buffer, buffer_size, len, "WARNING: LAN apply failed, reboot may be required.\r\n");
        }
    }

    if ((flags & CLI_SET_APPLY_RADIO_QUEUE_RESET) != 0U) {
        /* Drop stale frames that were built for old config to avoid mixed-parameter TX bursts. */
        Radio_TxFifoFlush();
        CLI_AppendText(buffer, buffer_size, len, "Radio TX queue flushed.\r\n");
    }

    if ((flags & CLI_SET_APPLY_CLIENT_RECONNECT) != 0U) {
        if (!is_TDMA_master) {
            Signaling_TriggerConnect();
            CLI_AppendText(buffer, buffer_size, len, "Client reconnection triggered.\r\n");
        }
    }

    if ((flags & CLI_SET_APPLY_RADIO_RECONFIG_REQUIRED) != 0U) {
        /* Safe-apply flow: stop the radio, reprogram the Si4463, restart if it was running.
         * (If the radio is OFF the new parameters are applied by the next 'radio on'.) */
        Radio_OffIfNecessary(1);
        Radio_RestartIfNecessary(1, 1, 0);
        CLI_AppendText(buffer, buffer_size, len, "Radio PHY reconfigured.\r\n");
    }
}

static int CLI_RunNullFrameTxTest(uint16_t frame_count, uint16_t *queued, uint16_t *dropped) {
    uint16_t q = 0;
    uint16_t d = 0;

    if (queued != NULL) {
        *queued = 0;
    }
    if (dropped != NULL) {
        *dropped = 0;
    }

    if (!CONF_radio.state_ON_OFF) {
        return -1;
    }

    /* Use TDMA null-frame generation for a deterministic queue/air-path exercise without payload crafting. */
    for (uint16_t i = 0; i < frame_count; i++) {
        if (TDMA_QueueNullFrame(70) == pdPASS) {
            q++;
        } else {
            d++;
            vTaskDelay(pdMS_TO_TICKS(1));
        }
    }

    if (queued != NULL) {
        *queued = q;
    }
    if (dropped != NULL) {
        *dropped = d;
    }

    return 0;
}

/* Public functions ----------------------------------------------------------*/

/**
 * @brief Initialize CLI context
 */
void CLI_Init(CLI_Context_t *ctx, CLI_OutputFunc_t output_func, 
              void *user_data,
              uint8_t *response_buffer, uint16_t buffer_size) {
    ctx->output_func = output_func;
    ctx->user_data = user_data;
    ctx->response_buffer = response_buffer;
    ctx->response_size = buffer_size;
    ctx->cancel_poll = NULL;
}

/**
 * @brief Send welcome message
 */
void CLI_SendWelcome(CLI_Context_t *ctx) {
    const char *welcome = 
        "\r\n"
        "===============================================================\r\n"
        "  NPR modem firmware " FW_VERSION "\r\n"
        "  Originally by Guillaume F4HDK, FreeRTOS port by Lasse OH3HZB\r\n"
        "  Type 'help' for help\r\n"
        "===============================================================\r\n";
    
    if (ctx->output_func) {
        ctx->output_func((const uint8_t *)welcome, strlen(welcome), ctx->user_data);
    }
}

/**
 * @brief Send prompt
 */
void CLI_SendPrompt(CLI_Context_t *ctx) {
    /* <empty line>
     * NPR STATUS: mode=..., f=..., radio=..., RF_power=.., modulation=... Type 'help' to see help.
     * CLI@CALLSIGN>                                                                              */
    char prompt[176];
    const char *call = (CONF_radio_my_callsign[2] != 0) ? CONF_radio_my_callsign + 2 : "-";
    int n = snprintf(prompt, sizeof(prompt),
                     "\r\nNPR STATUS: mode=%s, f=%u.%03u, radio=%s, RF_power=%u, modulation=%u. "
                     "Type 'help' to see help.\r\nCLI@%.15s> ",
                     is_TDMA_master ? "master" : "client",
                     (unsigned)(420 + (CONF_frequency_HD / 1000)), (unsigned)(CONF_frequency_HD % 1000),
                     CONF_radio.state_ON_OFF ? "on" : "off",
                     (unsigned)CONF_radio_PA_PWR, (unsigned)CONF_radio.modulation, call);
    if (n > (int)sizeof(prompt) - 1) { n = (int)sizeof(prompt) - 1; }
    if (ctx->output_func && n > 0) {
        ctx->output_func((const uint8_t *)prompt, (uint16_t)n, ctx->user_data);
    }
}


/* ping <ip> [count]: ICMP echo over the radio. Blocks the CLI task until done or Ctrl+C. */
#define PING_TIMEOUT_MS    5000U   /* radio round trips are slow (TDMA frames) */
#define PING_INTERVAL_MS   1000U
#define PING_MAX_COUNT     1000U

static void CLI_Print(CLI_Context_t *ctx, const char *text)
{
    if (ctx->output_func) ctx->output_func((const uint8_t *)text, (uint16_t)strlen(text), ctx->user_data);
}

static int CLI_ParseIPv4(const char *s, uint32_t *out)
{
    uint32_t ip = 0;
    for (int i = 0; i < 4; i++) {
        char *end;
        unsigned long v = strtoul(s, &end, 10);
        if (end == s || v > 255UL) return 0;
        ip = (ip << 8) | (uint32_t)v;
        s = end;
        if (i < 3) { if (*s != '.') return 0; s++; }
    }
    if (*s != '\0') return 0;
    *out = ip;
    return 1;
}

static void CLI_Ping(CLI_Context_t *ctx, const char *ip_txt, const char *count_txt)
{
    static uint16_t ping_id;
    char line[96];
    uint32_t dst, count = 3, sent = 0, rcvd = 0;
    int cancelled = 0;

    if (ctx->cancel_poll == NULL) { CLI_Print(ctx, "ping: only available from serial/telnet console\r\n"); return; }
    if (!CLI_ParseIPv4(ip_txt, &dst)) { CLI_Print(ctx, "Usage: ping <ip address> [count]\r\n"); return; }
    if (count_txt[0] != '\0') {
        char *end;
        unsigned long c = strtoul(count_txt, &end, 10);
        if (*end != '\0' || c < 1UL || c > PING_MAX_COUNT) {
            CLI_Print(ctx, "ping: count must be 1-1000\r\n");
            return;
        }
        count = (uint32_t)c;
    }
    if (!CONF_radio.state_ON_OFF) { CLI_Print(ctx, "ping: radio is off\r\n"); return; }

    ping_id++;
    snprintf(line, sizeof(line), "PING %s over radio, %lu request(s). Press Ctrl+C to stop.\r\n",
             ip_txt, (unsigned long)count);
    CLI_Print(ctx, line);

    for (uint32_t seq = 0; seq < count && !cancelled; seq++) {
        TickType_t t0;
        uint32_t src, rtt;
        uint8_t ttl;
        int r = Eth_PingSend(dst, ping_id, (uint16_t)seq);

        if (r != 0) {
            CLI_Print(ctx, (r == -1) ? "ping: no radio route to that address (link down, or not a radio destination)\r\n"
                                     : "ping: radio TX queue busy, request not sent\r\n");
            break;
        }
        sent++;
        t0 = xTaskGetTickCount();
        int got = 0;
        /* Wait for the reply (or the timeout), then pad to the interval so requests are paced */
        for (;;) {
            uint32_t el = (uint32_t)(xTaskGetTickCount() - t0) * 1000U / configTICK_RATE_HZ;
            if (ctx->cancel_poll(ctx->user_data)) { cancelled = 1; break; }
            if (!got && Eth_PingGetReply(&src, &ttl, &rtt)) {
                got = 1;
                rcvd++;
                snprintf(line, sizeof(line), "Reply from %u.%u.%u.%u: seq=%lu ttl=%u time=%lu ms\r\n",
                         (unsigned)(src >> 24), (unsigned)((src >> 16) & 255U), (unsigned)((src >> 8) & 255U),
                         (unsigned)(src & 255U), (unsigned long)seq, (unsigned)ttl, (unsigned long)rtt);
                CLI_Print(ctx, line);
            }
            if (got ? (el >= PING_INTERVAL_MS) : (el >= PING_TIMEOUT_MS)) break;
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        if (!got && !cancelled) {
            snprintf(line, sizeof(line), "Request timeout: seq=%lu\r\n", (unsigned long)seq);
            CLI_Print(ctx, line);
        }
    }
    if (cancelled) CLI_Print(ctx, "^C\r\n");
    snprintf(line, sizeof(line), "--- %s ping statistics ---\r\n%lu sent, %lu received, %lu%% loss\r\n",
             ip_txt, (unsigned long)sent, (unsigned long)rcvd,
             (unsigned long)(sent ? ((sent - rcvd) * 100UL / sent) : 0UL));
    CLI_Print(ctx, line);
}

/* Send what is buffered so far and start over: lets long outputs exceed the response buffer. */
#define CLI_FLUSH() do { \
        if (len > (int)ctx->response_size - 1) { len = (int)ctx->response_size - 1; } \
        if (ctx->output_func && len > 0) { ctx->output_func(tx_data, (uint16_t)len, ctx->user_data); } \
        len = 0; } while (0)

/**
 * @brief Process CLI command
 */
int CLI_ProcessCommand(CLI_Context_t *ctx, const char *cmd) {
    uint8_t *tx_data = ctx->response_buffer;
    int len = 0;
    char cmd_str[24] = {0};
    char param1[24] = {0};
    char param2[24] = {0};
    
    /* Parse command and parameters */
    sscanf(cmd, "%23s %23s %23s", cmd_str, param1, param2);
    
    /* Command: help */
    if (strcmp(cmd_str, "help") == 0 || strcmp(cmd_str, "?") == 0 || strcmp(cmd_str, "apua") == 0) {
        /* Streamed in chunks straight from flash: the text is larger than the response buffer. */
        if (ctx->output_func) {
            static const char help_part0[] =
                "Available commands:\r\n"
                "  help, ?           - Show this help\r\n"
                "  version, ver      - Show firmware version\r\n"
                "  uptime            - Show time since boot\r\n"
                "  status            - Show detailed modem status\r\n"
                "  status watch      - Stream status each second (Ctrl+C to stop)\r\n"
                "  who               - Show detailed client table\r\n"
                "  who watch         - Stream client table each second (Ctrl+C to stop)\r\n"
                "  show config       - Display configuration\r\n";
            ctx->output_func((const uint8_t *)help_part0, sizeof(help_part0) - 1U, ctx->user_data);
            static const char help_part1[] =
                "  show tasks        - Display FreeRTOS tasks\r\n"
                "  show memory       - Display memory usage\r\n"
                "  show buffers      - Display reassembly buffers\r\n"
                "  display static    - Legacy alias for show buffers\r\n"
                "  show dhcp         - Display DHCP/ARP entries\r\n"
                "  radio on/off      - Enable/disable radio\r\n"
                "  radio diag        - Show radio diagnostics\r\n"
                "  test tx <count>   - Send N test packets (1-1000)\r\n"
                "  ping <ip> [count] - ICMP echo over radio (default 3, Ctrl+C stops)\r\n";
            ctx->output_func((const uint8_t *)help_part1, sizeof(help_part1) - 1U, ctx->user_data);
            static const char help_part2[] =
                "  TX_test <seconds> - Legacy alias for RF TX test\r\n"
                "  save              - Save configuration to flash\r\n"
                "  set <param> <val> - Set parameter (see below)\r\n"
                "  reset_to_default  - Factory reset (restore defaults)\r\n"
                "  reboot            - Restart the modem\r\n"
                "  exit, logout      - Close connection\r\n\r\n"
                "Set parameters:\r\n"
                "  callsign, is_master, network_id, frequency\r\n";
            ctx->output_func((const uint8_t *)help_part2, sizeof(help_part2) - 1U, ctx->user_data);
            static const char help_part3[] =
                "  modulation, freq_shift, RF_power\r\n"
                "  radio_on_at_start, master_FDD\r\n"
                "  telnet_active, telnet_routed\r\n"
                "  modem_IP, netmask, IP_begin\r\n"
                "  DHCP_active, DNS_active, def_route_active\r\n"
                "  DNS_value, def_route_val\r\n"
                "  master_IP_size, client_req_size, master_down_IP\r\n";
            ctx->output_func((const uint8_t *)help_part3, sizeof(help_part3) - 1U, ctx->user_data);
        }
        len = 0;
    }
    /* Command: version */
    else if (strcmp(cmd_str, "version") == 0 || strcmp(cmd_str, "ver") == 0) {
        snprintf((char *)tx_data, ctx->response_size, 
                 "NPR-70 FreeRTOS Port\r\n"
                 "Firmware: %s\r\n"
                 "Build: %s %s\r\n"
                 "FreeRTOS: v11.1.0 LTS\r\n",
                 FW_VERSION, __DATE__, __TIME__);
        len = strlen((char *)tx_data);
    }
    /* Command: ping <ip> [count] */
    else if (strcmp(cmd_str, "ping") == 0) {
        CLI_Ping(ctx, param1, param2);
        len = 0;
    }
    /* Command: uptime */
    else if (strcmp(cmd_str, "uptime") == 0) {
        uint32_t up_s = xTaskGetTickCount() / configTICK_RATE_HZ;
        snprintf((char *)tx_data, ctx->response_size, "Uptime: %lu d %02lu:%02lu:%02lu (%lu s)\r\n",
                 (unsigned long)(up_s / 86400U), (unsigned long)((up_s / 3600U) % 24U),
                 (unsigned long)((up_s / 60U) % 60U), (unsigned long)(up_s % 60U), (unsigned long)up_s);
        len = strlen((char *)tx_data);
    }
    /* Command: status */
    else if (strcmp(cmd_str, "status") == 0) {
        const char *conn_state[] = {"Disconnected", "Waiting", "Connected", "Rejected"};
        int32_t TA_km = 0;
        float rssi_down = 0.0f, rssi_up = 0.0f;
        float ber_down = 0.0f, ber_up = 0.0f;
        
        /* Note: Bandwidth calculation would require periodic sampling of counters */
        
        len = snprintf((char *)tx_data, ctx->response_size,
                 "Modem Status:\r\n"
                 "  Mode: %s\r\n"
                 "  Radio: %s\r\n"
                 "  Client ID: %u\r\n"
                 "  Connection: %s\r\n"
                 "  Uptime: %lu sec\r\n",
                 is_TDMA_master ? "Master" : "Client",
                 CONF_radio.state_ON_OFF ? "ON" : "OFF",
                 my_radio_client_ID,
                 conn_state[my_client_radio_connexion_state > 3 ? 0 : my_client_radio_connexion_state],
                 xTaskGetTickCount() / 1000);
        
        /* Link Quality section */
        if (CONF_radio.state_ON_OFF) {
            if (!is_TDMA_master && my_radio_client_ID < RADIO_ADDR_TABLE_SIZE) {
                TA_km = TDMA_table_TA[my_radio_client_ID] / 10; /* TA in units, convert to km (0.15 factor) */
            }
            
            CLI_FLUSH();
            len += snprintf((char *)tx_data + len, ctx->response_size - len,
                     "\r\nLink Quality:\r\n"
                     "  Timing Advance: %ld units (%.1f km)\r\n"
                     "  Temperature: %u°C\r\n",
                     (long)TDMA_table_TA[my_radio_client_ID],
                     (float)TA_km * 0.15f,
                     G_temperature_SI4463);
            
            /* Downlink quality (for clients) */
            if (!is_TDMA_master && RSSI_stat_pkt_nb > 0) {
                rssi_down = ((float)G_downlink_RSSI / 512.0f) - 136.0f;
                ber_down = ((float)G_downlink_BER) / 500.0f;
                
                CLI_FLUSH();
            len += snprintf((char *)tx_data + len, ctx->response_size - len,
                         "\r\nDownlink:\r\n"
                         "  RSSI: %.1f dBm\r\n"
                         "  BER: %.2f%%\r\n",
                         rssi_down, ber_down);
            } else if (!is_TDMA_master) {
                CLI_FLUSH();
            len += snprintf((char *)tx_data + len, ctx->response_size - len,
                         "\r\nDownlink:\r\n"
                         "  RSSI: -- dBm\r\n"
                         "  BER: --%%\r\n");
            }
            
            /* Uplink quality (for connected clients) */
            if (!is_TDMA_master && my_client_radio_connexion_state == 2 &&
                my_radio_client_ID < RADIO_ADDR_TABLE_SIZE) {
                rssi_up = ((float)G_radio_addr_table_RSSI[my_radio_client_ID] / 2.0f) - 136.0f;
                ber_up = ((float)G_radio_addr_table_BER[my_radio_client_ID]) / 500.0f;
                
                CLI_FLUSH();
            len += snprintf((char *)tx_data + len, ctx->response_size - len,
                         "\r\nUplink:\r\n"
                         "  RSSI: %.1f dBm\r\n"
                         "  BER: %.2f%%\r\n",
                         rssi_up, ber_up);
            } else if (!is_TDMA_master) {
                CLI_FLUSH();
            len += snprintf((char *)tx_data + len, ctx->response_size - len,
                         "\r\nUplink:\r\n"
                         "  RSSI: -- dBm\r\n"
                         "  BER: --%%\r\n");
            }
        }
        
        /* Packet counters */
        CLI_FLUSH();
        len += snprintf((char *)tx_data + len, ctx->response_size - len,
                 "\r\nPacket Counters:\r\n"
                 "  RX Ethernet: %lu\r\n"
                 "  TX Radio: %lu\r\n"
                 "  RX Radio: %lu\r\n",
                 (unsigned long)RX_Eth_IPv4_counter,
                 (unsigned long)TX_radio_IPv4_counter,
                 (unsigned long)RX_radio_IPv4_counter);
    }
    /* Command: show */
    else if (strcmp(cmd_str, "show") == 0 || strcmp(cmd_str, "display") == 0) {
        if (strcmp(param1, "config") == 0) {
            const char *yes_no[] = {"no", "yes"};
            const char *fdd_mode[] = {"no", "down", "up"};
            uint32_t ip;
            
            len = snprintf((char *)tx_data, ctx->response_size,
                     "\r\nCurrent CONFIG:\r\n"
                     "  callsign: %s\r\n"
                     "  is_master: %s\r\n"
                     "  MAC: %02X:%02X:%02X:%02X:%02X:%02X\r\n",
                     CONF_radio_my_callsign + 2,
                     yes_no[is_TDMA_master ? 1 : 0],
                     CONF_modem_MAC[0], CONF_modem_MAC[1], CONF_modem_MAC[2],
                     CONF_modem_MAC[3], CONF_modem_MAC[4], CONF_modem_MAC[5]);
            
            CLI_FLUSH();
            len += snprintf((char *)tx_data + len, ctx->response_size - len,
                     "  ext_SRAM: %s\r\n"
                     "  frequency: %u.%03u MHz\r\n"
                     "  freq_shift: %.3f MHz\r\n"
                     "  RF_power: %u\r\n"
                     "  modulation: %u\r\n",
                     yes_no[is_SRAM_ext ? 1 : 0],
                     420 + (CONF_frequency_HD / 1000), CONF_frequency_HD % 1000,
                     (float)CONF_freq_shift / 1000.0,
                     CONF_radio_PA_PWR,
                     CONF_radio.modulation);
            
            CLI_FLUSH();
            len += snprintf((char *)tx_data + len, ctx->response_size - len,
                     "  radio_netw_ID: %u\r\n"
                     "  radio_on_at_start: %s\r\n"
                     "  telnet_active: %s\r\n"
                     "  telnet_routed: %s\r\n",
                     CONF_radio_network_ID,
                     yes_no[CONF_radio.default_state_ON_OFF],
                     yes_no[is_telnet_active ? 1 : 0],
                     yes_no[is_telnet_routed ? 1 : 0]);
            
            ip = LAN_conf_applied.LAN_modem_IP;
            CLI_FLUSH();
            len += snprintf((char *)tx_data + len, ctx->response_size - len,
                     "  modem_IP: %u.%u.%u.%u\r\n",
                     (unsigned int)(ip >> 24) & 0xFF,
                     (unsigned int)(ip >> 16) & 0xFF,
                     (unsigned int)(ip >> 8) & 0xFF,
                     (unsigned int)ip & 0xFF);
            
            ip = LAN_conf_applied.LAN_subnet_mask;
            CLI_FLUSH();
            len += snprintf((char *)tx_data + len, ctx->response_size - len,
                     "  netmask: %u.%u.%u.%u\r\n",
                     (unsigned int)(ip >> 24) & 0xFF,
                     (unsigned int)(ip >> 16) & 0xFF,
                     (unsigned int)(ip >> 8) & 0xFF,
                     (unsigned int)ip & 0xFF);
            
            if (is_TDMA_master) {
                CLI_FLUSH();
            len += snprintf((char *)tx_data + len, ctx->response_size - len,
                         "  master_FDD: %s\r\n",
                         fdd_mode[CONF_radio.master_FDD]);
            }
            
            if (is_TDMA_master && CONF_radio.master_FDD < 2) {
                ip = CONF_radio_IP_start;
                CLI_FLUSH();
            len += snprintf((char *)tx_data + len, ctx->response_size - len,
                         "  IP_begin: %u.%u.%u.%u\r\n"
                         "  master_IP_size: %lu\r\n",
                         (unsigned int)(ip >> 24) & 0xFF,
                         (unsigned int)(ip >> 16) & 0xFF,
                         (unsigned int)(ip >> 8) & 0xFF,
                         (unsigned int)ip & 0xFF,
                         (unsigned long)CONF_radio_IP_size);
                
                ip = LAN_conf_applied.LAN_def_route;
                CLI_FLUSH();
            len += snprintf((char *)tx_data + len, ctx->response_size - len,
                         "  def_route_active: %s\r\n"
                         "  def_route_val: %u.%u.%u.%u\r\n",
                         yes_no[LAN_conf_applied.LAN_def_route_activ],
                         (unsigned int)(ip >> 24) & 0xFF,
                         (unsigned int)(ip >> 16) & 0xFF,
                         (unsigned int)(ip >> 8) & 0xFF,
                         (unsigned int)ip & 0xFF);
                
                ip = LAN_conf_applied.LAN_DNS_value;
                CLI_FLUSH();
            len += snprintf((char *)tx_data + len, ctx->response_size - len,
                         "  DNS_active: %s\r\n"
                         "  DNS_value: %u.%u.%u.%u\r\n",
                         yes_no[LAN_conf_applied.LAN_DNS_activ],
                         (unsigned int)(ip >> 24) & 0xFF,
                         (unsigned int)(ip >> 16) & 0xFF,
                         (unsigned int)(ip >> 8) & 0xFF,
                         (unsigned int)ip & 0xFF);
            }
            
            if (is_TDMA_master && CONF_radio.master_FDD == 2) {
                ip = CONF_master_down_IP;
                CLI_FLUSH();
            len += snprintf((char *)tx_data + len, ctx->response_size - len,
                         "  master_down_IP: %u.%u.%u.%u\r\n",
                         (unsigned int)(ip >> 24) & 0xFF,
                         (unsigned int)(ip >> 16) & 0xFF,
                         (unsigned int)(ip >> 8) & 0xFF,
                         (unsigned int)ip & 0xFF);
            }
            
            if (!is_TDMA_master) {
                ip = CONF_radio_IP_start;
                CLI_FLUSH();
            len += snprintf((char *)tx_data + len, ctx->response_size - len,
                         "  IP_begin: %u.%u.%u.%u\r\n"
                         "  client_req_size: %lu\r\n"
                         "  DHCP_active: %s\r\n",
                         (unsigned int)(ip >> 24) & 0xFF,
                         (unsigned int)(ip >> 16) & 0xFF,
                         (unsigned int)(ip >> 8) & 0xFF,
                         (unsigned int)ip & 0xFF,
                         (unsigned long)CONF_radio_IP_size_requested,
                         yes_no[LAN_conf_applied.DHCP_server_active]);
            }
        }
        else if (strcmp(param1, "tasks") == 0) {
            /* Snapshot buffer is static (SRAM2): 16 x 36 bytes on the stack would overflow the
             * small console task stacks. A flag keeps serial and telnet from sharing it. */
            static TaskStatus_t task_stats[16] PLACE_IN_SRAM2;
            static volatile uint8_t task_stats_busy;
            UBaseType_t task_count = uxTaskGetNumberOfTasks();
            if (task_stats_busy) {
                strcpy((char *)tx_data, "Busy, try again\r\n");
                len = strlen((char *)tx_data);
                goto send_response;
            }
            task_stats_busy = 1;
            if (task_count > 16) task_count = 16;
            
            task_count = uxTaskGetSystemState(task_stats, task_count, NULL);
            
            len = snprintf((char *)tx_data, ctx->response_size,
                          "FreeRTOS Tasks (%u):\r\n", (unsigned int)task_count);
            
            for (UBaseType_t i = 0; i < task_count && len < (ctx->response_size - 50); i++) {
                len += snprintf((char *)tx_data + len, ctx->response_size - len,
                               "  %-16s Pri:%u Stack:%u\r\n",
                               task_stats[i].pcTaskName,
                               (unsigned int)task_stats[i].uxCurrentPriority,
                               (unsigned int)task_stats[i].usStackHighWaterMark);
            }
            task_stats_busy = 0;
        }
        else if (strcmp(param1, "memory") == 0) {
            /* Linker-provided region boundaries (see STM32L432KC.ld) */
            extern uint32_t _estack, _ebss, __sram2_start, __sram2_end;
            const uint32_t sram1_base = 0x20000000UL;
            const uint32_t sram2_size = 16UL * 1024UL;
            unsigned long heap_total = (unsigned long)configTOTAL_HEAP_SIZE;
            unsigned long heap_free = (unsigned long)xPortGetFreeHeapSize();
            unsigned long heap_min = (unsigned long)xPortGetMinimumEverFreeHeapSize();
            unsigned long sram1_used = (unsigned long)((uint32_t)&_ebss - sram1_base);
            unsigned long sram1_total = (unsigned long)((uint32_t)&_estack - sram1_base);
            unsigned long sram2_used = (unsigned long)((uint32_t)&__sram2_end - (uint32_t)&__sram2_start);

            snprintf((char *)tx_data, ctx->response_size,
                     "Memory Usage:\r\n"
                     "  FreeRTOS heap: %lu used, %lu free of %lu bytes (lowest free ever: %lu)\r\n"
                     "  SRAM1: %lu of %lu bytes static (incl. the heap); %lu left for the ISR stack\r\n"
                     "  SRAM2: %lu of %lu bytes static\r\n"
                     "  Task stacks: see 'show tasks' (free words per task)\r\n",
                     heap_total - heap_free, heap_free, heap_total, heap_min,
                     sram1_used, sram1_total, sram1_total - sram1_used,
                     sram2_used, (unsigned long)sram2_size);
            len = strlen((char *)tx_data);
        }
        else if (strcmp(param1, "buffers") == 0 || strcmp(param1, "static") == 0) {
            /* Radio -> LAN packet store (pkt_store.h): reassembly, Ethernet hand-off, ARP hold */
            const PktStoreStats_t *ps = PktStore_GetStats();
            int8_t held = Eth_GetHeldSlot();
            int reassembling = 0;

            len = snprintf((char *)tx_data, ctx->response_size,
                           "Packet store: %s, %u slots x %u B\r\n"
                           "  Free: %u (lowest %u)  Ethernet TX queue: %u of %u\r\n"
                           "  Dropped: no slot %lu, queue full %lu, SRAM I/O error %lu\r\n",
                           ps->external ? "external SRAM" : "internal RAM (no external SRAM)",
                           (unsigned)ps->total, (unsigned)PKT_SLOT_DATA_SIZE,
                           (unsigned)ps->free_now, (unsigned)ps->min_free,
                           xEthernetTxQueue ? (unsigned)uxQueueMessagesWaiting(xEthernetTxQueue) : 0U,
                           (unsigned)PKT_DESC_QUEUE_DEPTH,
                           (unsigned long)ps->alloc_fail, (unsigned long)ps->queue_full,
                           (unsigned long)ps->io_err);
            if (ps->external) {
                len += snprintf((char *)tx_data + len, ctx->response_size - len,
                                "  Slowest SRAM access: %lu us\r\n", (unsigned long)ps->io_max_us);
            }
            len += snprintf((char *)tx_data + len, ctx->response_size - len, "  Reassembling:");
            for (int i = 0; i < RADIO_ADDR_TABLE_SIZE && len < ((int)ctx->response_size - 60); i++) {
                uint32_t idle_ms;
                int8_t slot = RadioTask_GetReassemblySlot((uint8_t)i, &idle_ms);
                if (slot != PKT_SLOT_NONE) {
                    len += snprintf((char *)tx_data + len, ctx->response_size - len,
                                    " LID%d(slot %d, %lu ms)", i, (int)slot, (unsigned long)idle_ms);
                    reassembling++;
                }
            }
            len += snprintf((char *)tx_data + len, ctx->response_size - len, "%s\r\n",
                            reassembling ? "" : " none");
            if (held != PKT_SLOT_NONE) {
                len += snprintf((char *)tx_data + len, ctx->response_size - len,
                                "  Waiting for ARP: slot %d\r\n", (int)held);
            }
        }
        else if (strcmp(param1, "dhcp") == 0 || strcmp(param1, "DHCP_ARP") == 0) {
            len = snprintf((char *)tx_data, ctx->response_size,
                          "DHCP/ARP Entries:\r\n");
            
            int count = 0;
            for (int i = 0; i < RADIO_ADDR_TABLE_SIZE && len < (ctx->response_size - 80); i++) {
                if (CONF_radio_addr_table_status[i] != 0) {
                    uint32_t ip = CONF_radio_addr_table_IP_begin[i];
                    len += snprintf((char *)tx_data + len, ctx->response_size - len,
                                   "  [%d] %u.%u.%u.%u  %s\r\n",
                                   i,
                                   (unsigned int)(ip >> 24) & 0xFF,
                                   (unsigned int)(ip >> 16) & 0xFF,
                                   (unsigned int)(ip >> 8) & 0xFF,
                                   (unsigned int)ip & 0xFF,
                                   CONF_radio_addr_table_callsign[i]);
                    count++;
                }
            }
            
            if (count == 0) {
                len += snprintf((char *)tx_data + len, ctx->response_size - len,
                               "  (no entries)\r\n");
            }
        }
        else {
            strcpy((char *)tx_data, "Usage: show {config|tasks|memory|buffers|dhcp}\r\n");
            len = strlen((char *)tx_data);
        }
    }
    /* Command: radio */
    else if (strcmp(cmd_str, "radio") == 0) {
        if (strcmp(param1, "on") == 0) {
            if (CONF_radio.state_ON_OFF) {
                strcpy((char *)tx_data, "Radio is already ON.\r\n");
            } else {
                /* Same as the original HMI: reconfigure the Si4463, reset link state, start RX/TDMA */
                Radio_On(1, 1, 0);
                strcpy((char *)tx_data, CONF_radio.state_ON_OFF ? "Radio is now ON.\r\n"
                                                                 : "ERROR: radio start failed.\r\n");
            }
            len = strlen((char *)tx_data);
        }
        else if (strcmp(param1, "off") == 0) {
            if (!CONF_radio.state_ON_OFF) {
                strcpy((char *)tx_data, "Radio is already OFF.\r\n");
            } else {
                Radio_Off(1);
                strcpy((char *)tx_data, "Radio is now OFF.\r\n");
            }
            len = strlen((char *)tx_data);
        }
        else if (strcmp(param1, "diag") == 0 || strcmp(param1, "diagnostics") == 0) {
            /* Radio chip diagnostics - requires SI4463 radio driver functions */
            len = snprintf((char *)tx_data, ctx->response_size,
                          "Radio Chip Diagnostics:\r\n"
                          "  Chip: Si4463\r\n"
                          "  State: %s\r\n"
                          "  Frequency: %u.%03u MHz\r\n"
                          "  Freq Shift: %d kHz\r\n"
                          "  RF Power: 0x%02X (%.1f dBm)\r\n"
                          "  Network ID: %u\r\n"
                          "  Temperature: %u°C\r\n"
                          "  RX frames: %lu  dropped: %lu\r\n"
                          "  TX frames: %lu  purged: %lu  fifo-full: %lu\r\n"
                          "  IRQs: %lu  CTS timeouts: %lu  late slots skipped: %lu\r\n",
                          CONF_radio.state_ON_OFF ? "ON" : "OFF",
                          420 + (CONF_frequency_HD / 1000),
                          CONF_frequency_HD % 1000,
                          CONF_freq_shift,
                          CONF_radio_PA_PWR,
                          /* Approx conversion: 0=~-32dBm, 127=+20dBm */
                          ((float)CONF_radio_PA_PWR * 0.41f) - 32.0f,
                          CONF_radio_network_ID,
                          G_temperature_SI4463,
                          (unsigned long)radio_stats.rx_frames, (unsigned long)radio_stats.rx_dropped,
                          (unsigned long)radio_stats.tx_frames, (unsigned long)radio_stats.tx_purged,
                          (unsigned long)radio_stats.tx_fifo_dropped,
                          (unsigned long)radio_stats.irq_count, (unsigned long)radio_stats.cts_timeouts,
                          (unsigned long)radio_stats.tx_slot_skipped);
            
            /* Note: For detailed chip status (PLL lock, FIFO status, etc.),
             * would need to call SI4463 driver functions to read registers.
             * This would require including si4463_driver.h and calling
             * functions like SI4463_Read_Status(). */
        }
        else {
            strcpy((char *)tx_data, "Usage: radio {on|off|diag}\r\n");
            len = strlen((char *)tx_data);
        }
    }
    /* Command: test */
    else if (strcmp(cmd_str, "test") == 0) {
        if (strcmp(param1, "tx") == 0) {
            int count = atoi(param2);
            if (count > 0 && count <= 1000) {
                uint16_t queued = 0;
                uint16_t dropped = 0;

                if (CLI_RunNullFrameTxTest((uint16_t)count, &queued, &dropped) != 0) {
                    len = snprintf((char *)tx_data, ctx->response_size,
                                   "ERROR: Radio must be ON and TX queue available for test tx.\r\n");
                } else {
                    len = snprintf((char *)tx_data, ctx->response_size,
                                   "TX test complete: requested=%d queued=%u dropped=%u\r\n",
                                   count, (unsigned int)queued, (unsigned int)dropped);
                }
            }
            else {
                strcpy((char *)tx_data, "Usage: test tx <count>  (count: 1-1000)\r\n");
                len = strlen((char *)tx_data);
            }
        }
        else {
            strcpy((char *)tx_data, "Usage: test tx <count>\r\n");
            len = strlen((char *)tx_data);
        }
    }
    /* Command: TX_test (legacy alias): continuous RF transmission, radio must be OFF */
    else if (strcmp(cmd_str, "TX_test") == 0) {
        int seconds = atoi(param1);
        if (seconds > 0 && seconds <= 120) {
            if (CONF_radio.state_ON_OFF) {
                strcpy((char *)tx_data, "ERROR: radio must be OFF for TX_test (use 'radio off').\r\n");
            } else {
                Radio_TxTest((uint32_t)seconds * 1000U);
                snprintf((char *)tx_data, ctx->response_size, "TX test complete: %d s\r\n", seconds);
            }
            len = strlen((char *)tx_data);
        } else {
            strcpy((char *)tx_data, "Usage: TX_test <seconds>  (seconds: 1-120)\r\n");
            len = strlen((char *)tx_data);
        }
    }
    /* Command: set */
    else if (strcmp(cmd_str, "set") == 0) {
        uint32_t set_apply_flags = CLI_SET_APPLY_NONE;
        uint8_t set_valid = 0;

        if (strlen(param1) == 0 || strlen(param2) == 0) {
            strcpy((char *)tx_data, "Usage: set <param> <value>\r\n");
            len = strlen((char *)tx_data);
        }
        else if (strcmp(param1, "network_id") == 0 || strcmp(param1, "radio_netw_ID") == 0) {
            int val = atoi(param2);
            if (val >= 0 && val <= 15) {
                CONF_radio_network_ID = (uint8_t)val;
                snprintf((char *)tx_data, ctx->response_size,
                         "Network ID set to %u\r\n", CONF_radio_network_ID);
                len = strlen((char *)tx_data);
                set_apply_flags |= CLI_SET_APPLY_RADIO_RECONFIG_REQUIRED | CLI_SET_APPLY_RADIO_QUEUE_RESET;
                set_valid = 1;
            }
            else {
                strcpy((char *)tx_data, "ERROR: Network ID must be 0-15\r\n");
                len = strlen((char *)tx_data);
            }
        }
        else if (strcmp(param1, "frequency") == 0) {
            int freq_mhz = 0, freq_khz = 0;
            if (strchr(param2, '.')) {
                sscanf(param2, "%d.%d", &freq_mhz, &freq_khz);
                if (freq_mhz >= 420 && freq_mhz <= 450) {
                    CONF_frequency_HD = (uint16_t)((freq_mhz - 420) * 1000 + freq_khz);
                    snprintf((char *)tx_data, ctx->response_size,
                             "Frequency set to %u.%03u MHz\r\n",
                             420 + (CONF_frequency_HD / 1000),
                             CONF_frequency_HD % 1000);
                    len = strlen((char *)tx_data);
                    set_apply_flags |= CLI_SET_APPLY_RADIO_RECONFIG_REQUIRED | CLI_SET_APPLY_RADIO_QUEUE_RESET;
                    set_valid = 1;
                }
                else {
                    strcpy((char *)tx_data, "ERROR: Frequency must be 420-450 MHz\r\n");
                    len = strlen((char *)tx_data);
                }
            }
            else {
                strcpy((char *)tx_data, "Usage: set frequency <MHz> (e.g. 437.000)\r\n");
                len = strlen((char *)tx_data);
            }
        }
        else if (strcmp(param1, "modulation") == 0) {
            int val = atoi(param2);
            if (((val >= 11) && (val <= 14)) || ((val >= 20) && (val <= 24))) {
                CONF_radio.modulation = (uint8_t)val;
                snprintf((char *)tx_data, ctx->response_size,
                         "Modulation set to %u\r\n", CONF_radio.modulation);
                len = strlen((char *)tx_data);
                set_apply_flags |= CLI_SET_APPLY_RADIO_RECONFIG_REQUIRED | CLI_SET_APPLY_RADIO_QUEUE_RESET;
                set_valid = 1;
            }
            else {
                strcpy((char *)tx_data, "ERROR: Invalid modulation (11-14 or 20-24)\r\n");
                len = strlen((char *)tx_data);
            }
        }
        else if (strcmp(param1, "is_master") == 0) {
            if (strcmp(param2, "yes") == 0 || strcmp(param2, "1") == 0) {
                is_TDMA_master = 1;
                strcpy((char *)tx_data, "Master mode enabled\r\n");
                len = strlen((char *)tx_data);
                set_apply_flags |= CLI_SET_APPLY_CLIENT_RECONNECT | CLI_SET_APPLY_RADIO_QUEUE_RESET |
                                   CLI_SET_APPLY_NETCFG;   /* gateway depends on the role */
                set_valid = 1;
            }
            else if (strcmp(param2, "no") == 0 || strcmp(param2, "0") == 0) {
                is_TDMA_master = 0;
                strcpy((char *)tx_data, "Client mode enabled\r\n");
                len = strlen((char *)tx_data);
                set_apply_flags |= CLI_SET_APPLY_CLIENT_RECONNECT | CLI_SET_APPLY_RADIO_QUEUE_RESET |
                                   CLI_SET_APPLY_NETCFG;   /* gateway depends on the role */
                set_valid = 1;
            }
            else {
                strcpy((char *)tx_data, "Usage: set is_master {yes|no}\r\n");
                len = strlen((char *)tx_data);
            }
        }
        else if (strcmp(param1, "callsign") == 0) {
            if (strlen(param2) > 0 && strlen(param2) < 14) {
                strncpy(CONF_radio_my_callsign + 2, param2, 13);
                CONF_radio_my_callsign[15] = 0;
                snprintf((char *)tx_data, ctx->response_size,
                         "Callsign set to %s\r\n", CONF_radio_my_callsign + 2);
                len = strlen((char *)tx_data);
                set_apply_flags |= CLI_SET_APPLY_CLIENT_RECONNECT;
                set_valid = 1;
            }
            else {
                strcpy((char *)tx_data, "ERROR: Invalid callsign\r\n");
                len = strlen((char *)tx_data);
            }
        }
        else if (strcmp(param1, "freq_shift") == 0) {
            float shift_val = 0;
            if (sscanf(param2, "%f", &shift_val) == 1 && shift_val >= -10.0 && shift_val <= 10.0) {
                CONF_freq_shift = (int16_t)(shift_val * 1000);
                snprintf((char *)tx_data, ctx->response_size,
                         "Frequency shift set to %.3f MHz\r\n", shift_val);
                len = strlen((char *)tx_data);
                set_apply_flags |= CLI_SET_APPLY_RADIO_RECONFIG_REQUIRED | CLI_SET_APPLY_RADIO_QUEUE_RESET;
                set_valid = 1;
            }
            else {
                strcpy((char *)tx_data, "ERROR: freq_shift must be -10.0 to +10.0 MHz\r\n");
                len = strlen((char *)tx_data);
            }
        }
        else if (strcmp(param1, "RF_power") == 0) {
            int val = atoi(param2);
            if (val >= 0 && val <= 127) {
                CONF_radio_PA_PWR = (uint8_t)val;
                snprintf((char *)tx_data, ctx->response_size,
                         "RF power set to %u\r\n", CONF_radio_PA_PWR);
                len = strlen((char *)tx_data);
                set_apply_flags |= CLI_SET_APPLY_RADIO_RECONFIG_REQUIRED | CLI_SET_APPLY_RADIO_QUEUE_RESET;
                set_valid = 1;
            }
            else {
                strcpy((char *)tx_data, "ERROR: RF_power must be 0-127\r\n");
                len = strlen((char *)tx_data);
            }
        }
        else if (strcmp(param1, "radio_on_at_start") == 0) {
            if (strcmp(param2, "yes") == 0 || strcmp(param2, "1") == 0) {
                CONF_radio.default_state_ON_OFF = 1;
                strcpy((char *)tx_data, "Radio will start ON at boot\r\n");
                len = strlen((char *)tx_data);
                set_valid = 1;
            }
            else if (strcmp(param2, "no") == 0 || strcmp(param2, "0") == 0) {
                CONF_radio.default_state_ON_OFF = 0;
                strcpy((char *)tx_data, "Radio will start OFF at boot\r\n");
                len = strlen((char *)tx_data);
                set_valid = 1;
            }
            else {
                strcpy((char *)tx_data, "Usage: set radio_on_at_start {yes|no}\r\n");
                len = strlen((char *)tx_data);
            }
        }
        else if (strcmp(param1, "master_FDD") == 0) {
            if (strcmp(param2, "no") == 0) {
                CONF_radio.master_FDD = 0;
                strcpy((char *)tx_data, "Master FDD: no (TDD mode)\r\n");
                len = strlen((char *)tx_data);
                set_apply_flags |= CLI_SET_APPLY_RADIO_RECONFIG_REQUIRED | CLI_SET_APPLY_RADIO_QUEUE_RESET;
                set_valid = 1;
            }
            else if (strcmp(param2, "down") == 0) {
                CONF_radio.master_FDD = 1;
                strcpy((char *)tx_data, "Master FDD: down\r\n");
                len = strlen((char *)tx_data);
                set_apply_flags |= CLI_SET_APPLY_RADIO_RECONFIG_REQUIRED | CLI_SET_APPLY_RADIO_QUEUE_RESET;
                set_valid = 1;
            }
            else if (strcmp(param2, "up") == 0) {
                CONF_radio.master_FDD = 2;
                strcpy((char *)tx_data, "Master FDD: up\r\n");
                len = strlen((char *)tx_data);
                set_apply_flags |= CLI_SET_APPLY_RADIO_RECONFIG_REQUIRED | CLI_SET_APPLY_RADIO_QUEUE_RESET;
                set_valid = 1;
            }
            else {
                strcpy((char *)tx_data, "Usage: set master_FDD {no|down|up}\r\n");
                len = strlen((char *)tx_data);
            }
        }
        else if (strcmp(param1, "telnet_active") == 0) {
            if (strcmp(param2, "yes") == 0 || strcmp(param2, "1") == 0) {
                is_telnet_active = 1;
                strcpy((char *)tx_data, "Telnet active: yes\r\n");
                len = strlen((char *)tx_data);
                set_valid = 1;
            }
            else if (strcmp(param2, "no") == 0 || strcmp(param2, "0") == 0) {
                is_telnet_active = 0;
                strcpy((char *)tx_data, "Telnet active: no\r\n");
                len = strlen((char *)tx_data);
                set_valid = 1;
            }
            else {
                strcpy((char *)tx_data, "Usage: set telnet_active {yes|no}\r\n");
                len = strlen((char *)tx_data);
            }
        }
        else if (strcmp(param1, "telnet_routed") == 0) {
            if (strcmp(param2, "yes") == 0 || strcmp(param2, "1") == 0) {
                is_telnet_routed = 1;
                strcpy((char *)tx_data, "Telnet routed: yes\r\n");
                len = strlen((char *)tx_data);
                set_apply_flags |= CLI_SET_APPLY_NETCFG;   /* W5500 gateway register */
                set_valid = 1;
            }
            else if (strcmp(param2, "no") == 0 || strcmp(param2, "0") == 0) {
                is_telnet_routed = 0;
                strcpy((char *)tx_data, "Telnet routed: no\r\n");
                len = strlen((char *)tx_data);
                set_apply_flags |= CLI_SET_APPLY_NETCFG;   /* W5500 gateway register */
                set_valid = 1;
            }
            else {
                strcpy((char *)tx_data, "Usage: set telnet_routed {yes|no}\r\n");
                len = strlen((char *)tx_data);
            }
        }
        else if (strcmp(param1, "DHCP_active") == 0) {
            if (strcmp(param2, "yes") == 0 || strcmp(param2, "1") == 0) {
                LAN_conf_applied.DHCP_server_active = 1;
                strcpy((char *)tx_data, "DHCP server active: yes\r\n");
                len = strlen((char *)tx_data);
                set_apply_flags |= CLI_SET_APPLY_NETCFG | CLI_SET_APPLY_DHCP_RESET;
                set_valid = 1;
            }
            else if (strcmp(param2, "no") == 0 || strcmp(param2, "0") == 0) {
                LAN_conf_applied.DHCP_server_active = 0;
                strcpy((char *)tx_data, "DHCP server active: no\r\n");
                len = strlen((char *)tx_data);
                set_apply_flags |= CLI_SET_APPLY_NETCFG | CLI_SET_APPLY_DHCP_RESET;
                set_valid = 1;
            }
            else {
                strcpy((char *)tx_data, "Usage: set DHCP_active {yes|no}\r\n");
                len = strlen((char *)tx_data);
            }
        }
        else if (strcmp(param1, "DNS_active") == 0) {
            if (strcmp(param2, "yes") == 0 || strcmp(param2, "1") == 0) {
                LAN_conf_applied.LAN_DNS_activ = 1;
                strcpy((char *)tx_data, "DNS active: yes\r\n");
                len = strlen((char *)tx_data);
                set_apply_flags |= CLI_SET_APPLY_NETCFG;
                set_valid = 1;
            }
            else if (strcmp(param2, "no") == 0 || strcmp(param2, "0") == 0) {
                LAN_conf_applied.LAN_DNS_activ = 0;
                strcpy((char *)tx_data, "DNS active: no\r\n");
                len = strlen((char *)tx_data);
                set_apply_flags |= CLI_SET_APPLY_NETCFG;
                set_valid = 1;
            }
            else {
                strcpy((char *)tx_data, "Usage: set DNS_active {yes|no}\r\n");
                len = strlen((char *)tx_data);
            }
        }
        else if (strcmp(param1, "def_route_active") == 0) {
            if (strcmp(param2, "yes") == 0 || strcmp(param2, "1") == 0) {
                LAN_conf_applied.LAN_def_route_activ = 1;
                strcpy((char *)tx_data, "Default route active: yes\r\n");
                len = strlen((char *)tx_data);
                set_apply_flags |= CLI_SET_APPLY_NETCFG;
                set_valid = 1;
            }
            else if (strcmp(param2, "no") == 0 || strcmp(param2, "0") == 0) {
                LAN_conf_applied.LAN_def_route_activ = 0;
                strcpy((char *)tx_data, "Default route active: no\r\n");
                len = strlen((char *)tx_data);
                set_apply_flags |= CLI_SET_APPLY_NETCFG;
                set_valid = 1;
            }
            else {
                strcpy((char *)tx_data, "Usage: set def_route_active {yes|no}\r\n");
                len = strlen((char *)tx_data);
            }
        }
        else if (strcmp(param1, "modem_IP") == 0) {
            uint32_t a, b, c, d;
            if (sscanf(param2, "%lu.%lu.%lu.%lu", &a, &b, &c, &d) == 4 &&
                a <= 255 && b <= 255 && c <= 255 && d <= 255) {
                LAN_conf_applied.LAN_modem_IP = (a << 24) | (b << 16) | (c << 8) | d;
                snprintf((char *)tx_data, ctx->response_size,
                         "Modem IP set to %lu.%lu.%lu.%lu\r\n", a, b, c, d);
                len = strlen((char *)tx_data);
                set_apply_flags |= CLI_SET_APPLY_NETCFG | CLI_SET_APPLY_DHCP_RESET;
                set_valid = 1;
            }
            else {
                strcpy((char *)tx_data, "ERROR: Invalid IP address\r\n");
                len = strlen((char *)tx_data);
            }
        }
        else if (strcmp(param1, "netmask") == 0) {
            uint32_t a, b, c, d;
            if (sscanf(param2, "%lu.%lu.%lu.%lu", &a, &b, &c, &d) == 4 &&
                a <= 255 && b <= 255 && c <= 255 && d <= 255) {
                LAN_conf_applied.LAN_subnet_mask = (a << 24) | (b << 16) | (c << 8) | d;
                snprintf((char *)tx_data, ctx->response_size,
                         "Netmask set to %lu.%lu.%lu.%lu\r\n", a, b, c, d);
                len = strlen((char *)tx_data);
                set_apply_flags |= CLI_SET_APPLY_NETCFG | CLI_SET_APPLY_DHCP_RESET;
                set_valid = 1;
            }
            else {
                strcpy((char *)tx_data, "ERROR: Invalid netmask\r\n");
                len = strlen((char *)tx_data);
            }
        }
        else if (strcmp(param1, "def_route_val") == 0) {
            uint32_t a, b, c, d;
            if (sscanf(param2, "%lu.%lu.%lu.%lu", &a, &b, &c, &d) == 4 &&
                a <= 255 && b <= 255 && c <= 255 && d <= 255) {
                LAN_conf_applied.LAN_def_route = (a << 24) | (b << 16) | (c << 8) | d;
                snprintf((char *)tx_data, ctx->response_size,
                         "Default route set to %lu.%lu.%lu.%lu\r\n", a, b, c, d);
                len = strlen((char *)tx_data);
                set_apply_flags |= CLI_SET_APPLY_NETCFG;
                set_valid = 1;
            }
            else {
                strcpy((char *)tx_data, "ERROR: Invalid IP address\r\n");
                len = strlen((char *)tx_data);
            }
        }
        else if (strcmp(param1, "DNS_value") == 0) {
            uint32_t a, b, c, d;
            if (sscanf(param2, "%lu.%lu.%lu.%lu", &a, &b, &c, &d) == 4 &&
                a <= 255 && b <= 255 && c <= 255 && d <= 255) {
                LAN_conf_applied.LAN_DNS_value = (a << 24) | (b << 16) | (c << 8) | d;
                snprintf((char *)tx_data, ctx->response_size,
                         "DNS value set to %lu.%lu.%lu.%lu\r\n", a, b, c, d);
                len = strlen((char *)tx_data);
                set_apply_flags |= CLI_SET_APPLY_NETCFG;
                set_valid = 1;
            }
            else {
                strcpy((char *)tx_data, "ERROR: Invalid IP address\r\n");
                len = strlen((char *)tx_data);
            }
        }
        else if (strcmp(param1, "IP_begin") == 0) {
            uint32_t a, b, c, d;
            if (sscanf(param2, "%lu.%lu.%lu.%lu", &a, &b, &c, &d) == 4 &&
                a <= 255 && b <= 255 && c <= 255 && d <= 255) {
                CONF_radio_IP_start = (a << 24) | (b << 16) | (c << 8) | d;
                snprintf((char *)tx_data, ctx->response_size,
                         "IP start set to %lu.%lu.%lu.%lu\r\n", a, b, c, d);
                len = strlen((char *)tx_data);
                set_apply_flags |= CLI_SET_APPLY_DHCP_RESET | CLI_SET_APPLY_CLIENT_RECONNECT;
                set_valid = 1;
            }
            else {
                strcpy((char *)tx_data, "ERROR: Invalid IP address\r\n");
                len = strlen((char *)tx_data);
            }
        }
        else if (strcmp(param1, "master_down_IP") == 0) {
            uint32_t a, b, c, d;
            if (sscanf(param2, "%lu.%lu.%lu.%lu", &a, &b, &c, &d) == 4 &&
                a <= 255 && b <= 255 && c <= 255 && d <= 255) {
                CONF_master_down_IP = (a << 24) | (b << 16) | (c << 8) | d;
                snprintf((char *)tx_data, ctx->response_size,
                         "Master down IP set to %lu.%lu.%lu.%lu\r\n", a, b, c, d);
                len = strlen((char *)tx_data);
                set_apply_flags |= CLI_SET_APPLY_CLIENT_RECONNECT | CLI_SET_APPLY_RADIO_RECONFIG_REQUIRED;
                set_valid = 1;
            }
            else {
                strcpy((char *)tx_data, "ERROR: Invalid IP address\r\n");
                len = strlen((char *)tx_data);
            }
        }
        else if (strcmp(param1, "master_IP_size") == 0) {
            uint32_t val = atoi(param2);
            if (val > 0 && val <= 0xFFFF) {
                CONF_radio_IP_size = val;
                snprintf((char *)tx_data, ctx->response_size,
                         "Master IP size set to %lu\r\n", val);
                len = strlen((char *)tx_data);
                set_apply_flags |= CLI_SET_APPLY_DHCP_RESET | CLI_SET_APPLY_CLIENT_RECONNECT;
                set_valid = 1;
            }
            else {
                strcpy((char *)tx_data, "ERROR: Invalid IP size\r\n");
                len = strlen((char *)tx_data);
            }
        }
        else if (strcmp(param1, "client_req_size") == 0) {
            uint32_t val = atoi(param2);
            if (val > 0 && val <= 0xFFFF) {
                CONF_radio_IP_size_requested = val;
                snprintf((char *)tx_data, ctx->response_size,
                         "Client requested size set to %lu\r\n", val);
                len = strlen((char *)tx_data);
                set_apply_flags |= CLI_SET_APPLY_CLIENT_RECONNECT;
                set_valid = 1;
            }
            else {
                strcpy((char *)tx_data, "ERROR: Invalid IP size\r\n");
                len = strlen((char *)tx_data);
            }
        }
        else {
            snprintf((char *)tx_data, ctx->response_size,
                     "Unknown parameter: %s\r\nType 'help' for available commands\r\n",
                     param1);
            len = strlen((char *)tx_data);
        }

        if (set_valid != 0U) {
            CLI_ApplySetSideEffects(set_apply_flags, (char *)tx_data, ctx->response_size, &len);
        }
    }
    /* Command: save */
    else if (strcmp(cmd_str, "save") == 0) {
        /* As in the original: refuse to persist a config without a callsign */
        if (CONF_radio_my_callsign[2] == 0) {
            strcpy((char *)tx_data, "ERROR: Unable to save, callsign is missing. "
                                    "Please configure your radio and retry.\r\n");
        } else if (Config_Flash_Save() == HAL_OK) {
            strcpy((char *)tx_data, "Configuration saved to flash successfully.\r\n");
        } else {
            strcpy((char *)tx_data, "ERROR: Failed to save configuration to flash!\r\n");
        }
        len = strlen((char *)tx_data);
    }
    /* Command: who */
    else if (strcmp(cmd_str, "who") == 0) {
        uint32_t ip, ip_end;
        uint32_t uptime_sec = xTaskGetTickCount() / 1000;
        
        len = snprintf((char *)tx_data, ctx->response_size,
                      "Master/Client Information:\r\n");
        
        if (is_TDMA_master) {
            len += snprintf((char *)tx_data + len, ctx->response_size - len,
                           "  Mode: MASTER\r\n"
                           "  My Callsign: %s\r\n"
                           "  My Client ID: 127\r\n",
                           CONF_radio_my_callsign + 2);
            
            ip = LAN_conf_applied.LAN_modem_IP;
            len += snprintf((char *)tx_data + len, ctx->response_size - len,
                           "  My IP: %u.%u.%u.%u\r\n\r\n",
                           (unsigned int)(ip >> 24) & 0xFF,
                           (unsigned int)(ip >> 16) & 0xFF,
                           (unsigned int)(ip >> 8) & 0xFF,
                           (unsigned int)ip & 0xFF);
            
            len += snprintf((char *)tx_data + len, ctx->response_size - len,
                           "Connected clients:\r\n");
            
            int clients = 0;
            for (int i = 0; i < RADIO_ADDR_TABLE_SIZE && len < (ctx->response_size - 100); i++) {
                if (CONF_radio_addr_table_status[i] != 0) {
                    ip = CONF_radio_addr_table_IP_begin[i];
                    ip_end = ip + CONF_radio_addr_table_IP_size[i] - 1;
                    
                    /* Calculate age */
                    uint32_t age_sec = 0;
                    if (CONF_radio_addr_table_date[i] > 0) {
                        age_sec = (uptime_sec > CONF_radio_addr_table_date[i]) ?
                                  (uptime_sec - CONF_radio_addr_table_date[i]) : 0;
                    }
                    
                    len += snprintf((char *)tx_data + len, ctx->response_size - len,
                                   "  [%d] %-10s  ID=%d  IP: %u.%u.%u.%u-%u.%u.%u.%u  Age: %lus\r\n",
                                   i,
                                   CONF_radio_addr_table_callsign[i],
                                   i,
                                   (unsigned int)(ip >> 24) & 0xFF,
                                   (unsigned int)(ip >> 16) & 0xFF,
                                   (unsigned int)(ip >> 8) & 0xFF,
                                   (unsigned int)ip & 0xFF,
                                   (unsigned int)(ip_end >> 24) & 0xFF,
                                   (unsigned int)(ip_end >> 16) & 0xFF,
                                   (unsigned int)(ip_end >> 8) & 0xFF,
                                   (unsigned int)ip_end & 0xFF,
                                   (unsigned long)age_sec);
                    clients++;
                }
            }
            
            if (clients == 0) {
                len += snprintf((char *)tx_data + len, ctx->response_size - len,
                               "  (no clients connected)\r\n");
            } else {
                len += snprintf((char *)tx_data + len, ctx->response_size - len,
                               "\r\nTotal: %d client%s connected\r\n",
                               clients, clients == 1 ? "" : "s");
            }
        }
        else {
            ip = LAN_conf_applied.LAN_modem_IP;
            len += snprintf((char *)tx_data + len, ctx->response_size - len,
                           "  Mode: CLIENT\r\n"
                           "  My Callsign: %s\r\n"
                           "  My Client ID: %u\r\n"
                           "  My IP: %u.%u.%u.%u\r\n"
                           "  Connection: %s\r\n"
                           "  Master: %s\r\n",
                           CONF_radio_my_callsign + 2,
                           my_radio_client_ID,
                           (unsigned int)(ip >> 24) & 0xFF,
                           (unsigned int)(ip >> 16) & 0xFF,
                           (unsigned int)(ip >> 8) & 0xFF,
                           (unsigned int)ip & 0xFF,
                           my_client_radio_connexion_state == 2 ? "Connected" :
                           my_client_radio_connexion_state == 1 ? "Waiting" : "Disconnected",
                           CONF_radio_master_callsign + 2);
        }
    }
    /* Command: reset_to_default */
    else if (strcmp(cmd_str, "reset_to_default") == 0) {
        const char *msg = "Restoring factory defaults and rebooting...\r\n";
        strcpy((char *)tx_data, msg);
        len = strlen(msg);
        
        /* Send response first */
        if (ctx->output_func && len > 0) {
            ctx->output_func(tx_data, len, ctx->user_data);
        }
        
        /* Restore factory defaults */
        Config_Flash_FactoryReset();
        
        vTaskDelay(pdMS_TO_TICKS(100));
        return CMD_RESULT_REBOOT;
    }
    /* Command: reboot */
    else if (strcmp(cmd_str, "reboot") == 0) {
        const char *msg = "Rebooting...\r\n";
        strcpy((char *)tx_data, msg);
        len = strlen(msg);
        
        /* Send response first */
        if (ctx->output_func && len > 0) {
            ctx->output_func(tx_data, len, ctx->user_data);
        }
        
        vTaskDelay(pdMS_TO_TICKS(100));
        return CMD_RESULT_REBOOT;
    }
    /* Command: exit/logout */
    else if (strcmp(cmd_str, "exit") == 0 || strcmp(cmd_str, "logout") == 0) {
        const char *msg = "Goodbye!\r\n";
        strcpy((char *)tx_data, msg);
        len = strlen(msg);
        
        if (ctx->output_func && len > 0) {
            ctx->output_func(tx_data, len, ctx->user_data);
        }
        
        return CMD_RESULT_EXIT;
    }
    /* Command: 73 */
    else if (strcmp(cmd_str, "73") == 0) {
        strcpy((char *)tx_data, "73!\r\n");
        len = strlen((char *)tx_data);
    }
    /* Unknown command or empty line */
    else if (strlen(cmd_str) > 0) {
        snprintf((char *)tx_data, ctx->response_size, 
                 "Unknown command: %s\r\nType 'help' for commands\r\n", cmd_str);
        len = strlen((char *)tx_data);
    }
    else {
        /* Empty line - just send prompt */
        len = 0;
    }
    
send_response:
    /* snprintf returns the untruncated length: never send more than the buffer holds */
    if (len >= (int)ctx->response_size) {
        len = (int)ctx->response_size - 1;
    }

    /* Send response if any */
    if (ctx->output_func && len > 0) {
        ctx->output_func(tx_data, len, ctx->user_data);
    }
    
    return CMD_RESULT_NORMAL;
}
