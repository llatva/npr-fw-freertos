/**
  ******************************************************************************
  * @file    task_ethernet.c
  * @brief   Ethernet <-> radio bridge (port of Eth_IPv4.cpp)
  ******************************************************************************
  * @attention
  *
  * This task is the single owner of W5500 socket 0 (MACRAW):
  *   - RX: one MACRAW frame at a time (2-byte length prefix handled), ARP goes to the
  *     ARP module (task_dhcp_arp.c), IPv4 goes through IPv4_to_radio().
  *   - radio -> LAN: the radio task reassembles IPv4 packets (14 bytes of header
  *     space + IP datagram) into packet store slots (pkt_store.h, external SRAM when
  *     present) and posts a slot descriptor to xEthernetTxQueue. Each packet is read
  *     into rx_buffer and routed by IPv4_from_radio() (LAN delivery with ARP
  *     resolution, forwarding to another radio client, or both). This task frees
  *     every slot it receives, or keeps one while an ARP answer is pending.
  *
  ******************************************************************************
  */

#include "task_ethernet.h"
#include "app_common.h"
#include "w5500_driver.h"
#include "task_radio_combined.h"
#include "task_dhcp_arp.h"
#include "watchdog.h"
#include "pkt_store.h"
#include <stdio.h>
#include <string.h>

/* Private defines -----------------------------------------------------------*/
#define ETHERTYPE_ARP       0x0806
#define ETHERTYPE_IPV4      0x0800
#define IP_PROTO_UDP        0x11
#define FDD_DOWN_PORT       0x1A3C  /* 6716 decimal */

#define ETH_MAX_FRAMES_PER_LOOP   8     /* RX frames handled before the TX queue is looked at */
#define ETH_TX_WAIT_MS            10    /* max wait for W5500 TX buffer space */
#define ETH_LOOKUP_NOT_FOUND      250   /* "no client" marker, as in the original */

/* Private variables ---------------------------------------------------------*/
static W5500_Context_t *hw5500 = NULL;

/* RX frame buffer (heap) */
static uint8_t *rx_buffer = NULL;
static uint16_t rx_buffer_size = 0;

/* Radio -> LAN packet waiting for an ARP answer (one packet, as in the original). It stays
 * in its packet store slot; only this task touches these variables. */
static volatile int8_t temp_Eth_slot = PKT_SLOT_NONE;
static uint32_t temp_Eth_buff_IP;
static int      temp_Eth_buff_size = 0;
static TickType_t temp_Eth_buff_tick;          /* when the packet was put on hold */
#define TEMP_ETH_HOLD_MS    1000U              /* drop the held packet after this */
#define ETH_TX_BOUNCE_SIZE  256U               /* slot -> W5500 copy chunk */
static uint8_t tx_bounce[ETH_TX_BOUNCE_SIZE];

/* Statistics */
static uint32_t rx_packet_count = 0;
static uint32_t arp_packet_count = 0;
static uint32_t ipv4_packet_count = 0;
static uint32_t tx_packet_count = 0;
static uint32_t tx_error_count = 0;
static uint32_t rx_drop_count = 0;

/* Private function prototypes -----------------------------------------------*/
static int  Eth_ReceiveFrame(uint16_t *flen_out);
static void IPv4_to_radio(uint8_t *eth_frame, int size);
static int  IPv4_from_radio(uint8_t *eth_frame, int size, int8_t slot);
static void Eth_HoldRelease(void);
static int  Eth_SendRawFrameFromSlot(const uint8_t *hdr, int8_t slot, uint16_t len);
static uint8_t lookfor_client_ID_from_IP(uint32_t ip_addr);
static int  Eth_RouteToRadio(uint32_t dest_IP_addr, uint8_t *client_ID);
static uint32_t IP_CharToInt(const uint8_t *ip_bytes);
static HAL_StatusTypeDef ConfigureRawSocket(void);
static HAL_StatusTypeDef ConfigureFddSocket(void);
static void FddUpdateDestination(void);

/**
 * @brief Initialize Ethernet task
 */
