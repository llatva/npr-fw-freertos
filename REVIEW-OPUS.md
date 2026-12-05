# NPR-70 FreeRTOS Port — Open Review Items

**Reference:** `ORIG-sources/` (mbed NPR70 firmware, `2020_05_16-hzb-20250618`)
**Status:** firmware v1.11.2. This file lists only what is still open. The full review (P0-P3 findings, conformance matrix, architecture recommendation) and the fixes for everything else are in git history (`git log -- REVIEW-OPUS.md`, last full version before this trim).

All five original work-order items (bring-up blockers, radio core, Ethernet bridging, config/identity, robustness) are implemented and build warning-free. **None of it has run on hardware yet**, so §2 is the real remaining work.

Closed without further code: **P1-13** (signaling now handled in one task, v1.11.1); **P2-9** (2 m band: not needed); **P2-2** (external-SRAM TX spill: the reference build has it switched off, `EXT_SRAM_USAGE` is undefined and `ext_SRAM_periodic_call` is commented out, and the original's real TX buffer is 128×128 B = 16 KB internal; the port has 6 KB because SRAM2/heap have no room for more, which allows roughly 9 frames of normal traffic before admission stops. Revisit only if TX queue drops show up in `radio diag`).

**Re-review 2026-12-05 (radio and networking vs. `ORIG-sources`):** These were re-checked line by line and found to be protocol-equivalent: `SI4463_RX_IT`/`HW_TX_IT`, `prepa_TX_1/2`, `decide_new_TX_or_not`, `TX_new_frame`, `TX_to_RX_transition`, `RX_timeout`, the TX purge, all of `TDMA.cpp` (byte elaboration, TA filter, master allocation, slow slots, discovery slot, slave alloc parsing, slave timeout), `radio_RX_FIFO_dequeue`/`segment_and_push`/FEC, the signaling state machine and timeouts, and `IPv4_to_radio`/`IPv4_from_radio`/`lookfor_client_ID_from_IP`. That pass produced R2-1 to R2-9. All except R2-2 were fixed in **v1.11.2** (build-tested only):
- **R2-1:** the temperature is sampled at the TX→RX transition (ISR domain, as the original). The FDD-up master gets a simulated TX→RX transition every 30 s; a radio that is off or an idle master is sampled directly. A failed recalibration resets the unit. Kept on purpose: recalibration still goes radio off → configure → on (≥150 ms, TX queue flushed, as the original `RADIO_on`), because `Radio_ConfigureAll()` blocks and cannot run in the ISR. It only happens on a >14 °C drift.
- **R2-3:** the W5500 gateway register uses the original condition (master + default route + `telnet_routed`, otherwise 0). `set telnet_routed` / `set is_master` re-apply it.
- **R2-4:** decided to keep auto-negotiation (the original's forced 10 Mb full duplex mismatches against auto-negotiating switches). After an IP/netmask change of an already configured unit, the PHY is held down for 2 s (DHCP/ARP task, non-blocking).
- **R2-5:** all 8 socket buffers are sized before any socket opens (unused sockets 0, totals 14 KB RX / 12 KB TX).
- **R2-6:** Si4463 bring-up makes 3 attempts, then reboots after 5 s unless the serial console saw input.
- **R2-7:** the ARP hold buffer expires after 1 s.
- **R2-8:** a client burst whose computed delay is ≥ one TDMA frame (deadline already passed) is skipped and counted (`radio diag`: late slots skipped).
- **R2-9 (new, found while fixing R2-3):** the W5500 MAC/IP/netmask/gateway were never written at boot, only after a CLI `set` or a LAN update from the master that differed from flash. Telnet, SNMP and the DHCP server therefore ran with IP 0.0.0.0 after every reboot. The Ethernet task now applies them before opening the sockets.

---

## 1. Open code findings

| ID | Finding | Location | Next step |
|---|---|---|---|
| **P1-11** | `RADIO_ADDR_TABLE_SIZE = 4` (original 7). A port master accepts only 4 clients; NACK reason 3 sooner; slow-slot group 2 (IDs 4-6) never exists. Interop is fine as long as a port **client** never gets ID ≥ 4 written into a 4-entry table (`Signaling_WhoisInterpret` guards it). | `app_common.h:34` | Restore 7 once the per-client 1600 B heap buffers are gone (reassembly can share a pool). |
| P3-10 | `ORIG-sources` contains local debug edits (it is not pristine upstream). | `ORIG-sources/L1L2_radio.cpp:26,510-520`, `main.cpp:42,122-126` | Restore an untouched upstream copy so future diffs are trustworthy. |
| — | `G_downlink_bandwidth_temp` / `G_uplink_bandwidth_temp` counters (shown by `status` in the original) are not ported. | — | Add if the bandwidth readout is wanted. |
| **R2-2** (P2) | **FDD-down injection races the radio ISR.** `Radio_InjectRawFrame()` (Ethernet task) updates `RX_FIFO_WR_point` and then `RX_FIFO_last_received` with no `Radio_Lock()`. On the FDD-down master, `prepa_tx_2()` runs every frame and rewinds `RX_FIFO_WR_point = RX_FIFO_last_received`. If it lands between the two stores, the next injection overwrites unread data and `last_received` can move backwards, so the dequeue stalls. `rx_it()` also writes `RX_FIFO_WR_point` if the chip receives anything on its RX channel, and a half-received radio frame would be committed together with the injected one. (The original memcpy'd over the FIFO and dequeued synchronously, so it had no window.) | `task_radio_combined.c:351-369` | Wrap the body in `Radio_Lock()/Radio_Unlock()`, and drop the injection (count it) when `RX_size_remaining != 0`. Better still: on `master_FDD == 1`, set `rx_discard` / don't commit radio RX at all, since the uplink is handled by the FDD-up master. |

---

## 2. Implemented but not validated on hardware

Everything below was build-tested only (plus a host-side FEC encode/ring/decode test). Each item is a likely place for the first bugs.

- **RF link (v1.9.0):** Si4463 configuration and frequency/VCO hops, sync word, burst TX with FIFO refill, RX FIFO parsing (+90 offset), TDMA slot timing (TIM2 compare channels, `prepa_TX_1/2`, `decide_new_TX_or_not`), TA measurement, slow/fast slots, discovery slot `0x7E`.
- **LAN bridge (v1.10.0):** MACRAW frame reading with length prefix, ARP proxy/learning/request, radio→LAN header rewrite and the one-packet ARP hold buffer.
- **Config (v1.10.0):** v1→v2 config migration, MAC derived from the chip UID, radio stopped/restarted around flash saves (check that a save while linked does not drop the link for long).
- **Signaling queue (v1.11.1):** frames from the radio task are handled by the signaling task; check CONNECT/ACK timing and `show tasks` heap/stack headroom (new 1.1 KB queue, 320-word stack).
- **Re-review fixes (v1.11.2):** telnet/SNMP/DHCP reachable right after boot (R2-9), the gateway with `telnet_routed` on/off, the 2 s link bounce after `set modem_IP`, temperature samples at burst end (`radio diag` temperature updates every ~30 s while linked), FDD-up master receiver re-arm, and boot with the Si4463 held in reset (reboot after 5 s, stays up on a key press).
- **Robustness (v1.11.0):**
  - **Watchdog:** a task that blocks for more than 2 s now resets the unit.
  - **Clock:** LSE/MSI-PLL needs the 32.768 kHz crystal on the NPR-70 board (the boot banner reports whether it locked).
  - Interrupt-driven serial CLI, SNMP parser bounds checks, DHCP polling at 100 ms, FDD-up UDP forwarding.

---

## 3. Validation plan

- **Bench, no RF (attenuated coax + 60 dB pad, or dummy loads plus sniffer):**
  1. One mbed NPR-70 as master and one port unit as client. Then swap roles. Pass criteria: CONNECT/ACK, WHOIS table on both sides, stable TA (`who` shows TA within ±20 µs between refreshes), ping 1400 B both ways, `iperf` UDP at nominal rate for mod 22/24 without FEC errors.
  2. Scope PA9 (PTT) vs. nIRQ vs. the RF envelope (diode detector): check the master burst start relative to `prepa_TX_1`, the client burst start at `top + offset`, and that the burst never exceeds `time_max_TX_burst`.
  3. Two clients plus one master: the slow/fast slot transition after ~32 idle frames, and the discovery slot (`0x7E`) admits a third client.
- **LAN side:** ping and ARP across the bridge in both directions (client→LAN host, LAN host→client, client→client through the master), including the first-packet ARP hold; FDD down/up pair if used.
- **Stress:** run for 1 h+ with >64 KiB RX, oversize SNMP/telnet input, a LAN broadcast storm (MACRAW parsing), a reboot loop to check config persistence and the MAC, and repeated `save` while linked.
- **RTOS health:** log `uxTaskGetStackHighWaterMark` and `xPortGetMinimumEverFreeHeapSize` in `show tasks`. Assert that `configCHECK_FOR_STACK_OVERFLOW` never trips. The telnet task stack (144 words) is tight for CLI commands that call `Radio_On`/`Radio_TxTest`; raise it if it overflows.
- **Watchdog/clock:** confirm no spurious IWDG resets during Si4463 bring-up and flash saves, and that the banner says "locked to LSE".
