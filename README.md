# NPR-70 Modem Firmware - FreeRTOS Port

This repository contains the NPR-70 modem firmware ported from mbed OS to FreeRTOS.

**🟢 CORE PROTOCOL IMPLEMENTATION COMPLETE (v1.8) - READY FOR HARDWARE TEST** 

## Project Overview

**Original firmware** by F4HDK Guillaume (2017-2020)  
**FreeRTOS port** by OH3HZB Lasse (2025-2026)

The NPR-70 is a high-speed amateur radio data modem operating in the 430-440 MHz band (70cm) or 144-148 MHz band (2m), supporting data rates from hundreds of kbps using GMSK modulation.

This port migrates the original mbed OS-based firmware to FreeRTOS 11.1.0 LTS.

## Firmware Versioning

Firmware version is centralized in [Core/Inc/firmware_version.h](Core/Inc/firmware_version.h).

- Semantic format: major.minor.subminor
- Macros:
  - FW_VERSION_MAJOR
  - FW_VERSION_MINOR
  - FW_VERSION_SUBMINOR
  - FW_VERSION (composed product string)

Update rules:
- Increment subminor for bug fixes, small behavior changes, and doc/observability changes.
- Increment minor for backward-compatible feature additions, then reset subminor to 0.
- Increment major for breaking/protocol changes, then reset minor and subminor to 0.

Do not hardcode version strings elsewhere; use FW_VERSION as the single source for operator-visible version output.

## Hardware Platform

- **MCU**: STM32L432KC (Cortex-M4F)
- **Flash**: 256 kB
- **RAM**: 64 kB
- **Radio**: Silicon Labs SI4463 transceiver
- **Ethernet**: WIZnet W5500 controller
- **External RAM**: optional 128kB SPI SRAM (23LC1024); without it the RX FIFO uses internal SRAM2

## Features

### Core Functionality
- ✅ **TDMA Protocol**: Time Division Multiple Access for coordinated radio communication (100ms frame, 6.84ms slots)
- ✅ **Master/Client Modes**: Flexible network topology with dynamic slot allocation
- ✅ **Radio Control**: Complete SI4463 driver with TX/RX management, FEC (4,3) error correction
- ✅ **Ethernet Bridge**: W5500 Ethernet controller with full bidirectional IPv4 routing
- ✅ **Bidirectional Data Flow**: Complete Ethernet ↔ Radio ↔ IPv4 routing operational (v1.7)
- ✅ **FDD Downlink**: UDP port 6716 packet injection for frequency-division duplex operation (v1.8)

### Network Services
- ✅ **DHCP Server**: Dynamic IP allocation for radio clients with lease management
- ✅ **ARP Proxy**: Transparent address resolution for radio-side clients
- ✅ **SNMP Agent**: Network management (UDP port 161) with NPR-70 MIB support
- ✅ **Telnet Console**: Full CLI on TCP port 23 for remote configuration
- ✅ **USB Serial Console**: Interactive CLI on USART2 (921600 baud) for local access
- ✅ **Signaling Protocol**: Client registration, keep-alive, and connection management
- ✅ **System Monitoring**: Temperature recalibration detection, stack usage tracking

### Command Line Interface (CLI)
The modem provides two identical command-line interfaces:
- **USB Serial CLI**: Connect via USB (USART2, 921600 baud, 8N1) - boots directly to the `CLI@CALLSIGN>` prompt (preceded by an `NPR STATUS:` line)
- **Telnet CLI**: Connect via network (TCP port 23) - same commands as serial

Both interfaces share the same command library and provide identical functionality:
- Configuration management (set parameters, save to flash)
- Status monitoring (show tasks, memory, network)
- Radio control (on/off, frequency, modulation)
- System management (reboot, factory reset)

See CLI reference below for available commands.

### FreeRTOS Task Architecture
The firmware runs 9 application tasks plus system tasks:

