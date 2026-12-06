# NPR-70 Modem Firmware (FreeRTOS port)

Firmware for the NPR-70 amateur radio data modem, running on an STM32L432KC with FreeRTOS. The modem bridges an Ethernet LAN over a TDMA radio link (Silicon Labs Si4463) so that IP hosts on either side can talk to each other.

This is a port of the original mbed OS firmware to FreeRTOS 11 LTS.

- **Firmware version**: 1.14.0 (see [docs/CHANGELOG.md](docs/CHANGELOG.md))
- **Original firmware**: Guillaume F. F4HDK (2017-2020)
- **FreeRTOS port**: Lasse OH3HZB (2025-2026)
- **License**: GPLv3

## What it does

The NPR-70 is a data modem for the 70 cm band (420-450 MHz, default). Modems are either a **master** or a **client** in a network. The master allocates time slots (TDMA) and IP addresses to clients, and bridges to the wired LAN. Clients get an IP from the master's DHCP pool and reach the LAN and other clients through it.

## Core features

**Radio**
- TDMA scheduling: 100 ms frames, slot allocation and timing advance from the master
- GMSK modulation with selectable rate, FEC (4,3) error correction
- Segmented IPv4 transport over the air, with per-client reassembly and BER/RSSI statistics
- Radio FDD downlink: UDP port 6716 on the LAN is injected as a raw radio frame
- Temperature supervision and recalibration of the Si4463

**Network**
- Ethernet bridge in both directions (LAN ↔ radio), with ARP proxy and default-route forwarding
- DHCP server for radio clients
- SNMP agent (UDP 161) with NPR-70 MIB support
- Signaling for client registration, keep-alive and connection management

**Management**
- USB serial console (921600 baud, 8N1) and telnet console (TCP 23), with the same command set
- `ping <ip> [count]` over the radio link, cancelled with Ctrl+C
- Web GUI on port 80: live status (radio, link, traffic, network, system), configuration, and read-only console output
- Configuration stored in flash with CRC and a backup page; changes are applied at runtime where possible
- Hardware watchdog with per-task health checks and a stack/heap monitor on the console

Management interfaces that change settings (telnet, serial, web configuration) are reachable from the Ethernet side only, never over the radio.

## Hardware

- **MCU**: STM32L432KC (Cortex-M4F, 256 kB flash, 64 kB RAM)
- **Radio**: Silicon Labs Si4463 (SPI1)
- **Ethernet**: WIZnet W5500 (SPI3)
- **Serial console**: USART2 through a CH340 USB bridge (no USB DFU; flash with ST-LINK)
- **External SRAM**: optional 128 kB SPI SRAM (23LC1024), auto-detected at boot

## Quick start

```bash
make build                 # build the firmware (ELF/HEX/BIN + memory report)
make flash-app-stlink      # flash over ST-LINK
screen /dev/ttyUSB0 921600 # open the serial console
```

At the prompt, set up the station and bring up the radio:

```
CLI@-> set callsign OH1CALL
CLI@OH1CALL> set frequency 437.000
CLI@OH1CALL> save
CLI@OH1CALL> radio on
CLI@OH1CALL> status
```

Then open `http://<modem-ip>/` in a browser for the web GUI, or `telnet <modem-ip> 23` for the telnet console.

## Documentation

| Document | Contents |
|---|---|
| [docs/BUILD.md](docs/BUILD.md) | Toolchain, build and flash commands, build options, flash layout, memory usage |
| [docs/CONFIGURATION.md](docs/CONFIGURATION.md) | Stored configuration, defaults, radio bands |
| [docs/CLI.md](docs/CLI.md) | Serial and telnet console usage, command list, configuration parameters, examples |
| [TELNET_COMMANDS.md](TELNET_COMMANDS.md) | Full command reference |
| [docs/WEB_GUI.md](docs/WEB_GUI.md) | Web GUI pages, endpoints and access rules |
| [ARCHITECTURE.md](ARCHITECTURE.md) | Task design, data flow, protocol stack, memory and driver design |
| [docs/PORT_NOTES.md](docs/PORT_NOTES.md) | Port background, code layout, verification status, known limitations |
| [docs/CHANGELOG.md](docs/CHANGELOG.md) | Version history |
| [REVIEW-OPUS.md](REVIEW-OPUS.md) | Open review items against the original firmware |
| [CLI-REVIEW.md](CLI-REVIEW.md) | CLI parity review against the mbed reference |

## Versioning

The version is defined once in [Core/Inc/firmware_version.h](Core/Inc/firmware_version.h). Use the `FW_VERSION` macro for any operator-visible version output. Version rules and commit conventions are in [AGENTS.md](AGENTS.md).

## Status

The firmware builds warning-free and the console, telnet and web interfaces run on hardware. The radio link and end-to-end IP traffic over the air are not yet validated in this port. See [docs/PORT_NOTES.md](docs/PORT_NOTES.md) for the list of what still needs hardware testing.

## Credits and license

Original NPR-70 firmware: Copyright (c) 2017-2020 Guillaume F. F4HDK
FreeRTOS port: Copyright (c) 2025-2026 Lasse OH3HZB

Licensed under GPLv3.

## References

- Original project: https://hackaday.io/project/164092-npr-new-packet-radio
- SI4463 datasheet: Silicon Labs
- W5500 datasheet: WIZnet
- FreeRTOS: https://www.freertos.org/
- STM32L4 series: STMicroelectronics
