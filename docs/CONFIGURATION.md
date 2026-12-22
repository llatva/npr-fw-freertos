# Configuration

Configuration is stored in flash and can be changed from the CLI or the web Configuration tab. Settings take effect through the same safe-apply logic in both places.


### Persistent configuration (v1.10.0)

- Stored in flash pages 126 (main) and 127 (backup): `FlashConfig_t` with magic/version/CRC32 (340 bytes in v3). The linker script ends the application region at `0x0803F000` and reserves both pages.
- `CONFIG_VERSION` 2 adds `is_master`, `mac_ls_bytes`, `telnet_last_active`, `transmission_method` (carved out of the old `reserved` area, so v1 images still verify; they are migrated and re-saved on first boot).
- `CONFIG_VERSION` 3 (firmware 1.15.0) stores the radio address table for 7 clients. The first 268 bytes keep the v1/v2 layout (entries 0-3), and entries 4-6 are appended after it, so no field moves. The CRC covers 268 bytes for v1/v2 images and the whole struct for v3. A v1/v2 image loads unchanged (entries 4-6 empty) and is written as v3 on the next `save`. Firmware older than 1.15.0 rejects a v3 image and falls back to factory defaults, so note the settings before downgrading.
- **MAC**: `4E:46:50:52:xx:xx`; the last two bytes are derived once from the chip's unique ID and persisted, so units never share a MAC.
- Boot sequence: load → validate (modulation, frequency, network ID) → radio state OFF → client state 1 / ID `0x7E`, or master state 2 → the housekeeping task configures the Si4463 and switches it on if `radio_on_at_start`.
- `save`: refused without a callsign; the radio is stopped around the flash erase/program (~50 ms, instruction fetch stalls) and restarted afterwards.

### Default Settings
- **Frequency**: 437.000 MHz (configurable 420-450 MHz)
- **Network ID**: 0 (configurable 0-15)
- **Modulation**: 22 (configurable 11-14, 20-24)
- **Mode**: Client (configurable via telnet)
- **External SRAM**: 128KB 23LC1024 SPI SRAM (optional; auto-detected and pattern-tested at boot; holds the radio -> LAN packet store, internal RAM is used when absent)
- **Radio clients per master**: up to 7 (as in the original firmware)

### Radio Bands
- **70cm band**: 420-450 MHz (default)
- **2m band**: 144-148 MHz, not supported in the current port