```
Priority 7: Radio Combined   - ISR handling + RX/TX processing with full routing (240 bytes stack)
Priority 6: TDMA             - Timing coordinator, slot allocation, null frames (160 bytes)
Priority 5: Signaling        - Client registration, keep-alive, connection management (128 bytes)
Priority 4: Ethernet         - Combined RX/TX, IPv4 routing, ARP proxy (200 bytes)
Priority 3: DHCP/ARP         - DHCP server, ARP proxy, address management (160 bytes)
Priority 3: SNMP             - SNMP agent for network management (160 bytes)
Priority 2: Telnet           - Telnet console interface on TCP port 23 (160 bytes)
Priority 1: Serial CLI       - USB Serial console on USART2 (512 bytes)
Priority 1: Monitor          - Temperature recalibration, stack monitoring (128 bytes)
Priority 0: IDLE             - FreeRTOS idle task (configMINIMAL_STACK_SIZE)
```

**Task Consolidation**: Original design had 12+ separate tasks. Current implementation combines:
- RadioISR + RadioProcessing → **Radio RX task** (the Si4463 ISR state machine itself lives in `radio_core.c`)
- EthernetRX + EthernetTX → **Ethernet** (saves 1 TCB + 1 stack)
- Redundant network management stubs → **Archived** (saves 3 TCBs + stacks)

**Data Flow Architecture**: 
- **TX Path (Ethernet→Radio)**: Ethernet task `Radio_SegmentAndPush()` (segment + FEC) → TX frame FIFO → TIM2/EXTI ISR state machine (`radio_core.c`, TDMA slots) → SI4463 TX FIFO
- **RX Path (Radio→IPv4)**: EXTI3 ISR streams the SI4463 FIFO into the RX FIFO → Radio RX task FEC decodes, reassembles → xEthernetTxQueue → W5500

**CLI Code Reuse**: Telnet and Serial CLI tasks share a common command processing library (`cli_commands.c/h`), eliminating code duplication and ensuring consistent behavior across both interfaces.

## Build Information

### Memory Usage (Version 1.8, with external SRAM fitted)

**Current Configuration (External SRAM Mandatory)**:
```
Flash:  69,724 bytes / 256 KB  (26.6%) — includes full bidirectional routing + FDD downlink
RAM:    48,192 bytes /  64 KB  (73.4%) — optimized with external SRAM offload
Heap:   16,384 bytes (FreeRTOS, 16 KB)
```
- RX FIFO: 2048 bytes (stored in external SRAM)
- Reassembly buffers: 1600 bytes × 4 clients (lazy allocation in heap)
- Queue depths: Enhanced (2-4 items per queue)
- Packet buffers: 384B (radio), 1600B (ethernet full MTU)
- **External SRAM usage provides optimal performance and enables full protocol stack**

### External SRAM Requirement

**IMPORTANT**: This firmware **REQUIRES** external SPI SRAM to operate. The modem will not boot without it.

The external SRAM (23LC1024, 128KB) is used for:
- **RX FIFO Buffer**: 2KB circular buffer for radio reception
- **Packet Buffers**: Enhanced buffer sizes for better throughput
- **Queue Storage**: Increased queue depths for smoother operation

**Hardware Configuration**:
- SRAM Chip: 23LC1024 (128KB SPI SRAM)
- SPI Bus: SPI3  
- Chip Select: PB0
- Operating Mode: Sequential mode for efficient transfers

If the external SRAM is not detected or fails testing at boot, the firmware will:
1. Display a detailed error message on the serial console
2. Indicate possible causes (missing chip, wiring, SPI config)
3. Halt the system and blink LEDs to indicate error state
4. Require hardware fix and reboot to proceed

### Memory Optimization Strategy

The firmware now requires external SRAM and uses it efficiently:
- **RX FIFO in external SRAM**: Frees 512 bytes of internal RAM
- **Larger buffers**: 2KB RX FIFO, 1600B Ethernet packets support full MTU
- **Better performance**: No packet fragmentation needed for standard Ethernet frames
- **Internal RAM**: Used for time-critical data, stacks, and heap (16 KB)

This configuration provides the best balance of performance and reliability.