void EthernetTask_Init(W5500_Context_t *w5500_ctx)
{
    hw5500 = w5500_ctx;

    rx_buffer_size = GetActiveEthernetPacketDataSize();
    rx_buffer = (uint8_t *)pvPortMalloc(rx_buffer_size);
    if (rx_buffer == NULL) {
        printf("FATAL: Failed to allocate %u byte RX buffer for Ethernet task\r\n", rx_buffer_size);
        while (1);  /* Trap */
    }
    printf("Ethernet task init: RX buffer = %u bytes\r\n", rx_buffer_size);
}

/**
 * @brief Ethernet bridge task
 */
void vEthernetTask(void *argument)
{
    PktDesc_t desc;
    (void)argument;

    printf("Ethernet task started\r\n");

    /* MAC / IP / netmask / gateway first (original W5500_initial_configure) */
    if (DHCPARPTask_ApplyNetworkConfig() != 0) {
        printf("Ethernet task: WARNING network address setup failed\r\n");
    }
    /* Configure W5500 sockets once after scheduler starts (mutex-safe context). */
    if (W5500_ConfigureAppSockets(hw5500) != HAL_OK) {
        printf("Ethernet task: WARNING socket init failed\r\n");
    }
    if (ConfigureRawSocket() != HAL_OK) {
        printf("Ethernet task: WARNING RAW socket init failed\r\n");
    }
    if (ConfigureFddSocket() != HAL_OK) {
        printf("Ethernet task: WARNING FDD socket init failed\r\n");
    }

    TaskHandle_t self = xTaskGetCurrentTaskHandle();

    for (;;) {
        Watchdog_TaskCheckin(self);
        FddUpdateDestination();

        /* LAN -> radio / ARP: drain the MACRAW RX buffer, frame by frame */
        for (int n = 0; n < ETH_MAX_FRAMES_PER_LOOP; n++) {
            uint16_t flen = 0;
            int r = Eth_ReceiveFrame(&flen);
            if (r == 0) break;                   /* nothing pending */
            if (r < 0 || flen < 14) continue;    /* dropped / runt */

            uint16_t ethertype = (uint16_t)((rx_buffer[12] << 8) | rx_buffer[13]);
            rx_packet_count++;

            if (ethertype == ETHERTYPE_ARP) {
                arp_packet_count++;
                /* The FDD-up master does not take part in ARP (original behaviour) */
                if (!is_TDMA_master || CONF_radio.master_FDD < 2) {
                    ARP_RxPacketTreatment(rx_buffer, flen);
                }
            } else if (ethertype == ETHERTYPE_IPV4) {
                ipv4_packet_count++;
                RX_Eth_IPv4_counter++;
                IPv4_to_radio(rx_buffer, flen);
            }
        }

        /* radio -> LAN: reassembled IPv4 packets from the radio task (slot descriptors).
         * rx_buffer is free here: LAN frames above are fully handled. */
        while (xQueueReceive(xEthernetTxQueue, &desc, 0) == pdTRUE) {
            int kept = 0;
            if (desc.len > 14U && desc.len <= rx_buffer_size &&
                PktStore_Read(desc.slot, 14U, rx_buffer + 14, (uint16_t)(desc.len - 14U)) == HAL_OK) {
                memset(rx_buffer, 0, 14);
                kept = IPv4_from_radio(rx_buffer, desc.len, desc.slot);
            } else {
                tx_error_count++;
            }
            if (!kept) {
                PktStore_Free(desc.slot);
            }
        }

        /* held packet whose ARP answer never came */
        if (temp_Eth_slot != PKT_SLOT_NONE &&
            (xTaskGetTickCount() - temp_Eth_buff_tick) > pdMS_TO_TICKS(TEMP_ETH_HOLD_MS)) {
            Eth_HoldRelease();
        }

        vTaskDelay(pdMS_TO_TICKS(1));
    }
}

/**
 * @brief Configure socket 0 in MACRAW mode for Ethernet frame bridging
 */
