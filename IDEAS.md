# Feature Ideas: Prioritised Roadmap

Analysis of firmware 1.15.0. It covers what the firmware does today, where the gaps are, and the additional
features that give the most value for the effort, each with an implementation plan.

## 1. Where the firmware stands

**Already solid:** TDMA master/client with timing advance, FEC, segmentation and reassembly for 7 clients, FDD
up/down, Ethernet bridge with proxy ARP, DHCP server, SNMP agent (7 client-side objects), telnet and serial CLI with
safe-apply `set`, web GUI (status, a subset of configuration, read-only console), `ping` over radio, flash config with
CRC and backup page, watchdog with per-task check-in, stack/heap monitor, packet store in external SRAM.

**Gaps that matter in the field:**

| Gap | Effect today |
|---|---|
| No persistent diagnostics | Faults and stack overflows print to the serial console and hang until the watchdog resets the unit. On a mast-mounted modem nobody sees them. Only the reset cause and the previous run's uptime survive. |
| No event history | Client connects, timeouts, NACKs and radio recalibrations are not recorded anywhere |
| Master has little per-client visibility | `who` shows callsign, IP and age. There are no per-client traffic counters, no history, and no client table in the web GUI or SNMP |
| No machine-readable monitoring of the master | The SNMP MIB covers client-side link values only. There is no metrics endpoint |
| No access control | Telnet and web have no password (Ethernet-side only, CSRF token for web) |
| No admission control | Any station with the right network ID and frequency can take one of the 7 client slots |
| Firmware update needs ST-LINK | No bootloader or network update path |
| No wall-clock time | Logs could only carry uptime |

### Resource budget (measured unless marked)

| Resource | Free |
|---|---|
| Flash (app region 258,048 B) | ~127 KB at `-Og` (130,928 B used); a `-Os` build is 117,700 B |
| FreeRTOS heap | ~9 KB after boot with external SRAM (estimate, check with `show memory`) |
| SRAM2 | ~3 KB |
| External SRAM | 60 KB at `0x11000–0x1FFFF` (packet store uses `0x01000–0x10FFF`) |
| W5500 sockets | socket 2 unused |
| W5500 buffers | **RX: 0 KB free** (16 KB all allocated, MACRAW has 8 KB); TX: 2 KB free |
| Flash config page | 2,048 B, 340 B used. New fields are appended as a v4 block (the pattern v3 established) |

The W5500 RX budget is the tightest constraint. Send-only UDP features (syslog, traps) are cheap. Anything that
receives (NTP, a new TCP service) has to take RX buffer from another socket.

## 2. Priority overview

Effort: S ≤ 1 day, M = 2–4 days, L > 1 week. Value is for operators of a multi-client network.

| # | Item | Value | Effort | Risk | Depends on |
|---|---|---|---|---|---|
| **P0** | **Prerequisite fixes** | | | | |
| 0.1 | Connect-ACK 1-byte stack overflow | bug | S | low | – |
| 0.2 | SNMP uninitialised length | bug | S | low | – |
| 0.3 | Release build profile + warnings gate | high | S | low | – |
| **P1** | **High value, low effort** | | | | |
| 1 | Crash capture across reset | high | S | low | – |
| 2 | Event log (external SRAM ring) | high | M | low | 1 (optional) |
| 3 | Per-client statistics on the master | high | M | low | – |
| 4 | `/metrics` and `/clients.json` endpoints | high | S | low | 3 |
| 5 | Config export/import | medium | S | low | – |
| **P2** | **Valuable, moderate effort** | | | | |
| 6 | Syslog forwarding | medium | S | low | 2 |
| 7 | Management access control | high | M | medium | – |
| 8 | Callsign allowlist on the master | medium | M | medium | – |
| 9 | `show tdma`: slots and airtime | medium | S | low | – |
| 10 | SNMP: master-side client table and traps | medium | M | low | 3 |
| **P3** | **Larger or riskier** | | | | |
| 11 | Channel scan (`radio scan`) | medium | M | medium | – |
| 12 | Wall-clock time (SNTP / browser) | low–medium | M | low | 2 |
| 13 | Firmware update over the network | high | L | **high** | 0.3 |
| 14 | Downlink fair queueing, SPI3 DMA | situational | M–L | medium | see RAM-USAGE.md §6.7–6.8 |