### Toolchain
- **Compiler**: arm-none-eabi-gcc 13.2.1
- **Build System**: GNU Make
- **RTOS**: FreeRTOS 11.3.0 LTS
- **HAL**: STM32CubeL4 v1.18.0

### Build Commands
```bash
# Show help (default target)
make

# Build application firmware (ELF/HEX/BIN + memory/app-region report)
make build

# Full rebuild of application firmware
make rebuild

# Remove build artifacts
make clean
```

### Flashing Commands
```bash
# Flash application via ST-LINK to app base (0x08000000)
make flash-app-stlink

# Alias of flash-app-stlink
make flash
```

### Flash Layout
- Application base: `0x08000000` (no bootloader; the MCU is reached through a CH340 serial bridge, so USB DFU is not available — flash via ST-LINK)
- Application region ends at `0x0803EFFF`; config pages follow at `0x0803F000`.

## Configuration

### Persistent configuration (v1.10.0)

- Stored in flash pages 126 (main) and 127 (backup): 268-byte `FlashConfig_t` with magic/version/CRC32. The linker script ends the application region at `0x0803F000` and reserves both pages.
- `CONFIG_VERSION` 2 adds `is_master`, `mac_ls_bytes`, `telnet_last_active`, `transmission_method` (carved out of the old `reserved` area, so v1 images still verify; they are migrated and re-saved on first boot).
- **MAC**: `4E:46:50:52:xx:xx`; the last two bytes are derived once from the chip's unique ID and persisted, so units never share a MAC.
- Boot sequence: load → validate (modulation, frequency, network ID) → radio state OFF → client state 1 / ID `0x7E`, or master state 2 → the housekeeping task configures the Si4463 and switches it on if `radio_on_at_start`.
- `save`: refused without a callsign; the radio is stopped around the flash erase/program (~50 ms, instruction fetch stalls) and restarted afterwards.

### Default Settings
- **Frequency**: 437.000 MHz (configurable 420-450 MHz)
- **Network ID**: 0 (configurable 0-15)
- **Modulation**: 22 (configurable 11-14, 20-24)
- **Mode**: Client (configurable via telnet)
- **Heap Size**: 16 KB (FreeRTOS - optimized for internal RAM)
- **Buffer Sizing**: Fixed at optimal external SRAM sizes (external SRAM required)
- **External SRAM**: 128KB 23LC1024 SPI SRAM (optional; auto-detected at boot)

### Radio Bands
- **70cm band**: 420-450 MHz (default)
- **2m band**: 144-148 MHz (compile-time option)

## Usage

### USB Serial Console (Primary Interface)
The modem boots directly to an interactive serial console:

```bash
# Linux/macOS
screen /dev/ttyUSB0 921600
# or
minicom -b 921600 -D /dev/ttyUSB0

# Windows
# Use PuTTY or TeraTerm: 921600 baud, 8N1, no flow control
```

**Connection Settings:**
- Baud Rate: 921600
- Data Bits: 8
- Parity: None
- Stop Bits: 1
- Flow Control: None
- Pins: PA2 (TX), PA15 (RX)

Upon boot, you'll see:
```
========================================
  NPR-70 Modem - FreeRTOS v1.0
  Type 'help' for commands
========================================
NPR STATUS: mode=client, f=437.000, radio=off, RF_power=20, modulation=22. Type 'help' to see help.
CLI@OH1CALL>
```