static HAL_StatusTypeDef ConfigureRawSocket(void)
{
    uint8_t block = W5500_SOCKET_REG_BLOCK(W5500_SOCK_RAW);

    if (hw5500 == NULL) {
        return HAL_ERROR;
    }

    /* Match original behavior: 8KB RX, 4KB TX and MACRAW mode with filtering bits. */
    if (W5500_WriteByte(hw5500, W5500_Sn_RXBUF_SIZE, block, 0x08) != HAL_OK) return HAL_ERROR;
    if (W5500_WriteByte(hw5500, W5500_Sn_TXBUF_SIZE, block, 0x04) != HAL_OK) return HAL_ERROR;
    if (W5500_WriteByte(hw5500, W5500_Sn_MR, block, 0x34) != HAL_OK) return HAL_ERROR;
    if (W5500_WriteByte(hw5500, W5500_Sn_CR, block, W5500_Sn_CR_OPEN) != HAL_OK) return HAL_ERROR;

    return HAL_OK;
}

/**
 * @brief Socket 4: UDP 6718 -> master-down IP:6716 for raw frame forwarding (FDD up master)
 * @note  As in the original: 2 KB TX buffer, no RX buffer; the destination follows
 *        CONF_master_down_IP (FddUpdateDestination()).
 */
static uint32_t fdd_dest_ip_cached = 0xFFFFFFFFU;      /* forces the first write */

static HAL_StatusTypeDef ConfigureFddSocket(void)
{
    uint8_t block = W5500_SOCKET_REG_BLOCK(W5500_SOCK_FDD);
    uint8_t port[2];

    if (hw5500 == NULL) return HAL_ERROR;
    if (W5500_WriteByte(hw5500, W5500_Sn_RXBUF_SIZE, block, 0x00) != HAL_OK) return HAL_ERROR;
    if (W5500_WriteByte(hw5500, W5500_Sn_TXBUF_SIZE, block, 0x02) != HAL_OK) return HAL_ERROR;
    if (W5500_WriteByte(hw5500, W5500_Sn_MR, block, 0x42) != HAL_OK) return HAL_ERROR;   /* UDP, broadcast blocked */
    port[0] = 0x1A; port[1] = 0x3E;                    /* source port 6718 (0x1A3E) */
    if (W5500_WriteData(hw5500, W5500_Sn_PORT0, block, port, 2) != HAL_OK) return HAL_ERROR;
    port[0] = 0x1A; port[1] = 0x3C;                    /* destination port 6716 (0x1A3C) */
    if (W5500_WriteData(hw5500, W5500_Sn_DPORT0, block, port, 2) != HAL_OK) return HAL_ERROR;
    if (W5500_WriteByte(hw5500, W5500_Sn_CR, block, W5500_Sn_CR_OPEN) != HAL_OK) return HAL_ERROR;
    fdd_dest_ip_cached = 0xFFFFFFFFU;
    FddUpdateDestination();
    return HAL_OK;
}

static void FddUpdateDestination(void)
{
    uint32_t ip = CONF_master_down_IP;
    uint8_t b[4];

    if (hw5500 == NULL || ip == fdd_dest_ip_cached) return;
    b[0] = (uint8_t)(ip >> 24); b[1] = (uint8_t)(ip >> 16);
    b[2] = (uint8_t)(ip >> 8);  b[3] = (uint8_t)ip;
    if (W5500_WriteData(hw5500, W5500_Sn_DIPR0, W5500_SOCKET_REG_BLOCK(W5500_SOCK_FDD), b, 4) == HAL_OK) {
        fdd_dest_ip_cached = ip;
    }
}

void Eth_FddUpSendRaw(const uint8_t *raw, uint16_t size)
{
    if (hw5500 == NULL || raw == NULL || size == 0) return;
    if (W5500_GetTxFreeSize(hw5500, W5500_SOCK_FDD) < size) {
        tx_error_count++;                              /* previous datagrams not yet sent: drop */
        return;
    }
    if (W5500_SendData(hw5500, W5500_SOCK_FDD, raw, size) != HAL_OK) {
        tx_error_count++;
    }
}

/* ---- W5500 MACRAW access ------------------------------------------------------ */

/**
 * @brief Read the next MACRAW frame into rx_buffer (port of W5500_read_MAC_pckt)
 * @param flen_out Frame length without the 2-byte W5500 prefix
 * @retval 1 frame read, -1 frame dropped (oversize / error, RX pointer advanced), 0 nothing pending
 * @note   Each MACRAW frame is prefixed by a 2-byte big-endian length that includes
 *         the prefix itself. The RX read pointer must always advance by exactly that
 *         amount, otherwise the stream desynchronises.
 */
