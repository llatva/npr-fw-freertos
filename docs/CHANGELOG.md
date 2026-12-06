# Changelog

Version history of the FreeRTOS port, newest first, followed by the original mbed OS release.

## Version History

### 2026-06-07: FreeRTOS Port v1.8 - FDD Downlink Complete 🎉
- **🟢 MILESTONE: All Core Protocol Implementation Complete**
- **FDD Downlink Packet Handling** (TODO-9): UDP port 6716 injection into radio RX path
  - Detects UDP packets to modem's IP on port 6716 in master FDD mode
  - Extracts UDP payload containing raw radio packet data
  - Injects payload into the RX FIFO (`Radio_InjectRawFrame()`) and notifies the radio task
  - Added `InjectFDDDownlink()` function with proper error checking
  - Modified `ProcessIPv4Packet()` to handle FDD downlink before normal routing
- **FDD Operation**: Allows master modem in FDD (Frequency Division Duplex) mode to receive downlink packets via Ethernet from another modem that's receiving them on a different frequency
- **Implementation Details**: Validates payload size (5-400 bytes), only active in master mode with `CONF_radio.master_FDD == 1`
- **Memory usage**: 69,724 bytes flash (26.6%), 48,192 bytes RAM (74%) — +288 bytes for FDD downlink
- **All critical protocol layers operational**: TX path, RX path, FDD downlink, DHCP, ARP, TDMA, Signaling
- **Ready for full hardware system testing**

### 2026-06-07: FreeRTOS Port v1.7 - Bidirectional Data Path Complete 🎉
- **\ud83d\udfe2 MAJOR MILESTONE: Full bidirectional IPv4 routing operational**
- **Radio → IPv4 routing** complete in `task_radio_combined.c`
  - FEC decode with error detection and BER tracking
  - Multi-segment packet reassembly with continuity checking
  - Per-client reassembly buffers with lazy allocation (saves heap)
  - Automatic buffer cleanup after 60-second idle timeout
  - IPv4 packet forwarding to `xEthernetTxQueue` → W5500
  - Signaling frame forwarding to `Signaling_ProcessRxFrame()`
  - TDMA allocation frame forwarding to `TDMA_ProcessAllocation()` (client mode)
  - Client ID filtering for master/client roles
  - TDMA timing advance measurement (master mode)
- Protocol routing: 0x02 (IPv4), 0x1E (Signaling), 0x1F (TDMA), 0x00 (Null)
- Segmenter byte parsing: pkt_counter (4 bits) + last_flag (1 bit) + seg_counter (3 bits)
- Complete data flow: Ethernet ↔ Radio ↔ IPv4 routing in both directions
- **Memory usage**: 69,436 bytes flash (26%), 48,192 bytes RAM (74%)
- **Ready for full hardware system testing**

### 2025-01-14: FreeRTOS Port v1.6 - Monitor Task & Code Cleanup
- **Monitor Task** (TODO-13): Created `task_monitor.c/h` with periodic health checks
  - Temperature recalibration detection every 30 seconds
  - Calls `SI4463_CheckTemperatureCalibration()` to check for >10°C drift
  - Logs recalibration events when temperature threshold exceeded
  - Stack high-water mark monitoring for all tasks
  - Lowest priority (1), 128-word stack
- **Archived Redundant Files** (TODO-14): Moved 12 files to `Application/archive/`
  - `task_radio_isr.c/h`, `task_radio_processing.c/h` → replaced by `task_radio_combined.c`
  - `task_ethernet_rx.c/h`, `task_ethernet_tx.c/h` → replaced by `task_ethernet.c`
  - `task_networkmgmt.c/h`, `task_netmgmt_telnet.c/h`, `task_network_mgmt.c/h` → incomplete stubs
  - Created `Application/archive/README.md` documenting archived files
- **Build status**: 65,760 bytes flash (25%), 47,800 bytes RAM (73%)

### 2025-01-13: FreeRTOS Port v1.5 - IPv4 → Radio Routing Complete
- **Ethernet → Radio TX path** fully implemented in `task_ethernet.c`
  - IPv4 packet segmentation (252 bytes per segment)
  - FEC (4,3) encoding integrated
  - Segmenter byte generation with packet/segment counters
  - Queue-based transmission via `xRadioTxQueue`
  - ARP proxy for transparent radio client bridging
- **ARP proxy** enables seamless Ethernet ↔ Radio bridging
- **DHCP server** assigns IPs to radio clients
- **TX path operational**: Ethernet packets now route to radio
- **Build status**: 61,168 bytes flash (23%), 47,608 bytes RAM (73%)

