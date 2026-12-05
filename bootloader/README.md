# STM32L432 DFU Handoff Bootloader

This bootloader is a minimal handoff stage for DFU-based field updates.

- Bootloader location: 0x08000000
- Application location: 0x08002000
- DFU transport: STM32 ROM DFU loader (system memory)

The bootloader validates the app vector table, then:

1. Jumps to app when valid and DFU force pin is not asserted.
2. Falls back to ROM DFU when app is invalid or DFU force pin is asserted.

## DFU force pin

- Pin: PA15
- Mode: input pull-up
- Active level: low

Hold PA15 low during reset to force DFU mode.

## Build

```bash
cd bootloader
make
```

Artifacts:

- bootloader.elf
- bootloader.bin
- bootloader.hex

## Flash flow

1. Flash bootloader once over SWD/ST-LINK:

```bash
make flash-bootloader
```

2. Build app and flash via DFU:

```bash
make build
make dfu-flash
```

DFU target address for app image is 0x08002000.