static int Eth_ReceiveFrame(uint16_t *flen_out)
{
    const uint8_t sock = W5500_SOCK_RAW;
    const uint8_t sock_block = W5500_SOCKET_REG_BLOCK(sock);
    const uint8_t rx_block = W5500_RX_BUFFER_BLOCK(sock);
    uint8_t hdr[2];
    uint16_t rsr, rd, total, flen;
    uint8_t ptr_buf[2];

    rsr = W5500_GetRxSize(hw5500, sock);
    if (rsr < 2) return 0;

    rd = W5500_ReadWord(hw5500, W5500_Sn_RX_RD0, sock_block);
    if (W5500_ReadData(hw5500, rd, rx_block, hdr, 2) != HAL_OK) return 0;
    total = (uint16_t)((hdr[0] << 8) | hdr[1]);

    if (total < 2 || total > rsr) {
        /* Corrupt prefix: discard everything that is pending to resynchronise */
        total = rsr;
        flen = 0;
        rx_drop_count++;
    } else {
        flen = (uint16_t)(total - 2);
    }

    int result = -1;
    if (flen > 0 && flen <= rx_buffer_size) {
        if (W5500_ReadData(hw5500, (uint16_t)(rd + 2), rx_block, rx_buffer, flen) == HAL_OK) {
            *flen_out = flen;
            result = 1;
        } else {
            rx_drop_count++;
        }
    } else if (flen > rx_buffer_size) {
        rx_drop_count++;          /* oversize frame: skipped but still consumed */
    }

    rd = (uint16_t)(rd + total);
    ptr_buf[0] = (uint8_t)(rd >> 8);
    ptr_buf[1] = (uint8_t)(rd & 0xFF);
    (void)W5500_WriteData(hw5500, W5500_Sn_RX_RD0, sock_block, ptr_buf, 2);
    (void)W5500_ExecCommand(hw5500, sock, W5500_Sn_CR_RECV);
    return result;
}

/**
 * @brief Send one Ethernet frame on the MACRAW socket
 * @retval 0 on success, -1 if the W5500 TX buffer stayed full or the write failed
 * @note   Only the Ethernet task calls this (socket 0 owner). W5500_SendData() already
 *         issues the SEND command.
 */
int Eth_SendRawFrame(const uint8_t *frame, uint16_t len)
{
    if (hw5500 == NULL || frame == NULL || len == 0) return -1;

    for (int i = 0; i <= ETH_TX_WAIT_MS; i++) {
        if (W5500_GetTxFreeSize(hw5500, W5500_SOCK_RAW) >= len) {
            if (W5500_SendData(hw5500, W5500_SOCK_RAW, frame, len) == HAL_OK) {
                tx_packet_count++;
                return 0;
            }
            break;
        }
        vTaskDelay(1);
    }
    tx_error_count++;
    return -1;
}

/**
 * @brief Send a frame held in a packet store slot: the 14-byte header comes from hdr,
 *        the payload is copied slot -> W5500 TX buffer in ETH_TX_BOUNCE_SIZE chunks.
 * @retval 0 on success, -1 on a full TX buffer or a read/write error
 */
static int Eth_SendRawFrameFromSlot(const uint8_t *hdr, int8_t slot, uint16_t len)
{
    const uint8_t sock_block = W5500_SOCKET_REG_BLOCK(W5500_SOCK_RAW);
    const uint8_t tx_block = W5500_TX_BUFFER_BLOCK(W5500_SOCK_RAW);

    if (hw5500 == NULL || hdr == NULL || len <= 14U) return -1;

    for (int i = 0; i <= ETH_TX_WAIT_MS; i++) {
        if (W5500_GetTxFreeSize(hw5500, W5500_SOCK_RAW) >= len) {
            uint16_t ptr = W5500_ReadWord(hw5500, W5500_Sn_TX_WR0, sock_block);
            HAL_StatusTypeDef st = W5500_WriteData(hw5500, ptr, tx_block, hdr, 14);
            for (uint16_t off = 14U; off < len && st == HAL_OK; ) {
                uint16_t n = (uint16_t)(len - off);
                if (n > ETH_TX_BOUNCE_SIZE) n = (uint16_t)ETH_TX_BOUNCE_SIZE;
                st = PktStore_Read(slot, off, tx_bounce, n);
                if (st == HAL_OK) {
                    st = W5500_WriteData(hw5500, (uint16_t)(ptr + off), tx_block, tx_bounce, n);
                }
                off = (uint16_t)(off + n);
            }
            if (st == HAL_OK) {
                uint8_t ptr_buf[2];
                ptr = (uint16_t)(ptr + len);
                ptr_buf[0] = (uint8_t)(ptr >> 8);
                ptr_buf[1] = (uint8_t)(ptr & 0xFF);
                st = W5500_WriteData(hw5500, W5500_Sn_TX_WR0, sock_block, ptr_buf, 2);
            }
            if (st == HAL_OK && W5500_ExecCommand(hw5500, W5500_SOCK_RAW, W5500_Sn_CR_SEND) == HAL_OK) {
                tx_packet_count++;
                return 0;
            }
            break;
        }
        vTaskDelay(1);
    }
    tx_error_count++;
    return -1;
}

