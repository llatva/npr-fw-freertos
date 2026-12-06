# Port Notes

Background on the mbed OS to FreeRTOS port: task structure, code layout, verification status and known limitations.

> Some numbers below are historical (from the version in which they were written). Current build figures are in [BUILD.md](BUILD.md); the current task and data-flow design is in [ARCHITECTURE.md](../ARCHITECTURE.md).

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