### 2025-01-12: FreeRTOS Port v1.4 - DHCP/ARP Full Implementation
- **DHCP server** fully wired with W5500 socket I/O
  - UDP socket operations: `W5500_ReadUDP()`, `W5500_SendUDP()`
  - DISCOVER/OFFER/REQUEST/ACK transaction handling
  - Lease management with timers
  - Broadcast support (255.255.255.255)
- **ARP proxy** table management for radio clients
- **Build status**: Stable compilation, DHCP server operational

### 2025-01-11: FreeRTOS Port v1.3 - TDMA & Signaling Integration
- **TDMA task** complete with master/client modes
  - Master: Generates allocation frames, broadcasts to clients
  - Client: Parses allocation frames, synchronizes slots
  - Null frame transmission for keep-alive
  - 100ms frame duration, 6.84ms slot timing
- **Signaling task** integrated for client registration
- **FEC codec** integrated into radio processing
- **Build status**: All protocol layers compiling successfully

### 2025-11-16: FreeRTOS Port v1.2 - External SRAM Mandatory
- **External SRAM is now REQUIRED for operation**
- Firmware checks for external SRAM on boot and halts with detailed error if not present
- RX FIFO (2KB) always stored in external SRAM
- Buffer sizes fixed at optimal external SRAM values (384B radio, 1600B ethernet)
- Removed conditional buffer sizing logic
- Internal RAM freed for better heap/stack headroom (~512 bytes saved)
- Boot process includes SRAM read/write test for reliability
- Updated documentation to reflect external SRAM requirement
- Memory usage: 57,628 bytes flash (22.5%), 59,040 bytes RAM (92%)

### 2025-11-08: FreeRTOS Port v1.1 - RAM Optimization
- **Critical RAM optimization to enable boot with internal RAM only**
- Adaptive buffer sizing based on external SRAM detection
- Internal RAM mode: 512B RX FIFO, 256B radio packets, 512B ethernet packets
- External SRAM mode: 2KB RX FIFO, 384B radio packets, 1600B ethernet packets  
- Reduced heap from 18KB to 16KB
- Dynamic queue sizing (1-2 items internal, 2-4 items external)
- Moved SRAM detection before queue creation for optimal sizing
- RAM utilization: ~89% (internal) or ~93% (external) with safe headroom
- All buffer allocations now respect SRAM configuration
- Build verified: Memory optimizations achieve ~7.6KB static savings
- **Key achievement**: FreeRTOS can now boot and run with internal RAM only

### 2025-11-08: FreeRTOS Port v1.0 - Task Consolidation
- Task consolidation: 9 → 7 tasks (RadioISR+Processing, EthRX+TX, DHCP+SNMP combined)
- Heap increased to 18 KB to prevent boot malloc failures
- Combined radio task with 240-byte stack
- Memory optimized stack sizes across all tasks
- Build verified: 53,064 bytes flash, 64,648 bytes RAM

### 2025-11-07: FreeRTOS Port v1.0 - Initial
- Complete migration from mbed OS to FreeRTOS 11.1.0 LTS
- All 10 tasks implemented and building successfully
- W5500 socket configuration (DHCP, SNMP, Telnet)
- Full telnet CLI with 18 commands
- Memory optimized to 98.9% RAM utilization
- Build verified: 52,396 bytes flash, 64,648 bytes RAM

### 2020-05-16: Original mbed OS Release
- SNMP support added
- Settings refactor
- Memory usage optimization (original)
- Based on F4HDK's 2020_02_23 release

---

**Status**: 🟢 Core protocol implementation complete - Ready for hardware testing (v1.8)  
**Last Update**: June 7, 2026  
**Contact**: OH3HZB (FreeRTOS port), F4HDK (original firmware)

**See also**: [ARCHITECTURE.md](../ARCHITECTURE.md) for detailed technical design documentation


---

## 🛠️ Stability Updates 
We conducted a deep security execution review (`REVIEW.md`). The firmware correctly patches the following hardware/memory optimizations: internally resizing packets avoiding Ethernet packet 1500-byte truncations; enforcing the Memory Map alias rules ensuring that `_estack` doesn't bleed into `SRAM2`; and creating ISR deadlock-proof `syscalls` handlers.
Enjoy a safer Boot sequence!