/**
 * @brief Decide whether a datagram for dest_IP_addr leaves through the radio.
 * @param client_ID Receives the radio client address to use when 1 is returned
 * @retval 1 = send over radio, 0 = not a radio destination
 * @note  Same rules the LAN->radio path always used (master: radio IP pool lookup;
 *        client: everything outside its own DHCP range goes to the master).
 */
static int Eth_RouteToRadio(uint32_t dest_IP_addr, uint8_t *client_ID)
{
    int radio_tx_need = 0;

    if (is_TDMA_master && dest_IP_addr != LAN_conf_applied.LAN_modem_IP) {
        if (dest_IP_addr >= CONF_radio_IP_start &&
            dest_IP_addr < (CONF_radio_IP_start + CONF_radio_IP_size)) {
            uint8_t id = lookfor_client_ID_from_IP(dest_IP_addr);
            if (id < ETH_LOOKUP_NOT_FOUND) { *client_ID = id; radio_tx_need = 1; }
        }
    }
    if (!is_TDMA_master && dest_IP_addr != LAN_conf_applied.LAN_modem_IP) {
        int in_subnet = (dest_IP_addr & LAN_conf_applied.LAN_subnet_mask) ==
                        (LAN_conf_applied.LAN_modem_IP & LAN_conf_applied.LAN_subnet_mask);
        int in_client = (dest_IP_addr >= LAN_conf_applied.DHCP_range_start) &&
                        (dest_IP_addr < (LAN_conf_applied.DHCP_range_start +
                                         LAN_conf_applied.DHCP_range_size));
        /* inside subnet but outside our own range -> to master */
        if (in_subnet && !in_client) {
            *client_ID = my_radio_client_ID;
            radio_tx_need = 1;
        }
        /* outside subnet and default route active -> to master */
        if (!in_subnet && LAN_conf_applied.LAN_def_route_activ == 1) {
            *client_ID = my_radio_client_ID;
            radio_tx_need = 1;
        }
    }
    return radio_tx_need;
}

/* ---- ICMP echo ("ping" CLI command) ---------------------------------------------
 * The request is built here and pushed to the radio; the matching echo reply comes back
 * through IPv4_from_radio(), which stores it for the CLI instead of bridging it to the LAN
 * (the reply is addressed to the modem itself). */
#define PING_PAYLOAD_LEN  32U

static volatile struct {
    uint32_t  src;        /* reply source address */
    uint16_t  id, seq;
    uint8_t   ttl;
    volatile uint8_t got; /* 1 = a reply for (id, seq) is stored */
    TickType_t rx_tick;
} ping_rx;
static TickType_t ping_tx_tick;
static uint16_t ping_want_id, ping_want_seq;

static uint16_t Eth_InetChecksum(const uint8_t *d, uint16_t len)
{
    uint32_t sum = 0;
    for (uint16_t i = 0; i + 1U < len; i += 2U) sum += (uint32_t)((d[i] << 8) | d[i + 1U]);
    if (len & 1U) sum += (uint32_t)(d[len - 1U] << 8);
    while (sum >> 16) sum = (sum & 0xFFFFU) + (sum >> 16);
    return (uint16_t)~sum;
}

/**
 * @brief Send one ICMP echo request over the radio (called from the CLI task)
 * @retval 0 sent, -1 radio link down or no radio route to dst, -2 radio TX queue refused it
 */
