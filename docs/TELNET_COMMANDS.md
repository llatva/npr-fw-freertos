# NPR-70 FreeRTOS Telnet Command Reference

## Connection
- Port: TCP 23
- Prompt: an empty line, a status line (`NPR STATUS: mode=…, f=…, radio=…, RF_power=…, modulation=…`), then `CLI@CALLSIGN> ` (callsign shows `-` until set)
- Idle timeout: 5 minutes

## Notes
- Telnet and serial consoles share the same command parser.

## Commands

### Info and Monitoring
- `help`, `?`, `apua`
- `version` (alias `ver`)
- `uptime`
- `status`
- `status watch` (refreshes every 1s, stop with Ctrl+C)
- `who`
- `who watch` (refreshes every 1s, stop with Ctrl+C)

### Show/Display
- `show config`
- `show tasks`
- `show memory`
- `show buffers`
- `show dhcp`
- `display DHCP_ARP` (legacy alias)
- `display static` (legacy alias for `show buffers`)

### Radio/Test
- `radio on`
- `radio off`
- `radio diag`
- `test tx <count>` where `<count>` is `1..1000`
- `TX_test <seconds>` legacy alias where `<seconds>` is `1..120`
- `ping <ip> [count]` sends ICMP echo requests over the radio (default `3`, max `1000`, one per second, 5 s timeout each). Press Ctrl+C to stop. Prints a reply line per answer and a loss summary.
  - Needs the radio on and linked. The destination must be a radio destination: on a master an address in the radio IP pool of a connected client, on a client an address outside its own DHCP range (default route active when outside the subnet).
  - Requests use the modem IP as source, so the far end must be able to route replies back to it. Replies are consumed by the modem and never forwarded to the LAN.
  - Serial and telnet only (not available in the web UI).

`test tx` and `TX_test` now run a real queue-based RF test path and report:
- requested frames
- queued frames
- dropped frames

### Configuration
- `set <param> <value>`
- `save`
- `reset_to_default`
- `reboot`

Common `set` parameters:
- `callsign`, `is_master`, `network_id` / `radio_netw_ID`
- `frequency`, `modulation`, `freq_shift`, `RF_power`
- `radio_on_at_start`, `master_FDD`
- `telnet_active`, `telnet_routed`
- `modem_IP`, `netmask`, `IP_begin`
- `DHCP_active`, `DNS_active`, `def_route_active`
- `DNS_value`, `def_route_val`
- `master_IP_size`, `client_req_size`, `master_down_IP`

When relevant, successful `set` operations now also apply side effects immediately (LAN reapply, DHCP table reset, queue flush, reconnect trigger), and report when full RF reconfigure still requires reboot.

### Session
- `exit`, `logout`
- `73`
```

## Command Parameters

### Available `set` parameters:
- `callsign` - Station callsign (up to 13 chars)
- `is_master` - Master mode (yes/no or 1/0)
- `network_id` or `radio_netw_ID` - Radio network ID (0-15)
- `frequency` - Operating frequency in MHz (420.000-450.000)
- `freq_shift` - Frequency shift in MHz (-10.0 to +10.0)
- `modulation` - Modulation scheme (11-14 or 20-24)
- `RF_power` - RF power (0-127, default 127)
- `radio_on_at_start` - Radio auto-start (yes/no)
- `master_FDD` - Master FDD mode (no/down/up)
- `telnet_active` - Telnet service (yes/no)
- `telnet_routed` - Telnet routing (yes/no)
- `modem_IP` - Modem IP address (e.g., 192.168.10.1)
- `netmask` - Network mask (e.g., 255.255.255.0)
- `IP_begin` - Starting IP for allocation
- `DHCP_active` - DHCP server (yes/no)
- `DNS_active` - DNS service (yes/no)
- `DNS_value` - DNS server IP address
- `def_route_active` - Default route (yes/no)
- `def_route_val` - Default gateway IP
- `master_IP_size` - Master IP pool size
- `client_req_size` - Client requested IP size
- `master_down_IP` - FDD master down IP

### Available `show`/`display` parameters:
- `config` - Current configuration
- `tasks` - FreeRTOS task list
- `memory` - Memory usage
- `buffers` or `static` - Radio -> LAN packet store: backend (external SRAM or internal fallback), free slots, Ethernet TX queue fill, drop counters, slowest SRAM access, LIDs being reassembled, packet waiting for ARP
- `dhcp` or `DHCP_ARP` - DHCP/ARP table

## Examples

### Basic Configuration
```
> set callsign STATION1
Callsign set to STATION1
CLI@OH1CALL> set network_id 5
Network ID set to 5
CLI@OH1CALL> set frequency 437.000
Frequency set to 437.000 MHz
CLI@OH1CALL> set is_master yes
Master mode enabled
CLI@OH1CALL> radio on
Radio is now ON.
CLI@OH1CALL> save
Configuration save not yet implemented.
CLI@OH1CALL> 
```

### Monitoring
```
> status
Modem Status:
  Mode: Master
  Radio: ON
  Client ID: 0
  Connection: Connected
  Telnet Sessions: 5
  Commands: 42
  Uptime: 3600 sec
CLI@OH1CALL> who
Master/Client Information:
  Mode: MASTER
  Client[0]: STATION1
  Client[1]: STATION2
CLI@OH1CALL> show dhcp
DHCP/ARP Entries:
  [0] 192.168.1.10  STATION1
  [1] 192.168.1.11  STATION2
CLI@OH1CALL>
```

### Troubleshooting
```
> show tasks
FreeRTOS Tasks (10):
  RadioISR        Pri:5 Stack:128
  RadioProc       Pri:4 Stack:256
  ...
CLI@OH1CALL> show memory
Memory Usage:
  Heap Free: 8192 bytes
  Heap Min:  7456 bytes
  RAM Used:  64648 / 65536 (98.9%)
CLI@OH1CALL> show buffers
Packet store: external SRAM, 32 slots x 1600 B
  Free: 31 (lowest 27)  Ethernet TX queue: 0 of 8
  Dropped: no slot 0, queue full 0, SRAM I/O error 0
  Slowest SRAM access: 410 us
  Reassembling: LID2(slot 0, 3 ms)
CLI@OH1CALL> show config
Configuration:
  Network ID: 5
  Frequency: 437.000 MHz
  Mode: Master
  Modulation: 22
  Radio State: ON
CLI@OH1CALL>
```

## Implementation Details

- **Total Commands**: 18 fully functional commands
- **Flash Usage**: 52,396 bytes (19.9% of 256KB)
- **RAM Usage**: 64,648 bytes (98.9% of 64KB)
- **Code**: ~550 lines in task_telnet.c
- **Features**: Parameter validation, error messages, echo support, line editing

## Notes

- Configuration changes take effect immediately
- Use `save` command to persist changes (when implemented)
- Factory reset via `reset_to_default` clears all settings
- Session timeout: 5 minutes of inactivity
- All commands are case-sensitive
- Multiple aliases supported for common commands (show/display, exit/logout)
