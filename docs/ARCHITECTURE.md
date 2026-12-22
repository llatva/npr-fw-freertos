# NPR-70 Firmware Architecture

**Version**: 1.8 (June 7, 2026)  
**Status**: Core protocol implementation complete - Ready for hardware testing

This document describes the technical architecture of the NPR-70 modem firmware running on FreeRTOS 11.1.0 LTS. It covers the system design, task architecture, data flow, protocol implementation, and hardware interfaces.

---

## Table of Contents

1. [System Overview](#system-overview)
2. [Hardware Platform](#hardware-platform)
3. [FreeRTOS Task Architecture](#freertos-task-architecture)
4. [Data Flow](#data-flow)
5. [Protocol Stack](#protocol-stack)
6. [Memory Architecture](#memory-architecture)
7. [Inter-Task Communication](#inter-task-communication)
8. [Driver Architecture](#driver-architecture)
9. [Error Handling & Monitoring](#error-handling--monitoring)

---

## System Overview

The NPR-70 is a high-speed amateur radio data modem that bridges Ethernet networks over radio links using TDMA (Time Division Multiple Access). The firmware implements a complete protocol stack for bidirectional IPv4 routing between Ethernet and radio interfaces.

### Key Features

- **Bidirectional IPv4 Routing**: Full Ethernet ↔ Radio data path with segmentation and reassembly
- **TDMA Protocol**: 100ms frame duration, 6.84ms slot timing, master/client synchronization
- **FEC Error Correction**: (4,3) forward error correction with CRC validation
- **DHCP Server**: Dynamic IP allocation for radio clients
- **ARP Proxy**: Transparent address resolution for radio-side clients
- **Management Interfaces**: Telnet (TCP port 23), Serial CLI (USART2, 921600 baud) and an HTTP status + configuration GUI (TCP port 80, `task_http.c`, W5500 sockets 6 and 7; same reachability as telnet: Ethernet side only)
- **SNMP Agent**: Network management via UDP port 161

### Design Philosophy

1. **Real-time Operation**: Priority-based preemptive scheduling ensures radio timing requirements are met
2. **Resource Efficiency**: Carefully optimized for 64KB RAM constraint with external SRAM offload
3. **Modularity**: Clear separation of concerns with dedicated tasks for each protocol layer
4. **Reliability**: Watchdog monitoring, error detection, and graceful degradation

---

## Hardware Platform

### Microcontroller: STM32L432KC

- **Core**: ARM Cortex-M4F @ 80 MHz
- **Flash**: 256 KB
- **Internal RAM**: 64 KB
- **FPU**: Hardware floating-point (FPv4-SP-D16)
- **Timers**: TIM2 configured as 1 MHz microsecond counter for TDMA timing

### Peripherals

#### SPI1: Radio Interface
- **Device**: Silicon Labs SI4463 radio transceiver
- **Frequency**: 420-450 MHz (70cm band) or 144-148 MHz (2m band)
- **Modulation**: GMSK with configurable data rates
- **Chip Select**: PA4
- **Interrupt**: PA3 (radio packet events)
- **Mutex**: `xSPI1Mutex` for thread-safe access

#### SPI3: Ethernet & External RAM (Shared Bus)
- **W5500 Ethernet Controller**
  - 10/100 Mbps Ethernet MAC/PHY
  - Hardware TCP/IP offload (8 sockets)
  - Chip Select: PA15
  - Interrupt: PB4
- **23LC1024 External SRAM** (128 KB)
  - RX FIFO buffer storage (2048 bytes)
  - Packet buffer overflow storage
  - Chip Select: PB0
  - Sequential mode for efficient transfers
- **Mutex**: `xSPI3Mutex` for shared bus arbitration

#### UART2: Serial Console
- **Baud Rate**: 921600 baud, 8N1
- **Pins**: PA2 (TX), PA15 (RX)
- **Purpose**: Local CLI access and debugging

### Memory Map

```
SRAM1 (48 KB, 0x20000000):
├── FreeRTOS heap (29 KB)         - Task stacks + TCBs, queues, mutexes, Ethernet RX buffer
├── .data/.bss (~12 KB)           - Static tables and buffers, idle/timer task stacks
└── MSP / ISR stack (1.5 KB min)  - Plus ~5 KB unreserved slack above it

SRAM2 (16 KB, 0x10000000, PLACE_IN_SRAM2):
├── Radio TX frame ring (6 KB)    - Consumed by the radio ISR
├── Radio RX FIFO (2 KB)          - Filled by the radio ISR
└── Task-local buffers (~5 KB)    - CLI/telnet/HTTP responses, task lists, DHCP

External SRAM (128 KB, 23LC1024 on SPI3, optional):
├── 0x00000-0x00FFF (4 KB)        - Reserved: boot self-test
├── 0x01000-0x10FFF (64 KB)       - Packet store: 32 slots x 2 KB (radio -> LAN packets)
└── 0x11000-0x1FFFF (60 KB)       - Unused (reserved for TX staging / logging)

Flash (256 KB):
├── Application Code (~70 KB)     - Firmware v1.8 with full routing + FDD downlink
├── HAL/Middleware (~50 KB)       - STM32 HAL, FreeRTOS kernel
├── Configuration Data (~2 KB)    - Settings stored in flash
└── Available (~134 KB)           - Future features, firmware updates
```

---

## FreeRTOS Task Architecture

The firmware runs 9 application tasks with priority-based preemptive scheduling:

### Task Priority Levels

```
Priority 7: Radio Combined Task      [Highest]
Priority 6: TDMA Task
Priority 5: Signaling Task
Priority 4: Ethernet Task
Priority 3: DHCP/ARP Task, SNMP Task
Priority 2: Telnet Task
Priority 1: Serial CLI Task, Monitor Task
Priority 0: IDLE Task                [Lowest]
```

### Task Descriptions

#### 1. Radio Core (ISR domain) + Radio RX Task (Priority 7) — `Application/Radio/radio_core.c`, `task_radio_combined.c`

**Purpose**: The Si4463 link layer is a port of the mbed `SI4463.cpp` ISR state machine and
runs **in interrupt context**, not in a task. A small task drains the received frames.

**Radio core (v1.9.0)**:
- `EXTI3` (Si4463 nIRQ) and the four `TIM2` compare channels run at NVIC priority 5, so they never
  preempt each other (same serialisation the mbed Timeout/InterruptIn firmware had). The mbed
  `Timeout` objects map to TIM2 channels: CC1 `prepa_TX_1`, CC2 `prepa_TX_2`, CC3 `decide_new_TX`,
  CC4 RX timeout (modulation 24 clients).
- SPI1 is owned by this ISR domain and driven with direct register access. Tasks only touch it through
  `Radio_Lock()/Radio_Unlock()` (masks EXTI3 + TIM2 CC interrupts) and only while the radio is idle/off.
- RX: `rx_it()` (RX_IT) reads FRR, treats SYNC / FIFO-almost-full / packet-received, streams the
  Si4463 FIFO into the 2 KB RX FIFO (32-bit free-running indices) behind a 5-byte header
  `[timer(24 bit)][RSSI][len]`; a frame that does not fit is discarded instead of corrupting older data.
  A task notification wakes the radio task when a frame is complete.
- TX: `prepa_TX_1 → prepa_TX_2 (+350 µs) → decide_new_TX (+530 µs)` as in the original: the master
  always sends the TDMA allocation frame first, then queued data while the slot budget allows; clients
  send a NULL frame or queued data. `tx_new_frame()` pre-fills 30 bytes, issues START_TX and refills the
  FIFO on almost-empty (`hw_tx_it()`).
- TX frame FIFO: byte ring (6 KB, SRAM2) of `[timer coarse][len][TDMA][FEC...]` frames accounted in
  128-byte blocks like the original (queue depth in the TDMA byte = blocks/3); old frames are purged
  (`CONF_Tx_rframe_timeout`); admission control per priority (IP data vs. signaling).
- Configuration: `Radio_ConfigureAll()` (SDN reset sequence, per-modulation Si4463 register table and
  TDMA/preamble constants, sync word from network ID, PA power, frequency/VCO hop commands),
  `Radio_On/Off/OffIfNecessary/RestartIfNecessary`, `Radio_TxTest`, temperature supervision.

**Radio RX task** (`vRadioTask`):
- Woken by the ISR (1-tick fallback also drives `TDMA_SlaveTimeout()`), port of `radio_RX_FIFO_dequeue()`
- FEC decode (single corrupted field is repaired from the parity field), BER/RSSI filters
- TA measurement (master), client-ID filter, reassembly of IPv4 segments, routing by protocol byte:
  - `0x02` (IPv4): reassemble into a packet store slot → slot descriptor on xEthernetTxQueue → W5500 (Ethernet task owns the socket)
  - `0x1E` (Signaling): `Signaling_ProcessRxFrame()`
  - `0x1F` (TDMA allocation, clients): `TDMA_SlaveAllocExploitation()`
  - `0x00` (NULL): no-op
- `TDMA_ByteRxInterp()` after every frame (client: schedules the next burst via TIM2 CC1)
- `Radio_SegmentAndPush()` (producer side of the TX FIFO, used by the Ethernet task)

**Stack Size**: 320 words

**Critical Timing**: the ISR work is bounded by the original's polling loops (nIRQ re-check, guard of 64
iterations); the task has no hard real-time requirement apart from the 2 ms TDMA slave-timeout window.

---

#### 2. TDMA Logic + Housekeeping Task (Priority 6) — `task_tdma.c`

**Purpose**: `task_tdma.c` holds the TDMA algorithm (port of `TDMA.cpp`) that is called from the radio ISR
domain and the radio RX task; `vTDMATask` is the radio housekeeping task.

**Stack Size**: 320 words

**TDMA algorithm** (timings come from the per-modulation table in `radio_core.c`, e.g. mod 22:
176 ms frame, 9.48 ms slot, 4.33 ms reduced slot):
- **Master**: `TDMA_MasterAllocation()` (run from `prepa_TX_1`) allocates up to 15 slots per frame
  (fast/slow clients, multiframe masks, discovery slot `0x7E`), applies each client's filtered timing advance,
  and builds the allocation frame (protocol `0x1F`) into `TX_TDMA_intern_data`
- **Client**: `TDMA_SlaveAllocExploitation()` reads its slot offset/length/multiframe mask;
  `TDMA_ByteRxInterp()` (on each master sync frame) schedules `prepa_TX_1` via TIM2 CC1;
  `TDMA_SlaveTimeout()` allows one extra burst if a master top is missed
- `TDMA_ByteElaboration()` builds the TDMA byte (master: frame number; client: TX queue depth; sync bit; parity)
- `TDMA_TA_MeasureSingleFrame()` measures the timing advance from the first frame of an uplink burst (IIR 0.9)

**Housekeeping task**: boot-time `Radio_ConfigureAll()` + `Radio_On()`, status LED (PA12), and the 30 s
temperature check/recalibration. It checks in with the watchdog.

**Timing Source**: TIM2, 32-bit 1 MHz counter (`GetMicrosecondTimer()`); compare channels CC1..CC4 drive the radio timers

---

#### 3. Signaling Task (Priority 5) — `task_signaling.c`

**Purpose**: Network signaling protocol for client registration and keep-alive.

**Stack Size**: 320 words

**Responsibilities** (v1.11.1: single context):
- The radio task only *queues* received signaling frames (`Signaling_ProcessRxFrame`, 3-slot queue of 368-byte items, dropped when full; peers retry). This task is the only place that parses them and builds ACK/NACK/WHOIS/CONNECT frames, together with the periodic call, so no TX scratch buffer is shared between tasks
- Process signaling frames from radio (protocol 0x1E)
- Handle client registration requests
- Maintain client connection state
- Send periodic keep-alive frames
- Update TDMA table with client addresses
- Measure and track timing advance (TA) for synchronization

**Signaling Protocol**:
- Registration: Client announces presence to master
- Keep-alive: Periodic heartbeat to maintain connection
- Disconnect: Clean shutdown notification

---

#### 4. Ethernet Task (Priority 4) — `task_ethernet.c`

**Purpose**: Single owner of W5500 socket 0 (MACRAW). Port of `Eth_IPv4.cpp`: LAN↔radio IPv4 bridging, ARP, FDD downlink injection.

**Stack Size**: 224 words

**Responsibilities** (v1.10.0):
- **LAN → radio**: `Eth_ReceiveFrame()` reads one MACRAW frame at a time (the 2-byte length prefix includes itself; the RX read pointer is always advanced by exactly that length). ARP frames go to the ARP module, IPv4 frames to `IPv4_to_radio()`:
  - frames not addressed to the modem MAC are ignored (no broadcast/multicast bridging)
  - master: destination in the radio IP range → `lookfor_client_ID_from_IP()` → `Radio_SegmentAndPush()`
  - client: inside subnet but outside own range, or outside subnet with default route → to the master (`my_radio_client_ID`), only when connected (state 2)
  - **FDD downlink**: UDP/6716 to the modem IP on an FDD-down master → `Radio_InjectRawFrame()`
- **radio → LAN**: the radio task reassembles IPv4 packets (14 bytes header space + datagram) into packet store slots and posts a 4-byte descriptor (`PktDesc_t`) to `xEthernetTxQueue`. The Ethernet task reads each packet into its `rx_buffer`, frees the slot, and `IPv4_from_radio()` routes it:
  - master: LAN IP (inside subnet, outside radio range) or default gateway → Ethernet; radio-range IP → forwarded to another client (hairpin)
  - client: destination in own DHCP range → Ethernet
  - Ethernet delivery fills source MAC/ethertype and resolves the destination MAC with `DHCP_ARP_LookforMACFromIP()`; on a miss one packet stays in its packet store slot (header written back) and an ARP request is sent; the ARP reply (`ARPClientAnswerTreatment` → `Eth_FlushTempBuffer`) streams it slot → W5500 in 256-byte chunks and frees the slot, and a held packet is dropped after 1 s
  - the IPv4 total-length field is validated against the received size before it is used
- **ARP module** (`task_dhcp_arp.c`, called from this task): proxy ARP (master answers for the radio range, client for in-subnet addresses outside its range, gratuitous ARP ignored), learning from replies, `ARP_ClientRequest()`, ageing (2-stage timeout: status 2 → 3 → 0). The 32-entry table is shared with the DHCP server (critical sections protect it)
- `Eth_SendRawFrame()` waits up to ~10 ms for W5500 TX space; `W5500_SendData()` already issues SEND

**Protocol Byte Assignment**:
- `0x02`: IPv4 data packets
- Other protocols handled by specialized tasks

---

#### 5. DHCP/ARP Task (Priority 3) — `task_dhcp_arp.c`

**Purpose**: DHCP server and ARP proxy for radio clients.

**Stack Size**: 160 words (640 bytes)

**Responsibilities**:
- **DHCP Server** (UDP port 67):
  - Receive DISCOVER/REQUEST from clients via W5500 socket
  - Allocate IPs from configured pool (e.g., 192.168.10.100-199)
  - Send OFFER/ACK responses
  - Maintain lease table with timers
  - Support broadcast (255.255.255.255)
- **ARP Proxy**:
  - Maintain ARP table for radio clients
  - Proxy ARP requests/replies between Ethernet and radio
  - Age out stale entries

**DHCP Transaction Flow**:
```
Client                  Master (DHCP Server)
  |                            |
  |-------- DISCOVER --------->|
  |                            |  Allocate IP from pool
  |<-------- OFFER ------------|
  |                            |
  |-------- REQUEST ---------->|
  |                            |  Commit lease
  |<-------- ACK --------------|
  |                            |
```

---

#### 6. SNMP Task (Priority 3) — `task_snmp.c`

**Purpose**: SNMP agent for network management.

**Stack Size**: 160 words (640 bytes)

**Responsibilities**:
- Listen on UDP port 161 via W5500 socket
- Parse SNMP GET/SET requests
- Respond with NPR-70 MIB variables
- Provide monitoring data: status, statistics, configuration

**MIB Variables** (example):
- System info: firmware version, uptime
- Radio status: frequency, modulation, TX power
- Network stats: packet counts, error rates
- TDMA info: slot allocation, timing advance

---

#### 7. Telnet Task (Priority 2) — `task_telnet.c`

**Purpose**: Remote CLI via TCP port 23.

**Stack Size**: 160 words (640 bytes)

**Responsibilities**:
- Accept TCP connections on W5500 socket 1
- Process CLI commands using shared `cli_commands.c` library
- Send responses back to client
- Handle disconnect gracefully

**Command Library**: Shares code with Serial CLI (`cli_commands.c/h`)

---

#### 8. Serial CLI Task (Priority 1) — `task_serial_cli.c`

**Purpose**: Local CLI via UART2 (921600 baud).

**Stack Size**: 512 words (2048 bytes)

**Responsibilities**:
- Read commands from UART2 (PA2/PA15)
- Process CLI commands using shared `cli_commands.c` library
- Echo characters and send responses
- Provide identical command set to Telnet

**Shared Command Library** (`cli_commands.c`):
```c
CLI_Status CLI_ProcessCommand(const char *cmd_line, 
                              void (*output_fn)(const char *str));
```

**Available Commands**:
- `help`, `version`, `status`, `who`
- `show config`, `show tasks`, `show memory`, `show dhcp`
- `radio on/off`, `save`, `reboot`, `reset_to_default`
- `set <param> <value>` (network_id, frequency, modulation, is_master, callsign)

---

#### 9. Monitor Task (Priority 1) — `task_monitor.c`

**Purpose**: System health monitoring and maintenance.

**Stack Size**: 128 words (512 bytes)

**Responsibilities**:
- (Temperature recalibration moved to the TDMA task and radio core, see [Temperature Recalibration](#temperature-recalibration).)
- **Stack Usage Monitoring**:
  - Check stack high-water marks for all tasks
  - Log warnings if any task approaches stack overflow
- **Statistics Collection**:
  - Track check count, recalibration count
  - Monitor minimum stack free for each task

**Key Function**:
```c
void SI4463_CheckTemperatureCalibration(SI4463_Handle *hsi4463);
// Returns: Triggers recalibration if temp drift > SI4463_TEMP_RECAL_THRESHOLD (10°C)
```

---

## Data Flow

### TX Path: Ethernet → Radio

```
W5500 Ethernet Controller
    ↓
task_ethernet.c (RX polling)
    ↓
RouteIPv4ToRadio() - Identifies radio-destined packets
    ↓
Segmentation (252 bytes per segment)
    • Generate segmenter byte: pkt_counter[4] | last_flag[1] | seg_counter[3]
    • Add protocol byte 0x02 (IPv4)
    ↓
Radio_SegmentAndPush() - FEC_Encode() (4,3) per segment, frame header [timer][len][TDMA]
    ↓
Radio_TxFifoWrite() - TX frame FIFO (SRAM2 ring, block accounting, admission control)
    ↓
TDMA slot: TIM2 CC1/CC2/CC3 → prepa_TX_1/2 → decide_new_TX_or_not() (radio_core.c, ISR)
    ↓
tx_new_frame() / hw_tx_it() - stream into Si4463 TX FIFO, START_TX
    ↓
Radio RF Output → Over the air
```

**Segmentation Details**:
- **Max Segment Size**: 252 bytes (payload) + 1 byte (segmenter) + 1 byte (protocol) = 254 bytes
- **Segmenter Byte**: `[pkt_counter:4] [last_flag:1] [reserved:1] [seg_counter:3]`
  - `pkt_counter`: Packet ID (0-15), wraps around
  - `last_flag`: Set on final segment of packet
  - `seg_counter`: Segment index within packet (0-7)
- **FEC Encoding**: 3 data blocks + 1 XOR parity block + 4 CRC bytes
- **Total Frame Size**: ~340 bytes after FEC encoding

---

### RX Path: Radio → IPv4

```
Radio RF Input → SI4463 RX FIFO
    ↓
SI4463 Interrupt (PA3, EXTI3)
    ↓
rx_it() (radio_core.c, ISR) - stream into RX FIFO, task notification on frame end
    ↓
task_radio_combined.c (RX processing, radio_RX_FIFO_dequeue)
    ↓
FEC_Decode() - Validate and decode
    • Check CRC, correct errors
    • Calculate BER (Bit Error Rate)
    ↓
Extract protocol byte and client ID
    ↓
Client ID Filtering
    • Master: Accept uplink from registered clients + discovery (0x7E)
    • Client: Accept downlink to my_radio_client_ID or broadcast (0x7F)
    ↓
Protocol Switch:
    ├─ 0x02 (IPv4) → Segment Reassembly
    │       ↓
    │   Parse segmenter byte
    │   Continuity check (seg_counter == prev + 1)
    │   PktStore_Write() segment into the LID's slot (offset 14 + received)
    │   If last_flag set:
    │       ↓
    │   ForwardIPv4Packet() → {slot, lid, len} on xEthernetTxQueue
    │       ↓
    │   task_ethernet.c: PktStore_Read() into rx_buffer, free slot,
    │   IPv4_from_radio() → Eth_SendRawFrame()
    │       ↓
    │   Ethernet Output
    │
    ├─ 0x1E (Signaling) → Signaling_ProcessRxFrame()
    │
    ├─ 0x1F (TDMA Allocation) → TDMA_ProcessAllocation() (client mode)
    │
    └─ 0x00 (Null) → No-op (keep-alive)
```

**Reassembly Details**:
- **Per-Client Slots**: each LID reassembles into its own packet store slot (1600 bytes), taken from the pool on the first segment and handed to the Ethernet task on the last one
- **Continuity Checking**: 
  - `seg_counter` must increment by 1 for each segment
  - `pkt_counter` must match across all segments of same packet
  - Mismatch triggers buffer reset and error counter increment
- **Stale Slots**: a slot that gets no segment for 2 s goes back to the pool; no heap allocation on the data path
- **Drops (counted, `show buffers`)**: no free slot, descriptor queue full, external SRAM I/O error
- **Buffer Offset**: IPv4 data stored at offset +14 to reserve space for Ethernet header

---

## Protocol Stack

### Layer 1: Physical (SI4463 Radio)

**Modulation**: GMSK (Gaussian Minimum Shift Keying)  
**Frequency Range**: 420-450 MHz (70cm) or 144-148 MHz (2m)  
**Data Rates**: Variable (typically 100-200 kbps)  
**TX Power**: Configurable up to 100 mW (20 dBm)

**Driver**: `Application/Radio/radio_core.c`

**Key Functions**:
```c
SI4463_Status SI4463_Init(SI4463_Handle *hsi4463);
SI4463_Status SI4463_SetFrequency(SI4463_Handle *hsi4463, uint32_t freq_hz);
SI4463_Status SI4463_PrepareTX(SI4463_Handle *hsi4463);
SI4463_Status SI4463_PrepareRX(SI4463_Handle *hsi4463);
SI4463_Status SI4463_ReadRxFifo(SI4463_Handle *hsi4463, uint8_t *buffer, uint16_t *length);
SI4463_Status SI4463_WriteTxFifo(SI4463_Handle *hsi4463, const uint8_t *data, uint16_t length);
void SI4463_CheckTemperatureCalibration(SI4463_Handle *hsi4463);
```

---

### Layer 2: Data Link (FEC + TDMA)

#### FEC (Forward Error Correction)

**Algorithm**: (4,3) block code with XOR parity  
**Implementation**: `Application/Common/fec_codec.c`

**Encoding**:
```
Input: 3 data blocks (252 bytes each)
Output: 3 data blocks + 1 parity block (XOR of all data) + 4 CRC bytes
Total: 4 blocks × 64 bytes/block + 4 CRC = 260 bytes encoded
```

**Decoding**:
```c
int FEC_Decode(uint8_t *data_out, int size_in, uint32_t *micro_BER);
// Returns: Decoded size (0 on error)
// micro_BER: Bit error rate × 10^6 for monitoring
```

**Error Correction**: Single block errors correctable using parity

---

#### TDMA (Time Division Multiple Access)

**Frame Structure**:
```
Frame Duration: 100 ms
├── Slot 0:   Master broadcast (allocation frame or signaling)
├── Slot 1:   Client 1 uplink (if allocated)
├── Slot 2:   Client 2 uplink (if allocated)
├── ...
├── Slot 13:  Client 13 uplink (if allocated)
└── Slot 14:  Master downlink / null frame

Slot Duration: 6.84 ms (100 ms / 14.63 theoretical slots ≈ 14 usable)
```

**Allocation Frame** (Protocol 0x1F):
```
Byte 0:       Frame counter (0-255, wraps)
Byte 1-N:     Client allocation entries
Each entry:   [client_addr:1] [slot_number:1] [TA_correction:2]
```

**Timing Advance (TA)**:
- Measured by master based on received packet timestamps
- Correction sent to clients in allocation frame
- Compensates for propagation delay and clock drift
- Resolution: ~1 µs (using TIM2 microsecond counter)

---

### Layer 3: Network (IPv4 Routing)

**Protocol Byte**: Identifies packet type in radio frames
- `0x00`: Null (keep-alive, no payload)
- `0x02`: IPv4 data packet
- `0x1E`: Signaling (registration, keep-alive, disconnect)
- `0x1F`: TDMA allocation frame (master → clients)

**Client ID Byte**: Identifies sender/receiver
- `0x00-0x06`: Client addresses (master assigns; up to 7 clients, `RADIO_ADDR_TABLE_SIZE`). Seven is also the TDMA allocator's limit: slow clients share two 4-phase multi-frame slots, and the discovery slot uses the 8th position
- `0x7E`: Discovery (unregistered client seeking master)
- `0x7F`: Broadcast (master → all clients)

**Routing Logic**:

**Master Mode**:
- RX: Accept uplink from registered clients + discovery (0x7E)
- TX: Send downlink to specific client or broadcast (0x7F)
- IPv4 forwarding: Route Ethernet packets to radio based on ARP table

**Client Mode**:
- RX: Accept downlink to my_radio_client_ID or broadcast (0x7F)
- TX: Send uplink with my_radio_client_ID as source
- IPv4 forwarding: Route all Ethernet traffic to master (default gateway)

---

### Layer 4: Transport (DHCP, ARP, Telnet)

#### DHCP Server

**Implementation**: `Application/Services/dhcp_server.c`

**IP Pool Configuration**:
```c
#define DHCP_POOL_START  192.168.10.100  // First assignable IP
#define DHCP_POOL_END    192.168.10.199  // Last assignable IP
#define DHCP_LEASE_TIME  86400           // 24 hours in seconds
```

**Lease Table**:
```c
typedef struct {
    uint8_t client_addr;        // Radio client ID
    uint32_t ip_address;        // Assigned IPv4 address
    uint32_t lease_expiry;      // Expiry timestamp (FreeRTOS ticks)
    uint8_t state;              // OFFERED, LEASED, EXPIRED
} DHCP_Lease;
```

---

#### ARP Proxy

**Implementation**: `Application/Services/arp_proxy.c`

**Purpose**: Transparently bridge Ethernet ARP with radio clients

**ARP Table**:
```c
typedef struct {
    uint32_t ip_address;        // IPv4 address
    uint8_t mac_address[6];     // Ethernet MAC (for Ethernet side)
    uint8_t radio_client_addr;  // Radio client ID (for radio side)
    uint32_t last_seen;         // Age-out timestamp
} ARP_Entry;
```

**Operations**:
- **ARP Request** from Ethernet for radio client IP:
  - Proxy responds with own MAC address
  - Routes subsequent packets to radio
- **ARP Reply** from Ethernet:
  - Learn mapping in ARP table
  - Forward to radio if needed

---

## Memory Architecture

### Heap Management

**Allocator**: FreeRTOS heap_4.c (first-fit with coalescing)  
**Heap Size**: 29,696 bytes (29 KB)  
**Configuration**: `FreeRTOSConfig.h` → `configTOTAL_HEAP_SIZE`

**Heap usage** (estimate from the source; check `show memory` on the unit):
```
Allocated at boot, never freed:
├── 11 task stacks (table below)                      12,224 bytes
├── 11 TCBs (~424 bytes each, newlib reent + stats)  ~4,840 bytes
├── xEthernetTxQueue: 8 x PktDesc_t (4 bytes)          ~120 bytes
├── Signaling RX queue: 3 x 368 bytes                ~1,190 bytes
├── Ethernet task rx_buffer                           1,608 bytes
├── Mutexes + event group                              ~390 bytes
└── Packet store, internal fallback only: 3 x 1600    4,808 bytes

Free after boot: ~9.3 KB with external SRAM, ~4.5 KB without it
```

There is no allocation on the packet data path: radio → LAN packets wait in the packet store.

### Packet Store (`Application/Memory/pkt_store.c`)

Radio → LAN packets wait in fixed-size slots instead of internal RAM. Only small descriptors are kept internally.

| | External backend | Internal fallback |
|---|---|---|
| When | 23LC1024 present and the boot pattern test of 0x00000-0x10FFF passes | chip absent, or init/test failed |
| Slots | 32 x 1600 B (2 KB stride from 0x01000) | 3 x 1600 B, allocated once from the heap at boot |
| Internal RAM | 32-bit free bitmap | 4,808 bytes of heap |

- **Ownership**: a slot has one owner at a time. Radio task: free → filling. Descriptor on `xEthernetTxQueue` → Ethernet task, which frees it (or keeps it while an ARP reply is pending).
- **API**: `PktStore_Alloc/Free` (critical section around the bitmap), `PktStore_Write/Read(slot, offset, buf, len)`. Task context only: the external backend takes `xSPI3Mutex`.
- **SPI3 sharing**: the SRAM and the W5500 share SPI3. Both drivers release the mutex at least every 512 bytes, so the radio task (priority 7) waits at most ~0.5 ms. Priority inheritance boosts the holder.
- **Boot**: `PktStore_Init()` runs after `ExtSRAM_Init/Test` in `main.c` and sets `is_SRAM_ext` to the backend actually used. The boot log says which one.
- **Diagnostics**: `show buffers` prints the backend, free/lowest-free slots, queue fill, drop counters (no slot / queue full / I/O error), the slowest SRAM access, the LIDs being reassembled and the ARP-held slot.

### Stack Sizing

Task stacks come from the FreeRTOS heap (word-sized, 4 bytes/word). Check the high-water marks with `show tasks`.

| Task       | Stack Words | Stack Bytes |
|------------|-------------|-------------|
| Radio      | 320         | 1280        |
| TDMA       | 320         | 1280        |
| Signaling  | 320         | 1280        |
| Ethernet   | 224         | 896         |
| DHCP/ARP   | 144         | 576         |
| SNMP       | 160         | 640         |
| Telnet     | 352         | 1408        |
| HTTP       | 352         | 1408        |
| SerialCLI  | 384         | 1536        |
| Watchdog   | 256         | 1024        |
| Monitor    | 224         | 896         |

**Total**: 12,224 bytes from the heap. The idle (128 words) and timer service (256 words) task stacks are static.

**Stack Overflow Detection**: FreeRTOS stack overflow checking enabled (`configCHECK_FOR_STACK_OVERFLOW 2`)

---

### External SRAM Usage

**Chip**: Microchip 23LC1024 (128 KB SPI SRAM)  
**Interface**: SPI3 (shared with W5500)  
**Mode**: Sequential read/write for efficiency

**Allocations**:
```c
// Defined in ext_sram_driver.c
#define EXT_SRAM_RX_FIFO_SIZE    2048   // Radio RX circular buffer
#define EXT_SRAM_PACKET_BUF_SIZE 1600   // Ethernet packet staging

// Memory map:
// 0x0000-0x07FF: RX FIFO (2 KB)
// 0x0800-0x0E3F: Packet buffer #1 (1600 bytes)
// 0x0E40-0x147F: Packet buffer #2 (1600 bytes)
// ...
// 0x1F000-0x1FFFF: Reserved for future use
```

**Boot-Time Validation**:
```c
SRAM_Status SRAM_Init(void);
// Performs read/write test pattern
// Returns: SRAM_OK or SRAM_ERROR
// On error: Firmware halts with error message on serial console
```

---

## Inter-Task Communication

### Queues

**Purpose**: Thread-safe message passing between tasks

**Defined Queues** (`app_common.h`):

```c
// (no radio queues since v1.9.0: RX FIFO and TX frame FIFO are SPSC ring buffers in radio_core.c / app_common.c)
extern QueueHandle_t xEthernetRxQueue;    // W5500 → Ethernet (not used in v1.7)
extern QueueHandle_t xEthernetTxQueue;    // Radio → Ethernet (reassembled)
```

**Queue Depths**:
- `xEthernetTxQueue`: 2 items (Ethernet TX packets, 1600 bytes each)

**Item Structures**:
```c
// Radio TX Queue Item
typedef struct {
    uint8_t client_addr;
    uint8_t protocol;
    uint16_t length;
    uint8_t data[384];  // Max segment size
} RadioPacket_t;

// Ethernet TX Queue Item
typedef struct {
    uint8_t socket;
    uint16_t length;
    uint8_t data[1600];  // Full Ethernet MTU
} EthernetPacket_t;
```

---

### Mutexes

**Purpose**: Protect shared resources from concurrent access

**Defined Mutexes** (`app_common.h`):

```c
extern SemaphoreHandle_t xSPI1Mutex;   // SI4463 radio SPI bus
extern SemaphoreHandle_t xSPI3Mutex;   // W5500 + SRAM shared SPI bus
extern SemaphoreHandle_t xConfigMutex; // Configuration flash access
```

**Usage Pattern**:
```c
if (xSemaphoreTake(xSPI3Mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
    // Critical section: SPI3 operations
    W5500_ReadPacket(...);
    xSemaphoreGive(xSPI3Mutex);
} else {
    // Timeout: log error
}
```

**Critical Timing**: SPI3 mutex contention between W5500 (high-frequency polling) and SRAM (RX FIFO access) can cause delays. Minimize SPI3 critical section duration.

---

## Driver Architecture

### SI4463 Radio Core

**Files**: `Application/Radio/radio_core.c/.h`, `Application/Radio/SI4463_config/*.h` (WDS register tables,
one per modulation 20/11/21/12/22/13/23/14/24 — the 2 m tables are present but not wired into the build)

**Initialization Sequence** (`Radio_ConfigureAll()`, run by the TDMA housekeeping task after the scheduler starts):
1. SDN 0 → 1 → 0 with 10 / 500 / 200 ms waits
2. Send the per-modulation register table, then the specific properties: GLOBAL_CONFIG (guaranteed
   sequencer, FIFO 129), max field-2 size 345, TX/RX FIFO thresholds 90, **sync word from the radio network ID**, PA power
3. Compute and program TX/RX frequency + VCO hop commands (`Radio_ComputeFreqParams()`), FDD trigger pin mode
4. `Radio_On()` → TX_to_RX transition (clients) or the first `prepa_TX_1` (TDMA master)

**State** (`si_state`): 0 = inhibited, 1 = RX (EXTI3 handled by `rx_it`), 2 = TX (handled by `hw_tx_it`).

**Interrupt Handling**:
- `Radio_HwInterrupt()` (EXTI3) dispatches on `si_state`; loops until nIRQ is high again (bounded)
- `Radio_TimerIRQ()` (TIM2 CC1..CC4) runs the TDMA timers; CC arming is race-free (forced event if the deadline already passed)

### W5500 Ethernet Driver

**File**: `Application/Ethernet/w5500_driver.c`

**Socket Configuration**:

| Socket | Protocol | Port | Purpose                          | RX / TX buffer |
|--------|----------|------|----------------------------------|----------------|
| 0      | MACRAW   | -    | LAN bridge (ARP, IPv4)           | 8 / 4 KB       |
| 1      | TCP      | 23   | Telnet console                   | 2 / 2 KB       |
| 2      | -        | -    | unused (RTP in the original)     | 0 / 0          |
| 3      | UDP      | 67   | DHCP server                      | 2 / 2 KB       |
| 4      | UDP      | 6718 | FDD up -> `master_down_IP`:6716  | 0 / 2 KB       |
| 5      | UDP      | 161  | SNMP agent                       | 2 / 2 KB       |
| 6, 7   | -        | -    | unused                           | 0 / 0          |

All buffer sizes are written before any socket is opened (`W5500_ConfigureAppSockets`); the chip packs them in socket order into 16 KB RX + 16 KB TX. MAC/IP/netmask/gateway are written first by `DHCPARPTask_ApplyNetworkConfig()` when the Ethernet task starts. The gateway register holds the default route only on a master with `telnet_routed` on (otherwise 0), as in the original. A change of an already programmed IP/netmask bounces the PHY for 2 s; the PHY runs auto-negotiation (the original forced 10 Mb full duplex).

**Polling Loop** (in Ethernet Task):
```c
while (1) {
    for (int socket = 0; socket < 8; socket++) {
        uint16_t rx_size = W5500_GetRxSize(socket);
        if (rx_size > 0) {
            W5500_ReadPacket(socket, buffer, rx_size);
            // Route to appropriate handler
        }
    }
    vTaskDelay(pdMS_TO_TICKS(5));  // 5 ms polling interval
}
```

**SPI Protocol**: W5500 uses frame-based SPI with control byte encoding socket/register.

---

### External SRAM Driver

**File**: `Application/Memory/ext_sram_driver.c`

**Initialization**:
```c
SRAM_Status SRAM_Init(void) {
    SRAM_WriteByte(0x0000, 0xAA);
    uint8_t test = SRAM_ReadByte(0x0000);
    if (test == 0xAA) {
        SRAM_WriteByte(0x0000, 0x55);
        test = SRAM_ReadByte(0x0000);
        if (test == 0x55) return SRAM_OK;
    }
    return SRAM_ERROR;  // Test failed
}
```

**Sequential Mode**: Efficient for bulk transfers (RX FIFO circular buffer)

**Functions**:
```c
SRAM_Status SRAM_Read(uint32_t address, uint8_t *buffer, uint16_t length);
SRAM_Status SRAM_Write(uint32_t address, const uint8_t *buffer, uint16_t length);
```

---

## Error Handling & Monitoring

### Watchdog (Planned)

**Purpose**: Reset system if any task hangs or deadlocks

**Implementation Status**: ⚠️ Not yet implemented in v1.7

**Planned Design**:
- Independent watchdog (IWDG) with ~10 second timeout
- Each task kicks watchdog via shared flag
- Monitor task verifies all flags set before kick
- Missing flag → log error, allow reset

---

### Stack Overflow Detection

**Mechanism**: FreeRTOS stack overflow hook (`configCHECK_FOR_STACK_OVERFLOW 2`)

**Hook Function** (`main.c`):
```c
void vApplicationStackOverflowHook(TaskHandle_t xTask, char *pcTaskName) {
    printf("STACK OVERFLOW in task: %s\n", pcTaskName);
    // System halt (LED blink pattern, serial output)
    while (1);
}
```

**Prevention**: Monitor task checks `uxTaskGetStackHighWaterMark()` for each task

---

### Temperature Recalibration

**Purpose**: Keep the Si4463 synthesizer calibrated over temperature (port of `SI4463_periodic_temperature_check` / `_check_2`).

**Implementation** (v1.11.2, `radio_core.c`): the TDMA housekeeping task calls `Radio_PeriodicTemperatureCheck()` every 30 s.
- Normal operation: it sets `G_need_temperature_check`; `tx_to_rx_transition()` (ISR domain) reads the temperature at the end of the next TX burst, when the chip is idle, as the original did. SPI is never used while a frame may be arriving.
- FDD-up master (never transmits): `prepa_TX_1` is scheduled in 500 ms to simulate a TX->RX transition, which also re-tunes and re-arms the receiver.
- Radio off, idle master (no frame for `CONF_radio_timeout` + 1 s), or a request no burst consumed in the last period: read directly (under `Radio_Lock()` if the radio is on).
- Drift > 14 degC: the task recalibrates (radio off -> `Radio_ConfigureAll()` -> restart). If that fails, the unit resets (`NVIC_SystemReset`), as in the original.

### FEC Error Tracking

**Metric**: Bit Error Rate (BER)

**Calculation** (in `FEC_Decode()`):
```c
uint32_t errors_corrected = /* count of corrected bit errors */;
uint32_t total_bits = size_in * 8;
*micro_BER = (errors_corrected * 1000000) / total_bits;
// micro_BER: Errors per million bits
```

**Monitoring**: Radio task logs BER for diagnostics

---

## Build System

### Toolchain

- **Compiler**: arm-none-eabi-gcc 13.2.1
- **Linker**: arm-none-eabi-ld (via gcc)
- **Build**: GNU Make
- **Debug**: arm-none-eabi-gdb + OpenOCD

### Makefile Targets

```bash
make          # Build firmware
make clean    # Clean build artifacts
make flash    # Flash to target (requires st-flash)
make size     # Display memory usage
```

### Compiler Flags

```makefile
CFLAGS = -mcpu=cortex-m4 -mthumb -mfpu=fpv4-sp-d16 -mfloat-abi=hard
CFLAGS += -Og -g3 -Wall -Wextra
CFLAGS += --specs=nano.specs -ffunction-sections -fdata-sections

LDFLAGS = -T STM32L432KC.ld --specs=nano.specs 
LDFLAGS += -Wl,--gc-sections -Wl,-Map=build/NPR70_FreeRTOS.map
```

**Optimization**: `-Og` (debug with optimization) balances debuggability with code size

---

## Configuration

### FreeRTOS Configuration

**File**: `Core/Inc/FreeRTOSConfig.h`

**Key Settings**:
```c
#define configUSE_PREEMPTION              1      // Preemptive scheduling
#define configCPU_CLOCK_HZ                80000000  // 80 MHz
#define configTICK_RATE_HZ                1000   // 1 ms tick
#define configTOTAL_HEAP_SIZE             (29 * 1024)  // 29 KB heap
#define configMINIMAL_STACK_SIZE          128    // 128 words (512 bytes)
#define configMAX_PRIORITIES              8      // Priority 0-7
#define configCHECK_FOR_STACK_OVERFLOW    2      // Enable overflow detection
```

---

### Radio Configuration

**File**: `Application/Radio/SI4463_config/SI4463_config_XX.h`

### Robustness features (v1.11.0)

- **Watchdog**: IWDG (~4 s, LSI). The watchdog task (1 s period) feeds it only if `Watchdog_CheckTasks()` is OK: Radio, TDMA and Ethernet call `Watchdog_TaskCheckin()` from their main loops (2 s limit, a task is judged only after its first check-in so the Si4463 bring-up cannot trip it). On a stall the feed stops and the unit resets after at most 4 s.
- **Clock**: 80 MHz from MSI+PLL; LSE + MSI PLL mode trims the MSI to the 32.768 kHz crystal (`g_msi_pll_locked`, reported in the boot banner). TIM2 (1 MHz radio timebase) inherits that accuracy.
- **Serial CLI**: USART2 RX via `HAL_UART_Receive_IT` into a 256-byte ring (IRQ priority 6), the CLI task waits on a task notification.
- **SNMP/DHCP**: `W5500_ReadUDP()` consumes whole datagrams; SNMP parser validates every TLV against the received length; DHCP polled every 100 ms.
- **FDD up master**: `Eth_FddUpSendRaw()` sends each raw frame from socket 4 to `CONF_master_down_IP`.
- **v1.11.2**: Si4463 bring-up retries 3 times, then reboots after 5 s unless the serial console saw input. Client bursts whose slot time already passed are skipped (`radio diag`: late slots skipped). The radio->LAN ARP hold buffer expires after 1 s.

### Persistent configuration (v1.10.0)

- Stored in flash pages 126 (main) and 127 (backup): 268-byte `FlashConfig_t` with magic/version/CRC32. The linker script ends the application region at `0x0803F000` and reserves both pages.
- `CONFIG_VERSION` 2 adds `is_master`, `mac_ls_bytes`, `telnet_last_active`, `transmission_method` (carved out of the old `reserved` area, so v1 images still verify; they are migrated and re-saved on first boot).
- **MAC**: `4E:46:50:52:xx:xx`; the last two bytes are derived once from the chip's unique ID and persisted, so units never share a MAC.
- Boot sequence: load → validate (modulation, frequency, network ID) → radio state OFF → client state 1 / ID `0x7E`, or master state 2 → the housekeeping task configures the Si4463 and switches it on if `radio_on_at_start`.
- `save`: refused without a callsign; the radio is stopped around the flash erase/program (~50 ms, instruction fetch stalls) and restarted afterwards.

**Default Settings**:
```c
#define DEFAULT_FREQUENCY_HZ      437000000  // 437.000 MHz
#define DEFAULT_NETWORK_ID        0          // Network ID 0-15
#define DEFAULT_MODULATION        22         // Modulation index
#define DEFAULT_TX_POWER          20         // 20 dBm (100 mW)
```

---

## Future Enhancements

1. **Power Management**: Sleep modes for battery operation
2. **Firmware Update**: Bootloader for OTA updates
3. **Extended Diagnostics**: Ring buffer logging, statistics collection
4. **Performance Tuning**: Throughput optimization, latency reduction
5. **Watchdog**: Independent watchdog implementation for reliability

---

## References

- **FreeRTOS Documentation**: https://www.freertos.org/
- **STM32L4 Reference Manual**: RM0394 (STMicroelectronics)
- **SI4463 Datasheet**: Silicon Labs
- **W5500 Datasheet**: WIZnet
- **Original NPR-70 Project**: https://hackaday.io/project/164092-npr-new-packet-radio

---

**Document Version**: 1.1  
**Last Updated**: December 22, 2026  
**Author**: OH3HZB (FreeRTOS port architecture)