int Eth_PingSend(uint32_t dst_ip, uint16_t id, uint16_t seq)
{
    uint8_t pkt[20 + 8 + PING_PAYLOAD_LEN];
    uint8_t client_ID = 0;
    uint32_t src_ip = LAN_conf_applied.LAN_modem_IP;
    uint16_t ck;

    if (my_client_radio_connexion_state != 2 || !Eth_RouteToRadio(dst_ip, &client_ID)) return -1;

    memset(pkt, 0, sizeof(pkt));
    pkt[0] = 0x45;
    pkt[2] = (uint8_t)(sizeof(pkt) >> 8);  pkt[3] = (uint8_t)sizeof(pkt);
    pkt[4] = (uint8_t)(seq >> 8);          pkt[5] = (uint8_t)seq;     /* IP id */
    pkt[6] = 0x40;                                                     /* DF */
    pkt[8] = 64;                                                       /* TTL */
    pkt[9] = 1;                                                        /* ICMP */
    for (int i = 0; i < 4; i++) {
        pkt[12 + i] = (uint8_t)(src_ip >> (24 - 8 * i));
        pkt[16 + i] = (uint8_t)(dst_ip >> (24 - 8 * i));
    }
    ck = Eth_InetChecksum(pkt, 20);
    pkt[10] = (uint8_t)(ck >> 8);  pkt[11] = (uint8_t)ck;

    pkt[20] = 8;                                                       /* echo request */
    pkt[24] = (uint8_t)(id >> 8);  pkt[25] = (uint8_t)id;
    pkt[26] = (uint8_t)(seq >> 8); pkt[27] = (uint8_t)seq;
    for (uint16_t i = 0; i < PING_PAYLOAD_LEN; i++) pkt[28 + i] = (uint8_t)('a' + (i % 23U));
    ck = Eth_InetChecksum(pkt + 20, 8 + PING_PAYLOAD_LEN);
    pkt[22] = (uint8_t)(ck >> 8);  pkt[23] = (uint8_t)ck;

    ping_want_id = id;
    ping_want_seq = seq;
    ping_rx.got = 0;
    ping_tx_tick = xTaskGetTickCount();
    return Radio_SegmentAndPush(pkt, (int)sizeof(pkt), client_ID, 0x02) ? 0 : -2;
}

/**
 * @brief Fetch the reply to the last request, if it has arrived
 * @retval 1 reply present (outputs filled), 0 not yet
 */
int Eth_PingGetReply(uint32_t *src_ip, uint8_t *ttl, uint32_t *rtt_ms)
{
    if (!ping_rx.got) return 0;
    *src_ip = ping_rx.src;
    *ttl = ping_rx.ttl;
    *rtt_ms = (uint32_t)(ping_rx.rx_tick - ping_tx_tick) * 1000U / configTICK_RATE_HZ;
    ping_rx.got = 0;
    return 1;
}

/* Echo reply addressed to the modem: keep it for the CLI. @retval 1 consumed */
static int Eth_PingRxReply(const uint8_t *ip, int ip_len)
{
    uint16_t ihl = (uint16_t)((ip[0] & 0x0F) * 4);
    const uint8_t *icmp = ip + ihl;

    if (ip[9] != 1 || ihl < 20 || ip_len < (int)ihl + 8) return 0;
    if (IP_CharToInt(ip + 16) != LAN_conf_applied.LAN_modem_IP) return 0;
    if (icmp[0] != 0 || icmp[1] != 0) return 0;                       /* echo reply only */
    if ((uint16_t)((icmp[4] << 8) | icmp[5]) == ping_want_id &&
        (uint16_t)((icmp[6] << 8) | icmp[7]) == ping_want_seq) {
        ping_rx.src = IP_CharToInt(ip + 12);
        ping_rx.ttl = ip[8];
        ping_rx.rx_tick = xTaskGetTickCount();
        ping_rx.got = 1;
    }
    return 1;                                                          /* never bridged to the LAN */
}

/* ---- Routing (port of Eth_IPv4.cpp) -------------------------------------------- */

/**
 * @brief LAN -> radio. Port of Eth_RX_dequeue() dispatch + IPv4_to_radio().
 * @param eth_frame Complete Ethernet frame (header at offset 0)
 */