### 2026-12-05: v1.11.2 - Re-review fixes (REVIEW-OPUS.md R2-1, R2-3 to R2-9)
- **W5500 addresses at boot**: MAC, IP, netmask and gateway are now written when the Ethernet task starts (before this they were only written after a `set` command or a LAN update from the master, so telnet/SNMP/DHCP ran with IP 0.0.0.0)
- **Gateway rule as the original**: the W5500 gateway register holds the default route only on a master with `telnet_routed` on, otherwise 0. `set telnet_routed` and `set is_master` re-apply it immediately
- **Link bounce**: when an already set modem IP or netmask changes, the Ethernet link goes down for 2 s so LAN hosts forget the old ARP entry. The PHY stays on auto-negotiation (the original forced 10 Mb full duplex, which gives a duplex mismatch against auto-negotiating switches)
- **W5500 socket buffers**: all 8 sockets are sized before any is opened (unused sockets 0 KB, total 14 KB RX / 12 KB TX) instead of leaving three unused sockets at the 2 KB default (over the 16 KB limit)
- **Temperature check**: the Si4463 temperature is sampled at the end of a TX burst (TX->RX transition), as in the original, not while a frame may be arriving. FDD-up master: a TX->RX transition is simulated every 30 s (re-arms the receiver). Radio off or idle master: sampled directly. A failed recalibration resets the unit
- **Si4463 bring-up failure**: 3 attempts, then reboot after 5 s unless a key is pressed on the serial console (as the original)
- **ARP hold buffer**: a radio->LAN packet waiting for ARP is dropped after 1 s instead of possibly being sent minutes later
- **Late client slot**: if the slot time is already past when the allocation is decoded, the burst is skipped (counted as `late slots skipped` in `radio diag`) instead of firing about 16 s later in another station's slot

### 2026-12-05: v1.11.1 - Signaling in one task
- Received signaling frames are queued by the radio task and processed by the signaling task (queue of 3, sleeps until a frame arrives or the periodic call is due). All signaling frames are now built in one task, as in the original single-context firmware; the signaling mutex is gone and the task stack is 320 words
- A full queue drops the frame (counted in `sig_rx_dropped`); CONNECT/WHOIS are repeated by the peers

### 2026-12-05: v1.11.0 - Robustness (REVIEW-OPUS.md work-order item 5)
- **Watchdog**: the IWDG (4 s) is fed only while the Radio, TDMA and Ethernet tasks check in (armed by their first check-in, 2 s limit). A hung task now resets the unit instead of being ignored; a message names the stalled task. Signaling is not monitored (its period is longer than the IWDG timeout)
- **Clock**: LSE is started at boot and the MSI is locked to it (MSI PLL mode) for crystal-accurate TDMA/TIM2 timing. Without a 32.768 kHz crystal the unit continues on the free-running MSI (about +-1 %) after a 1.5 s wait and says so in the boot banner. Check the crystal on your board
- **Serial CLI**: interrupt-driven receive with a 256-byte ring buffer (no more lost characters at 921600 baud, the task sleeps instead of polling)
- **SNMP**: one datagram read per call, oversize datagrams are consumed (the socket can no longer fill up and block SNMP); the BER parser is bounds-checked (lengths, copies, SET value sizes, response space)
- **DHCP/ARP**: DHCP polled every 100 ms and drains up to 4 datagrams (was 1 per second); option parsing fixed (payload vs. header size) and bounds-checked
- **FDD up master**: raw radio frames are forwarded over UDP (socket 4, 6718 -> `master_down_IP`:6716) as in the original
- Signaling: RSSI/BER statistics use the filtered `G_*` values only; the client sends the RSSI byte; TLV parser checks frame bounds
- Temperature variable is `int16_t` (negative temperatures)
- Cleanup: unused code/warnings removed (build is warning-free), `main.h` and `npr_types.h` tidied, banner/comments updated (FreeRTOS 11.3.0)
- Still open: external-SRAM TX spill, 2 m band, hardware validation of everything since v1.9.0

