# NPR-70 FreeRTOS Port — Open Review Items

**Reference:** `ORIG-sources/` (mbed NPR70 firmware, `2020_05_16-hzb-20250618`)
**Status:** firmware v1.11.1. This file lists only what is still open. The full review (P0-P3 findings, conformance matrix, architecture recommendation) and the fixes for everything else are in git history (`git log -- REVIEW-OPUS.md`, last full version before this trim).

All five original work-order items (bring-up blockers, radio core, Ethernet bridging, config/identity, robustness) are implemented and build warning-free. **None of it has run on hardware yet**, so §2 is the real remaining work.

Closed without further code: **P1-13** (signaling now handled in one task, v1.11.1); **P2-9** (2 m band: not needed); **P2-2** (external-SRAM TX spill: the reference build has it switched off, `EXT_SRAM_USAGE` is undefined and `ext_SRAM_periodic_call` is commented out, and the original's real TX buffer is 128×128 B = 16 KB internal; the port has 6 KB because SRAM2/heap have no room for more, which allows roughly 9 frames of normal traffic before admission stops. Revisit only if TX queue drops show up in `radio diag`).

---

## 1. Open code findings

| ID | Finding | Location | Next step |
|---|---|---|---|
| **P1-11** | `RADIO_ADDR_TABLE_SIZE = 4` (original 7). A port master accepts only 4 clients; NACK reason 3 sooner; slow-slot group 2 (IDs 4-6) never exists. Interop is fine as long as a port **client** never gets ID ≥ 4 written into a 4-entry table (`Signaling_WhoisInterpret` guards it). | `app_common.h:34` | Restore 7 once the per-client 1600 B heap buffers are gone (reassembly can share a pool). |
| P3-10 | `ORIG-sources` contains local debug edits (it is not pristine upstream). | `ORIG-sources/L1L2_radio.cpp:26,510-520`, `main.cpp:42,122-126` | Restore an untouched upstream copy so future diffs are trustworthy. |
| — | `G_downlink_bandwidth_temp` / `G_uplink_bandwidth_temp` counters (shown by `status` in the original) are not ported. | — | Add if the bandwidth readout is wanted. |

---

## 2. Implemented but not validated on hardware

Everything below was build-tested only (plus a host-side FEC encode/ring/decode test). Each item is a likely place for the first bugs.

- **RF link (v1.9.0):** Si4463 configuration and frequency/VCO hops, sync word, burst TX with FIFO refill, RX FIFO parsing (+90 offset), TDMA slot timing (TIM2 compare channels, `prepa_TX_1/2`, `decide_new_TX_or_not`), TA measurement, slow/fast slots, discovery slot `0x7E`.
- **LAN bridge (v1.10.0):** MACRAW frame reading with length prefix, ARP proxy/learning/request, radio→LAN header rewrite and the one-packet ARP hold buffer.
- **Config (v1.10.0):** v1→v2 config migration, MAC derived from the chip UID, radio stopped/restarted around flash saves (check that a save while linked does not drop the link for long).
- **Signaling queue (v1.11.1):** frames from the radio task are handled by the signaling task; check CONNECT/ACK timing and `show tasks` heap/stack headroom (new 1.1 KB queue, 320-word stack).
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
