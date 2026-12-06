# Command Line Interface

The modem has two identical command-line interfaces: the USB serial console and telnet (TCP port 23). Both use the same command parser. The complete per-command reference is [TELNET_COMMANDS.md](../TELNET_COMMANDS.md).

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
  NPR-70 Modem - FreeRTOS port (firmware 1.14.0)
  Type 'help' for commands
========================================
NPR STATUS: mode=client, f=437.000, radio=off, RF_power=20, modulation=22. Type 'help' to see help.
CLI@OH1CALL>
```

## Telnet Console
Connect via telnet to port 23 for remote configuration:

```bash
telnet <modem-ip> 23
```

Both serial and telnet consoles provide the same operational command set for normal modem control.

## Available Commands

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

## Configuration Parameters

Use `set <parameter> <value>` to configure:

- **network_id**: Radio network ID (0-15)
- **frequency**: Operating frequency in MHz (e.g., `437.000`)
- **modulation**: Modulation scheme (11-14 or 20-24)
- **is_master**: Master mode enable (`yes` or `no`)
- **callsign**: Station callsign (up to 13 characters)

## Quick Start Example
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