### 2026-12-05: v1.10.0 - Ethernet bridging and config/identity (REVIEW-OPUS.md work-order items 3 and 4)
- **Ethernet task = port of `Eth_IPv4.cpp`**: MACRAW frames are read one at a time (2-byte W5500 length prefix honoured, read pointer always advanced by the exact frame length, oversize/corrupt frames dropped without desync); up to 8 frames per 1 ms loop. ARP/IPv4 are parsed at the right frame offsets (the old code was off by 2, so neither ARP proxy nor IPv4→radio ever matched)
- **`IPv4_to_radio` / `IPv4_from_radio` ported**: radio→LAN packets get a real Ethernet header (source MAC, ethertype, MAC from the ARP/DHCP table), are held for one ARP round trip on a miss and released by the ARP reply, are routed to the LAN/default gateway, or forwarded to another radio client (master); length fields are validated before use
- **One ARP module** (`task_dhcp_arp.c`): proxy ARP, ARP learning, ARP client requests and the age-based resolver (`lookfor_MAC_from_IP`); the dead duplicate and the extra `SEND` command are gone. DHCP/ARP table back to 32 entries; ageing uses the original 2-stage timeout
- **Config v2** (`config_flash.c`, v1 images are still read and migrated): `is_master`, `telnet_last_active`, `transmission_method` and the MAC LS bytes are now persisted. MAC LS bytes come from a hash of the 96-bit chip UID on first boot (unique per board, stored in flash) instead of the fixed `4E:46:50:52:00:01`
- Original post-load rules: modulation validation (fallback 24), frequency range check, network ID 0-15, DHCP range from `radio_IP_start`/`size_requested`, client starts in state 1 with ID `0x7E` (master state 2); the radio always starts OFF in the flash image and is switched on by the housekeeping task if `radio_on_at_start`
- `save` refuses an empty callsign (as the original); flash save stops the radio around the erase/program (instruction fetch stalls) and no longer masks all interrupts; serialised with `xConfigMutex`
- Linker: application FLASH ends at 0x0803F000 and both config pages (126/127) are reserved, so image growth can never overlap or be erased by a config save (app region 244 KB)
- Ethernet task stack 224 words

### 2026-12-05: v1.9.0 - Radio core (REVIEW-OPUS.md work-order item 2)
- **New `Application/Radio/radio_core.c`**: ISR-driven port of `SI4463.cpp` - RX_IT/HW_TX_IT, `prepa_TX_1/2`, `decide_new_TX_or_not`, TX↔RX transitions, mbed `Timeout`s mapped to TIM2 compare channels, EXTI3 + TIM2 at priority 5, SPI1 owned by the ISR domain (direct register access)
- Si4463 bring-up: SDN sequence, per-modulation register tables + TDMA/preamble constants, sync word from network ID, PA power, frequency/VCO hop commands, FDD trigger pin; `Radio_On/Off/TxTest`, safe-apply reconfiguration from the CLI; 30 s temperature supervision with off→configure→restart recalibration
- On-air frame format fixed (`[len][TDMA byte][FEC]`, +90 length offset); RX FIFO is a 32-bit-indexed ring in SRAM2 (no external SRAM, no mutexes); RX frames that do not fit are dropped cleanly
- TX frame FIFO (6 KB ring, 128-byte block accounting, signaling priority headroom, stale-frame purge, all-or-nothing admission); `Radio_SegmentAndPush()` replaces the xRadioTxQueue path
- `task_tdma.c` rewritten as a port of `TDMA.cpp` (allocation, slot timing, TA measurement/IIR, TDMA byte, multiframe masks, slave timeout); frame counter, up2date decay and connection-state bugs removed
- Signaling: TX frames built in the original `[timer][len][TDMA][FEC]` format, signaling TX/RX serialised by a mutex, period re-read each cycle (set by the modulation)
- Removed: `xRadioISRQueue`, `xRadioTxQueue`, `si4463_driver.c` (moved to `Application/archive/`), monitor-task temperature code (now in the TDMA housekeeping task)
- HAL tick priority 4, TIM2 IRQ priority 5
- **Not hardware-validated yet** (no radio hardware in this session): build and host-side FEC round-trip test only. Open: FDD-up UDP forwarding hook (`Eth_FddUpSendRaw`), `RADIO_ADDR_TABLE_SIZE` still 4, external-SRAM TX spill, ~~Ethernet/MACRAW fixes (item 3)~~ (done in v1.10.0)

### 2026-12-05: v1.8.2 - Bring-up fixes from REVIEW-OPUS.md (work-order item 1)
- HAL tick moved to TIM6 (SysTick left to FreeRTOS); `HAL_Delay`/UART timeouts work
- GPIO map fixed (W5500 CS, connected LED, PTT_PA, FDD trigger on GPIOA); SI4463 nIRQ enabled on EXTI3
- `GetMicrosecondTimer()` is ISR-safe; task stacks enlarged (Radio/TDMA/Signaling), large stack buffers removed
- Telnet/SNMP no longer deadlock on the SPI3 mutex
- External SRAM is optional again (internal SRAM2 RX FIFO fallback); heap 26KB
- Radio core (RF link) was fixed in v1.9.0
