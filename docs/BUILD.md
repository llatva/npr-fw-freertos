# Building and Flashing

## Toolchain
- **Compiler**: arm-none-eabi-gcc (tested with 13.2.1)
- **Build system**: GNU Make
- **RTOS**: FreeRTOS 11.x LTS (kernel in `Middleware/FreeRTOS`)
- **HAL**: STM32CubeL4 (`Drivers/`)

## Commands

```bash
make              # show help (default target)
make build        # build ELF/HEX/BIN and print the memory and app-region report
make rebuild      # clean + build
make clean        # remove build artifacts
```

### Build options
These are `make` variables with defaults in the Makefile:

| Variable | Default | Meaning |
|---|---|---|
| `BRINGUP_STAGE` | `4` | Staged bring-up level 0-4 (see the comment in `Core/Src/main.c`): 1 = scheduler with only the serial CLI, 4 = full firmware. Lower stages are for diagnosing boot problems. |
| `IWDG` | `1` | `0` builds with `DISABLE_IWDG`: the watchdog never starts, so you can see what stalls instead of a reset. |
| `APP_BASE_ADDR` | `0x08000000` | Application flash base. |

Example: `make rebuild IWDG=0 BRINGUP_STAGE=1`

## Flashing

```bash
make flash-app-stlink   # program the application via ST-LINK (alias: make flash)
```

The MCU is reached through a CH340 USB-serial bridge, so there is no USB DFU or bootloader. Flash over ST-LINK.

## Flash layout
- Application: `0x08000000`, up to `0x0803EFFF` (region of 258,048 bytes).
- Configuration pages 126 and 127 start at `0x0803F000` and are reserved by the linker script, so an image can never overlap them.

## Memory usage (firmware 1.15.0)

Last build report:

```
Flash: 130928 / 262144 bytes (49% used)   app region 258048 bytes
RAM:    57296 / 65536 bytes (87% used)
```

- FreeRTOS heap: 29 KB (`configTOTAL_HEAP_SIZE` in `Core/Inc/FreeRTOSConfig.h`), in SRAM1. No allocation on the packet data path.
- Buffers that are only needed by one task (HTTP, telnet and CLI buffers, radio RX FIFO and TX ring) are placed in SRAM2 with `PLACE_IN_SRAM2`.
- External SRAM (23LC1024, 128 KB) is optional and auto-detected at boot. When present (and the boot pattern test passes) it holds the radio -> LAN packet store: 32 slots of 1600 bytes for reassembly, the Ethernet hand-off and the ARP hold. Without it the packet store uses 3 internal slots (4.8 KB of heap). See `docs/ARCHITECTURE.md` (Packet Store).

Check `show memory`, `show buffers` and the Monitor task's low-stack warnings on the console after changes that add stack or heap use.

## Versioning

The firmware version lives in [Core/Inc/firmware_version.h](../Core/Inc/firmware_version.h). Use the `FW_VERSION` macro for any operator-visible version string. Version rules are in [AGENTS.md](../AGENTS.md).