static void IPv4_to_radio(uint8_t *eth_frame, int size)
{
    uint8_t *ip = eth_frame + 14;
    uint8_t  loc_client_ID = 0;
    uint32_t dest_IP_addr;
    int radio_tx_need = 0;

    if (size < 14 + 20 || (ip[0] >> 4) != 4) return;

    dest_IP_addr = IP_CharToInt(ip + 16);

    /* FDD downlink: UDP/6716 to the modem itself carries a raw radio frame */
    if (is_TDMA_master && CONF_radio.master_FDD == 1 &&
        ip[9] == IP_PROTO_UDP && dest_IP_addr == LAN_conf_applied.LAN_modem_IP) {
        uint16_t ihl = (uint16_t)((ip[0] & 0x0F) * 4);
        if (ihl >= 20 && size >= 14 + ihl + 8) {
            const uint8_t *udp = ip + ihl;
            uint16_t dst_port = (uint16_t)((udp[2] << 8) | udp[3]);
            uint16_t udp_len  = (uint16_t)((udp[4] << 8) | udp[5]);
            if (dst_port == FDD_DOWN_PORT) {
                if (udp_len >= 8 + 6 && udp_len <= 8 + 400 && (int)(14 + ihl + udp_len) <= size) {
                    Radio_InjectRawFrame(udp + 8, (uint16_t)(udp_len - 8));
                }
                return;
            }
        }
    }

    /* Only frames addressed to our MAC (no broadcast / multicast) are bridged */
    if (memcmp(eth_frame, CONF_modem_MAC, 6) != 0) return;

    radio_tx_need = Eth_RouteToRadio(dest_IP_addr, &loc_client_ID);

    if (radio_tx_need && my_client_radio_connexion_state == 2) {
        /* 0x02 = IPv4 access protocol; the radio side only needs the IP datagram */
        if (!Radio_SegmentAndPush(eth_frame + 14, size - 14, loc_client_ID, 0x02)) {
            tx_error_count++;
        }
    }
}

/**
 * @brief radio -> LAN / other client. Port of IPv4_from_radio().
 * @param eth_frame 14 bytes header space (to be filled) + IPv4 datagram
 * @param size      Total size including the 14 header bytes
 */
static int IPv4_from_radio(uint8_t *eth_frame, int size, int8_t slot)
{
    int kept = 0;
    uint32_t dest_IP_addr;
    uint32_t LAN_dest_IP = 0;
    uint8_t  loc_client_ID = 0;
    int local_size;
    int eth_TX_need = 0;
    int radio_tx_need = 0;

    if (size < 14 + 20) return 0;

    dest_IP_addr = IP_CharToInt(eth_frame + 30);
    local_size = (eth_frame[16] << 8) | eth_frame[17];            /* IPv4 total length */
    if (local_size < 20 || local_size + 14 > size) {              /* inconsistent: drop */
        tx_error_count++;
        return 0;
    }

    if (Eth_PingRxReply(eth_frame + 14, local_size)) return 0;

    if (is_TDMA_master) {
        int in_subnet = (dest_IP_addr & LAN_conf_applied.LAN_subnet_mask) ==
                        (LAN_conf_applied.LAN_modem_IP & LAN_conf_applied.LAN_subnet_mask);
        int in_radio  = (dest_IP_addr >= CONF_radio_IP_start) &&
                        (dest_IP_addr < (CONF_radio_IP_start + CONF_radio_IP_size));
        /* destined to an IP on the LAN */
        if (in_subnet && !in_radio) {
            eth_TX_need = 1;
            LAN_dest_IP = dest_IP_addr;
        }
        /* destined outside the subnet: via the default gateway */
        if (!in_subnet && LAN_conf_applied.LAN_def_route_activ == 1) {
            eth_TX_need = 1;
            LAN_dest_IP = LAN_conf_applied.LAN_def_route;
        }
        /* forward to another radio client */
        if (in_radio) {
            loc_client_ID = lookfor_client_ID_from_IP(dest_IP_addr);
            if (loc_client_ID < ETH_LOOKUP_NOT_FOUND) radio_tx_need = 1;
        }
    } else {
        if (dest_IP_addr >= LAN_conf_applied.DHCP_range_start &&
            dest_IP_addr < (LAN_conf_applied.DHCP_range_start + LAN_conf_applied.DHCP_range_size)) {
            eth_TX_need = 1;
            LAN_dest_IP = dest_IP_addr;
        }
    }

    if (eth_TX_need && local_size < 1510) {
        memcpy(eth_frame + 6, CONF_modem_MAC, 6);
        eth_frame[12] = 0x08;                                     /* Ethertype IPv4 */
        eth_frame[13] = 0x00;
        if (DHCP_ARP_LookforMACFromIP(eth_frame, LAN_dest_IP)) {
            (void)Eth_SendRawFrame(eth_frame, (uint16_t)(local_size + 14));
        } else if (slot != PKT_SLOT_NONE &&
                   PktStore_Write(slot, 0, eth_frame, 14) == HAL_OK) {
            /* hold the packet in its slot until the ARP reply arrives (Eth_FlushTempBuffer);
             * the header (source MAC, ethertype) is stored with it */
            Eth_HoldRelease();                                    /* one held packet, as in the original */
            temp_Eth_buff_IP = LAN_dest_IP;
            temp_Eth_buff_size = local_size + 14;
            temp_Eth_buff_tick = xTaskGetTickCount();
            temp_Eth_slot = slot;
            kept = 1;
        } else {
            tx_error_count++;
        }
    }

    if (radio_tx_need) {
        if (!Radio_SegmentAndPush(eth_frame + 14, local_size, loc_client_ID, 0x02)) {
            tx_error_count++;
        }
    }
    return kept;                       /* 1: the slot is now owned by the ARP hold */
}