Recommended order: 0.1 → 0.2 → 0.3 → 1 → 3 → 4 → 2 → 5 → 9 → 6 → 7 → 8 → 10, then P3 as needed.
Items 1, 3 and 4 together give a master operator real visibility at little cost.

---

## P0: Prerequisite fixes

### 0.1 Connect-ACK overflows `raw_answer` by one byte

`Signaling_ConnectReqProcess()` ([task_signaling.c:438](Application/Tasks/task_signaling.c#L438)) declares
`uint8_t raw_answer[60]`, writes the DNS address at offsets 57–60 and sends 61 bytes. The write past the end hits
the signaling task's stack, and the last byte sent is whatever is next on the stack. The original had the same bug
with a static buffer. The size byte says 59 (that is, 61 total), so the on-air format is right and only the buffer
is too small.

- **Fix:** `uint8_t raw_answer[61];`. The on-air bytes do not change.
- **Validation:** a `-Os` build stops warning (`-Warray-bounds`). A client still connects and receives DNS.
- **Version:** subminor.

### 0.2 SNMP response uses an uninitialised length

In [task_snmp.c:562](Application/Tasks/task_snmp.c#L562), `GetEntry()` returns `INVALID_ENTRY_ID` early without
setting `*len`. The caller then advances `response_msg.index` by that garbage value and can write past
`response_msg`.

- **Fix:** initialise `len = 0` and treat a non-zero return from `GetEntry()` as `noSuchName`/error status instead
  of building a value.
- **Validation:** `snmpget` on a valid and an invalid OID. The response stays well-formed.

### 0.3 Release build profile and warnings gate

The default build is `-Og -g`. A `-Os` build is 13 KB smaller (117,700 B) and found both bugs above. Add:
- `make release` (`OPT=-Os DEBUG=0 BUILD_DIR=build-release`)
- `make check`: builds both profiles with `-Werror` for application code (not vendor HAL/FreeRTOS)

The 117,700 B release image is also what makes item 13 (network update) feasible, because it fits in the external
SRAM staging area.

---

## P1: High value, low effort

### 1. Crash capture across reset

**Why:** field units fault or overflow a stack silently. The watchdog resets them about 4 s later and the cause is
lost.

**Design:**
- Extend the existing `.noinit` breadcrumb (`g_noinit_magic`, `g_noinit_uptime_ms` in
  `stm32l4xx_hal_timebase_tim.c`) with a `CrashRecord_t` (~64 B, `.noinit`, magic + CRC):
  type (HardFault/MemManage/BusFault/UsageFault/StackOverflow/Error_Handler/assert), PC, LR, SP, CFSR, HFSR, BFAR,
  MMFAR, task name (16 B), uptime, and a count of crashes since power-on.
- Write it in `Fault_Report()` ([stm32l4xx_it.c](Core/Src/stm32l4xx_it.c)), `vApplicationStackOverflowHook()`,
  `Error_Handler()` and `configASSERT` (`vAssertCalled(file,line)`), **before** the serial dump. Then trigger an
  immediate `NVIC_SystemReset()` instead of waiting 4 s for the watchdog. The stack-overflow hook's `__BKPT` loop
  should also reset when no debugger is attached (`CoreDebug->DHCSR & C_DEBUGEN`).
- At boot, `main.c` prints the record next to the existing reset-cause line and passes it to the event log (item 2).
  It then keeps it for `show crash` until `crash clear`.

**Files:** `Core/Src/stm32l4xx_it.c`, `Core/Src/main.c`, `Core/Src/stm32l4xx_hal_timebase_tim.c` (or a new
`Application/Common/crashlog.{c,h}`), `cli_commands.c` (`show crash`, `crash clear`), docs.

**Resources:** ~64 B RAM (`.noinit`), ~1.5 KB flash.

**Validation:** add a debug-only CLI command, `debug fault null|stack|assert` (behind a build flag), that triggers
each fault type. After the reset, `show crash` must match the fault.

**Version:** minor.

### 2. Event log

**Why:** a history of what happened, with times, is the first thing an operator needs when a client "drops now and
then".

**Design:**
- **Record:** 32 B fixed: `uptime_ms u32 | code u16 | lid u8 | flags u8 | arg0 u32 | arg1 u32 | text[16]`
  (callsign or short tag). Each code maps to a format string in flash, so records stay small and the rendering is
  readable.
- **Storage:** external SRAM ring at `0x19000–0x1CFFF` (16 KB, **512 records**), the region RAM-USAGE.md §6.3
  reserved. With no external SRAM, an internal ring of 32 records (1 KB of heap).
- **Producers anywhere:** `EventLog_Add()` writes into a small lock-free **internal staging ring** (16 records,
  ISR-safe, a critical section for the index). The Monitor task drains it into the SRAM ring every second. The
  external SRAM needs `xSPI3Mutex`, so it can never be written from an ISR directly. A full staging ring increments
  `events_lost`.
- **Events, first set:**
  - boot (reset cause, previous uptime, crash record)
  - client connect, disconnect and timeout (LID, callsign, IP)
  - connect NACK (reason, callsign)
  - radio on/off, recalibration (temperature)
  - config save and factory reset
  - packet-store drops (rate-limited: one summary per minute)
  - ext SRAM I/O error, watchdog "task late" warning, stack low-water warning

**Interfaces:** `show log [n]` (newest first, default 20, streamed line by line through `ctx->output_func` because the
response buffer is 512 B), `log clear`, a web "Log" tab via `/api/show?c=show log 50`.

**Files:** new `Application/Common/event_log.{c,h}`, hooks in `task_signaling.c` (`ConnectReqProcess`,
`DisconnectReqProcess`, the timeout loop at the end of the periodic call), `radio_core.c`, `config_flash.c`,
`task_monitor.c` (drain), `cli_commands.c`, `task_http.c` (allowlist the read-only command), docs.

**Resources:** ~1.5 KB flash, ~600 B internal RAM (staging + state), 16 KB external SRAM.

**Validation:** connect and disconnect a client, power-cycle, then check `show log`. Flood events from a test loop
to confirm `events_lost` counts and nothing blocks.

**Version:** minor.

### 3. Per-client statistics on the master

**Why:** the master is where problems are diagnosed. Today it cannot answer "which client is using the channel" or
"whose link is degrading".

**Design:**
- `ClientStats_t` per LID (~40 B × 7 = 280 B):
  - `up_pkts`, `up_bytes` (reassembled IPv4 from the client)
  - `down_pkts`, `down_bytes` (`Radio_SegmentAndPush` with that `client_addr`)
  - `reasm_errors` (continuity errors), `connect_time`, `reconnects`
  - RSSI/BER min/max since connect (the averages already exist in `G_radio_addr_table_RSSI/BER`, the TA in
    `TDMA_table_TA`)
- **Counters are updated where the data already passes:**
  - `ForwardIPv4Packet()` and the continuity-error branch (`task_radio_combined.c`)
  - `Radio_SegmentAndPush()` (downlink)
  - `Signaling_ConnectReqProcess()` (reset on new connect, `reconnects++` on re-connect of a known callsign)
- **Optional history in external SRAM** (`0x1D000`, 12 KB spare): one RSSI/BER/traffic sample per client per minute
  for 4 h (7 × 240 × 8 B = 13.4 KB, so trim to 3 h). It feeds sparklines in the web GUI.
- **Single writer per field** (Radio task for uplink, Ethernet/Signaling tasks for downlink). Readers take a
  snapshot; 32-bit counters are atomic on the M4.

**Interfaces:**
- `show clients` (alias `who -v`): one block per client, streamed: callsign, ID, IP range, connected for,
  up/down packets and bytes, RSSI/BER now/min/max, TA (distance km), fast/slow slot.
- Web: a client table on the status page when the modem is master (from `/clients.json`, item 4).

**Files:** new `Application/Common/client_stats.{c,h}`, hooks as above, `cli_commands.c`, `task_http.c`, docs.

**Resources:** ~300 B RAM, ~2 KB flash (+ the optional 12 KB of external SRAM for history).

**Validation:** `iperf` from two clients. The counters must match the byte counts within the segmentation overhead.
A forced disconnect/reconnect increments `reconnects`.

**Version:** minor.

### 4. `/metrics` (Prometheus) and `/clients.json`

**Why:** lets operators plug the master into existing monitoring (Prometheus/Grafana, or Zabbix/LibreNMS via HTTP
agent) with no SNMP MIB work.

**Design:**
- `GET /metrics`, text exposition format, **streamed** with the same capture mechanism `/api/show` uses
  (`json_buf` is only 576 B):
  - `npr_uptime_seconds`, `npr_temperature_celsius`, `npr_radio_on`, `npr_heap_free_bytes`
  - `npr_radio_rx_frames_total`, `npr_radio_tx_frames_total`, `npr_radio_rx_dropped_total`,
    `npr_tx_fifo_dropped_total`, `npr_tx_slot_skipped_total`
  - `npr_pktstore_free_slots`, `npr_pktstore_drops_total{reason=…}`
  - per client: `npr_client_up_bytes_total{callsign="…",id="…"}`, `npr_client_rssi_dbm{…}`, `npr_client_ber{…}`,
    `npr_client_ta_km{…}`
  - on a client modem: `npr_link_state`, downlink RSSI/BER
- `GET /clients.json`: an array of the item 3 records, used by the web GUI client table.
- Both are read-only and need no CSRF token. The Ethernet-side-only reachability is unchanged.

**Files:** `task_http.c` (routes + generators), the web page's JS for the table, `docs/WEB_GUI.md`.

**Resources:** ~3 KB flash, no new RAM (streams through the existing socket buffers).

**Validation:** `curl /metrics | promtool check metrics`. Scrape every 15 s for an hour while watching `show tasks`
for HTTP stack headroom.

**Version:** minor.

### 5. Config export/import

**Why:** replacing or cloning a modem today means retyping about 20 `set` commands.

**Design:**
- `show config script` prints the configuration as `set <param> <value>` lines in an order that applies cleanly:
  identity → LAN → radio, with `save` last. It is generated from the same globals `Config_CopyFromGlobals()` reads.
- Import needs no new parser: paste the script into telnet/serial. In the web GUI, a textarea sends each line through
  the existing `/api/cmd` allowlist (`set …`, `save`) and shows each line's result. It stops at the first error.
- A "Download config" button saves `npr70-<callsign>.txt` from `/api/show?c=show config script`.
- The MAC LS bytes are excluded, because they are per-unit identity.

**Files:** `cli_commands.c`, `task_http.c` (allow the new `show` variant, plus textarea JS), docs.

**Resources:** ~1.5 KB flash.

**Validation:** export from unit A, factory-reset unit B, import, then compare `show config`.

**Version:** minor.

---

## P2: Valuable, moderate effort

### 6. Syslog forwarding

**Design:**
- Socket 2 becomes a **send-only UDP** socket. Set `tx_kb[2] = 2` in `W5500_ConfigureAppSockets()`; that uses the
  2 KB of free TX buffer. RX stays 0, the same pattern as the FDD socket 4.
- The Monitor task, when draining the event log (item 2), also sends each record as an RFC 3164 message
  (`<pri>NPR70 <callsign>: <text>`) to `syslog_IP:514`.
- Rate limit: ≤ 10 messages/s, drop and count beyond that.
- **Config:** `set syslog_IP <ip|0>` stored in the **v4** block appended after the v3 extension (follow the
  `CONFIG_V2_SIZE` pattern: a `CONFIG_V3_SIZE` constant, a version-dependent CRC length, defaults when loading
  older images).

**Resources:** ~1 KB flash, 2 KB W5500 TX buffer, 4 B config.

**Validation:** `nc -ul 514` on the LAN. Then connect, disconnect and reboot and watch the messages.

### 7. Management access control

**Why:** anyone on the LAN (or routed to it) can reconfigure or reboot the modem.

**Design:**
- **Password:** `set password <pw>` / `set password none`. Store `salt[8] + SHA-256(salt‖pw)` truncated to 16 B in
  the v4 config block. An erased block (all 0xFF) means no password, so existing units behave exactly as before.
  SHA-256 adds ~2 KB flash.
- **Telnet:** a `Password:` prompt before the CLI. Three failures close the connection, with a 2 s delay after each
  failure.
- **Web:** HTTP Basic authentication on `/config.json` and `/api/cmd` (the browser handles the prompt, and the
  single-page JS needs no change). The status page and `/metrics` stay open unless `set web_auth all`. The CSRF
  token stays.
- **Serial console stays open:** physical access is the recovery path (`set password none`).
- **Optional `set mgmt_local_only yes`:** telnet and web accept only peers inside the modem's own subnet, which
  ignores the default-route reachability.
- **Be honest in the docs:** telnet and HTTP are cleartext, so this protects against casual misuse on the LAN, not
  against an on-path attacker.

**Files:** new `Application/Common/sha256.{c,h}` (or a small public-domain implementation), `task_telnet.c`,
`task_http.c`, `cli_commands.c` (new `set` parameters, hidden in `show config`), `config_flash.{c,h}` (v4), docs.

**Risk:** a lockout. Mitigated by the open serial console and `reset_to_default`.

**Validation:**
- password on: telnet and web refuse wrong credentials and accept the right one
- `set password none` on serial restores open access
- a v3 config loads with no password

### 8. Callsign allowlist on the master

**Why:** with only 7 slots, an unknown or misconfigured station can occupy one, and with a wrong IP size it can
exhaust the pool.

**Design:**
- `set allow_list on|off`, `allow add <callsign>`, `allow del <callsign>`, `show allow`.
- Up to 16 entries × 16 B = 256 B in the v4 config block.
- In `Signaling_ConnectReqProcess()`: if the list is on and the callsign is not in it, send a NACK with a new reason
  code `0x04` (not allowed).
  - Compatible: both this firmware and the original client only store the reason byte and enter the "rejected"
    state (`Signaling_ConnectNACKProcess` / `signaling_connect_NACK_process`), so a new code is safe. Show it in
    the client's `status` as "not allowed".
  - Log it (item 2) and count it.
- **Reservations already exist:** the persisted address table re-uses a known callsign's ID and IP range. Document
  that and add `who forget <callsign>` to clear an entry.

**Risk:** a wrong list locks out legitimate clients. Default off; `show allow` is printed in `show config`.

**Validation:** a client not on the list is refused with reason 4. Adding it lets it connect without a reboot.

### 9. `show tdma`: slot allocation and airtime

**Why:** throughput tuning ("why is client 3 slow?") needs the allocator's view, which today is only in static
arrays in `task_tdma.c`.

**Design:**
- Add a snapshot accessor in `task_tdma.c` that copies `TDMA_table_slots/offset/is_fast/uplink_st`,
  `master_allocated_slots` and `TDMA_offset_multi_frame` under a critical section.
- **Master output:** per client: fast/slow, slots this frame, offset (µs), TA, uplink queue need. Master downlink
  slots and FIFO depth. Airtime: TX burst time / frame time, averaged over 10 s from `radio_stats.tx_frames` and
  `time_max_TX_burst`.
- **Client output:** own offset, slot length, multi-frame ID/mask, `slave_alloc_RX_age`, `tx_slot_skipped`.
- Also expose it in the web Console tab.

**Resources:** ~1 KB flash.

**Validation:** compare against a decoded allocation frame. Load one client and watch its slots grow.

### 10. SNMP: master-side client table and traps

**Design:**
- **MIB additions** (`NPR-70.mib` + agent):
  - scalars: uptime, firmware version, radio state, temperature, mode
  - `npr70ClientTable`, indexed by client ID 1–7: callsign, IP start, IP size, RSSI up, BER up, TA, up/down
    octets (item 3)
- The agent's OID table is flat today. Add a table walker for `GET_NEXT` over `(column, index)`, and check that the
  existing `GET_NEXT` handling copes with multi-instance OIDs.
- **Traps:** send SNMPv1 traps (link up/down for clients, coldStart) from socket 5 to `trap_IP:162`. A UDP socket can
  send to another port, so no new socket is needed. `set trap_IP` goes in the v4 config block.

**Effort note:** the walk logic is the risky part. Test with `snmpwalk` against net-snmp, then with LibreNMS.

---

## P3: Larger or riskier

### 11. Channel scan (`radio scan`)

**Design:**
- `radio scan <start MHz> <stop MHz> <step kHz>` (master or client, radio taken off TDMA for the duration, refused
  while clients are connected unless `force`).
- The TDMA/housekeeping task owns the Si4463, so the CLI posts a request. That task:
  - stops TDMA (`Radio_OffIfNecessary`)
  - for each step: sets RX frequency, dwells about 30 ms, and samples `GET_MODEM_STATUS` current RSSI about 10 times
    (keeping avg and max)
  - restores the configuration (`Radio_RestartIfNecessary`)
- Results go into a 128-entry table (external SRAM or heap), printed as a text bar chart. The web shows a simple SVG
  chart.

**Risk:** radio state restore. Reuse the existing safe-apply paths and test radio on/off transitions around a scan.

### 12. Wall-clock time

Options, cheapest first:
1. **Browser time:** the web GUI posts `Date.now()` once per page load (`/api/cmd` → `time set <epoch>`). Zero
   sockets, but only when someone opens the page.
2. **SNTP client** on socket 2 (shared with syslog: UDP can send to 514 and 123 and receive the NTP reply). This needs
   1 KB of W5500 RX: take it from telnet (2 → 1 KB is enough for line input). Poll hourly. `set ntp_IP`.
3. **Master → clients:** an optional signaling field carrying epoch seconds. Skip it unless clients need the time,
   because original clients would ignore it anyway.

Use it to timestamp event log entries (store `epoch_at_boot`, keep records in uptime) and syslog messages.

### 13. Firmware update over the network

**Why:** updating needs ST-LINK and a site visit.

**Constraint analysis:**
- Flash holds one image only: 252 KB app region, a 118–131 KB image, and no room for an A/B pair plus a
  bootloader.
- The external SRAM (128 KB) can stage an image of **≤ 124 KB**. The `-Os` build (117,700 B) fits, the `-Og` build
  (130,928 B) does not, so this **requires 0.3**.

**Design:**
- **Package:** `make fwpkg` appends a 32 B header (magic, version, length, CRC32 of the image, target ID) to the
  release `.bin`.
- **Upload:** `POST /api/fw` (authenticated: item 7 is a hard prerequisite). It is streamed through the 1 KB HTTP
  socket buffer into external SRAM at `0x00000` while the packet store is suspended (radio off, store drained).
  Then verify the header, length and CRC by reading back from SRAM.
- **Commit:** a `__RAM_FUNC` programmer (copied to SRAM1 and run with interrupts off):
  - erases app pages 0–N and programs them from external SRAM over direct-register SPI3 (no HAL, no mutex)
  - refreshes the IWDG (`IWDG->KR = 0xAAAA`) between pages
  - verifies the flash CRC, then calls `NVIC_SystemReset()`

  Erase plus program is about 3 s for 120 KB, inside the 4 s watchdog window with refreshes.
- **Recovery:** power loss during the ~3 s commit bricks the unit until ST-LINK. Document it, require a typed
  confirmation, and refuse when the image's target ID or minimum config version doesn't match.

**Risk:** high, and it is irreversible on failure. Do this last, only after item 7, and with a long test campaign on
a bench unit (including pulling power mid-commit, to confirm the ST-LINK recovery procedure).

### 14. Downlink fair queueing and SPI3 DMA

Already planned in RAM-USAGE.md §6.7 (external TX staging with per-destination queues) and §6.8 (SPI3 DMA). Pick them
up only when items 3 and 9 show a measured need: one client starving others on the downlink, or high CPU in the SPI
paths.

---

## Not recommended (for now)

| Idea | Why not |
|---|---|
| More than 7 clients | Needs a TDMA multi-frame redesign (RAM-USAGE.md §3.1), and air time per client shrinks. Revisit only with a real deployment need |
| Adaptive modulation / power control | Changes the on-air protocol and breaks interoperability with original NPR-70 units |
| MQTT client | Needs a TCP client socket and RX buffer the W5500 does not have; `/metrics` + syslog cover the monitoring need |
| TLS for web/telnet | No RAM or flash budget for a TLS stack on this MCU; use access control (item 7) and a trusted LAN |
| IPv6 | The whole radio addressing and DHCP model is IPv4. Large effort for little use in this network type |

## Cross-cutting rules for all items

- **Config growth:** append version blocks (v4, v5 …) after the previous layout and never move fields. Choose the CRC
  length by version, and default the new fields when loading older images (as config v3 does).
- **Ownership:**
  - the external SRAM only from task context
  - ISR producers go through internal staging (item 2)
  - the Si4463 only from its owning task (items 9 and 11 use accessors or requests)
- **Observability:** every new drop or refusal path gets a counter, visible in `show …` and `/metrics`.
- **Docs:** each item updates TELNET_COMMANDS.md and WEB_GUI.md and, where relevant, CONFIGURATION.md and
  ARCHITECTURE.md. Bump the version as AGENTS.md requires: P0 items are subminor, new features are minor.
- **Validation:** `make check` (both profiles, warnings as errors for app code), then the per-item hardware tests
  above.