### HTTP GUI (port 80)
Open `http://<modem-ip>/` for a status page (radio incl. callsign, link quality, traffic, network/IP settings, system), refreshed every 2 s from `/status.json`, a **Configuration** tab and a **Console info** tab.
- **Console info** shows the output of the read-only console commands (`status`, `who`, `show config|dhcp|tasks|memory|buffers`, `radio diag`, `version`, `uptime`) exactly as the CLI prints them, via `GET /api/show?c=<command>` (streamed text, refreshed every 3 s).
- One static page in flash (about 8 KB, no external assets, light/dark theme, works on phones); RAM cost is a task stack plus about 1.5 KB of SRAM2. Served by `Application/Tasks/task_http.c` on W5500 sockets 6 and 7 (1 KB buffers each), one request per connection.
- **Configuration** edits callsign, mode, network ID, frequency, frequency shift, RF power, modulation, radio-on-at-start, modem IP and netmask, and offers *Save to flash*, *Radio on/off*, *Reboot* and *Factory reset*. Other parameters stay CLI-only.
- It reuses the CLI command handlers (same validation and safe-apply logic) behind an allowlist: `set <param> <value>`, `radio on|off`, `save`, `reboot`, `reset_to_default`. Endpoints: `GET /config.json`, `POST /api/cmd?t=<token>&c=<url-encoded command>`.
- **Ethernet side only, like telnet:** the server is part of the W5500's own TCP/IP stack, so it only sees traffic that arrived on the Ethernet port. Radio traffic is forwarded out onto the LAN and is never delivered to the modem's own sockets, so configuration cannot be reached over the radio link. Any host that can reach the modem's IP can use it (off-subnet hosts need a default route on the modem, as with telnet).
- Requests need a per-boot token (handed out by `/config.json` to local peers) so another web page cannot make your browser change settings (CSRF). There is no password, as with telnet; protect the LAN accordingly.

### Telnet Console (Network Interface)
Connect via telnet to port 23 for remote configuration:

```bash
telnet <modem-ip> 23
```

Both serial and telnet consoles provide the same operational command set for normal modem control.

### Available Commands

```
help, ?           - Show command list
version, ver      - Show firmware version and build info
uptime            - Show time since boot
status            - Show modem status (mode, radio state, connection)
status watch      - Stream status every second (Ctrl+C to stop)
who               - Show master/client information and connected clients
who watch         - Stream client table every second (Ctrl+C to stop)
show config       - Display current configuration
show tasks        - Display FreeRTOS tasks with stack usage
show memory       - Display heap usage statistics
show buffers      - Display reassembly buffers
show dhcp         - Display DHCP/ARP table entries
display static    - Legacy alias for show buffers
radio on/off      - Enable/disable radio transceiver
test tx <count>   - Queue-based RF TX test (1-1000)
ping <ip> [count] - ICMP echo over radio (default 3, Ctrl+C stops)
TX_test <seconds> - Legacy alias for RF TX test (1-120)
save              - Save configuration to flash memory
set <param> <val> - Set configuration parameter
reset_to_default  - Factory reset (restore defaults and reboot)
reboot            - Restart the modem
exit, logout      - Close connection (Telnet only)
```

### Configuration Parameters

Use `set <parameter> <value>` to configure:

- **network_id**: Radio network ID (0-15)
- **frequency**: Operating frequency in MHz (e.g., `437.000`)
- **modulation**: Modulation scheme (11-14 or 20-24)
- **is_master**: Master mode enable (`yes` or `no`)
- **callsign**: Station callsign (up to 13 characters)

### Quick Start Example
```
NPR STATUS: mode=client, f=437.000, radio=off, RF_power=20, modulation=22. Type 'help' to see help.
CLI@OH1CALL> set callsign OH1CALL
Callsign set to OH1CALL
NPR STATUS: mode=client, f=437.000, radio=off, RF_power=20, modulation=22. Type 'help' to see help.
CLI@OH1CALL> set network_id 5
Network ID set to 5
NPR STATUS: mode=client, f=437.000, radio=off, RF_power=20, modulation=22. Type 'help' to see help.
CLI@OH1CALL> set frequency 437.000
Frequency set to 437.000 MHz
NPR STATUS: mode=client, f=437.000, radio=off, RF_power=20, modulation=22. Type 'help' to see help.
CLI@OH1CALL> set is_master yes
Master mode enabled
NPR STATUS: mode=client, f=437.000, radio=off, RF_power=20, modulation=22. Type 'help' to see help.
CLI@OH1CALL> radio on
Radio is now ON.
NPR STATUS: mode=client, f=437.000, radio=off, RF_power=20, modulation=22. Type 'help' to see help.
CLI@OH1CALL> status
Modem Status:
  Mode: Master
  Radio: ON
  Client ID: 0
  Connection: Disconnected
  Uptime: 42 sec
NPR STATUS: mode=client, f=437.000, radio=off, RF_power=20, modulation=22. Type 'help' to see help.
CLI@OH1CALL> save
Configuration saved to flash successfully.
NPR STATUS: mode=client, f=437.000, radio=off, RF_power=20, modulation=22. Type 'help' to see help.
CLI@OH1CALL>
```