static void Eth_HoldRelease(void)
{
    if (temp_Eth_slot != PKT_SLOT_NONE) {
        PktStore_Free(temp_Eth_slot);
        temp_Eth_slot = PKT_SLOT_NONE;
    }
    temp_Eth_buff_size = 0;
}

int8_t Eth_GetHeldSlot(void)
{
    return temp_Eth_slot;
}

/**
 * @brief Release the packet held for ARP resolution (port of flush_temp_Eth_buffer)
 * @note  Called from the ARP module when a reply from loc_IP has been learned.
 */
void Eth_FlushTempBuffer(uint32_t loc_IP)
{
    uint8_t hdr[14];

    if (temp_Eth_slot == PKT_SLOT_NONE) {
        return;
    }
    if ((xTaskGetTickCount() - temp_Eth_buff_tick) > pdMS_TO_TICKS(TEMP_ETH_HOLD_MS)) {
        Eth_HoldRelease();                                           /* too old: drop */
        return;
    }
    if (loc_IP == temp_Eth_buff_IP) {
        /* rx_buffer holds the ARP frame being processed: stream from the slot instead */
        if (PktStore_Read(temp_Eth_slot, 0, hdr, sizeof(hdr)) == HAL_OK &&
            DHCP_ARP_LookforMACFromIP(hdr, loc_IP)) {                /* puts the MAC in the header */
            (void)Eth_SendRawFrameFromSlot(hdr, temp_Eth_slot, (uint16_t)temp_Eth_buff_size);
        }
        Eth_HoldRelease();
    }
}

/**
 * @brief Look up the radio client that owns an IP (port of lookfor_client_ID_from_IP)
 * @return client ID, or 250 if none (the last matching table entry wins, as in the original)
 */
static uint8_t lookfor_client_ID_from_IP(uint32_t ip_addr)
{
    uint8_t i_found = ETH_LOOKUP_NOT_FOUND;

    for (uint8_t i = 0; i < RADIO_ADDR_TABLE_SIZE; i++) {
        uint32_t last_IP = CONF_radio_addr_table_IP_begin[i] + CONF_radio_addr_table_IP_size[i];
        if (ip_addr >= CONF_radio_addr_table_IP_begin[i] && ip_addr < last_IP) {
            i_found = i;
        }
    }
    return i_found;
}

static uint32_t IP_CharToInt(const uint8_t *ip_bytes)
{
    return ((uint32_t)ip_bytes[0] << 24) |
           ((uint32_t)ip_bytes[1] << 16) |
           ((uint32_t)ip_bytes[2] << 8) |
           ((uint32_t)ip_bytes[3]);
}