## Port Details

### Migration from mbed OS to FreeRTOS

#### Task Structure
Original mbed OS used Ticker/Thread primitives. The FreeRTOS port implements:
- **8 application tasks** with priority-based scheduling (consolidated from original 9)
- **Queue-based** inter-task communication
- **Mutex protection** for SPI buses and shared resources
- **Event groups** for system-wide events
- **Task consolidation**: RadioISR+Processing, EthRX+TX, and DHCP+SNMP combined to reduce overhead
- **Shared CLI library**: Common command processing for Serial and Telnet interfaces

#### Driver Updates
- **SI4463 Radio**: Adapted from mbed DigitalOut/SPI to STM32 HAL
- **W5500 Ethernet**: Migrated from mbed SPI to STM32 HAL SPI
- **External SRAM**: Ported to use HAL SPI for 23LC1024
- **Timers**: TIM2 provides microsecond timestamping

#### Memory Optimization
The original mbed implementation used ~66KB RAM. The FreeRTOS port optimizations:
- Optimized task stack sizes (128-512 bytes per task)
- Adaptive buffer allocation (512B/256B internal, 2KB/1600B external)
- Reduced heap allocation (16 KB, down from 18 KB in initial port)
- Minimized global buffers
- Stack-based command processing
- **Task consolidation** to reduce TCB/stack overhead
- **Shared CLI command library** eliminates code duplication (~1KB savings)
- **Dynamic buffer sizing** based on external SRAM detection
- Achieved ~93% RAM utilization with internal RAM only (safe with SerialCLI)
- USB Serial console adds ~512 bytes stack + ~400 bytes CLI buffer
- Final firmware: 56,472 bytes flash (22%), 59,560 bytes RAM (93%)

### Code Structure
```
Application/
├── Common/          - Shared definitions and CLI library
│   ├── app_common.h/c
│   └── cli_commands.h/c    - Shared CLI command processing
├── Ethernet/        - W5500 driver and network stack
│   ├── w5500_driver.h/c
├── Memory/          - External SRAM and flash configuration
│   ├── ext_sram_driver.h/c
│   └── config_flash.h/c
├── Radio/           - SI4463 radio core (ISR-driven RX/TX/TDMA timers)
│   ├── radio_core.h/c
│   └── SI4463_config/      - per-modulation Si4463 register tables
└── Tasks/           - FreeRTOS task implementations
    ├── task_radio_combined.c   - Radio RX task (FEC decode, reassembly, dispatch) + TX segmentation
    ├── task_tdma.c             - TDMA algorithm (allocation, TA, slots) + radio housekeeping task
    ├── task_ethernet.c         - Combined Ethernet RX + TX
    ├── task_signaling.c        - Network signaling
    ├── task_networkmgmt.c      - Combined DHCP/ARP + SNMP
    ├── task_telnet.c           - Telnet console (uses cli_commands)
    └── task_serial_cli.c       - USB Serial console (uses cli_commands)
    
    (Legacy task files remain but are filtered out in Makefile:
     task_radio_isr.c, task_radio_processing.c, 
     task_ethernet_rx.c, task_ethernet_tx.c,
     task_dhcp_arp.c, task_snmp.c)

Core/
├── Inc/             - STM32 HAL headers, main.h, FreeRTOSConfig.h
└── Src/             - main.c, HAL initialization, startup code

Drivers/             - STM32 HAL and CMSIS
Middleware/          - FreeRTOS kernel (v11.1.0 LTS)
```

## Testing Status

### Compilation Verified (✅ Complete)
- ✅ Build system (clean compilation, 69.7KB flash, 48KB RAM)
- ✅ Task creation and scheduling (9 tasks)
- ✅ Memory allocation (heap optimized at 16KB)
- ✅ External SRAM integration (boot-time validation)
- ✅ FEC codec compilation (encode/decode paths)
- ✅ Full bidirectional routing paths (TX and RX)
- ✅ FDD downlink injection (UDP port 6716 handling)

### Protocol Implementation Status (✅ Complete)
- ✅ **TX Path (Ethernet→Radio)**: IPv4 segmentation, FEC encoding, TDMA queuing
- ✅ **RX Path (Radio→IPv4)**: FEC decoding, segment reassembly, protocol routing
- ✅ **FDD Downlink**: UDP port 6716 packet injection for frequency-division duplex
- ✅ **DHCP Server**: IP allocation, lease management, broadcast handling
- ✅ **ARP Proxy**: Bidirectional address resolution for radio clients
- ✅ **TDMA Protocol**: Master allocation frames, client parsing
- ✅ **Signaling Protocol**: Client registration, keep-alive forwarding
- ✅ **CLI Systems**: Shared command library for Serial and Telnet
- ✅ **Monitor Task**: Temperature recalibration detection, stack usage tracking

### Requires Hardware Testing (⚠️ Pending)
- ⚠️ **End-to-end data flow**: IP ping through radio link (PC ↔ Radio ↔ Radio ↔ PC); the `ping` CLI command is implemented but untested on hardware
- ⚠️ **SI4463 radio**: TX/RX with real RF signals and antenna
- ⚠️ **TDMA timing**: Slot synchronization accuracy at 100ms frame rate
- ⚠️ **DHCP operation**: Client IP assignment from master modem
- ⚠️ **Multi-client**: Multiple radio clients connecting simultaneously
- ⚠️ **Serial CLI**: Console operation at 921600 baud (PA2/PA15)
- ⚠️ **Telnet CLI**: Remote console via TCP port 23
- ⚠️ **SNMP queries**: Network management via UDP port 161
- ⚠️ **24-hour stability**: Memory leaks, watchdog, error recovery

## Known Limitations

1. **External SRAM Optional**: External SPI SRAM (23LC1024, 128KB) is auto-detected at boot (as in the original firmware). Without it the modem boots and uses an internal SRAM2 RX FIFO. When fitted it provides optimal buffer sizes for full Ethernet MTU support (1600 bytes) and enhanced radio packet handling.
2. **Configuration Persistence**: Flash save/load not yet fully implemented
3. **Factory Reset**: Clears config but persistence not fully implemented  
4. **Advanced Features**: Some original mbed features may need adaptation

## Development Notes

### Critical Constraints
- **External SRAM**: optional - detected at boot; falls back to internal buffers if absent
- **Stack Sizes**: Carefully tuned to avoid overflow (128-240 bytes)
- **Heap Size**: 16 KB shared across all tasks (optimized from 18 KB)
- **Buffer Sizes**: 
  - RX FIFO: 2KB in external SRAM
  - Radio packets: 384B
  - Ethernet packets: 1600B (full MTU)
- **Float Operations**: Avoided where possible to save code space
- **Task Consolidation**: Required to fit within 64 KB RAM limit
- **External SRAM Usage**: RX FIFO and packet buffers stored in external SRAM to free internal RAM

### Future Enhancements
- Power management / sleep modes for battery operation
- Firmware update mechanism (bootloader/OTA)
- Configuration save/restore to flash (partial implementation exists)
- Extended diagnostics and logging
- Performance optimization (throughput and latency tuning)

## License

This project is licensed under GPLv3.

Original NPR-70 firmware: Copyright (c) 2017-2020 Guillaume F. F4HDK  
FreeRTOS port: Copyright (c) 2025-2026 Lasse OH3HZB

## References

- Original Project: https://hackaday.io/project/164092-npr-new-packet-radio
- SI4463 Datasheet: Silicon Labs
- W5500 Datasheet: WIZnet
- FreeRTOS: https://www.freertos.org/
- STM32L4 Series: STMicroelectronics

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

**See also**: [ARCHITECTURE.md](ARCHITECTURE.md) for detailed technical design documentation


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

