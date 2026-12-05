# NPR-70 FreeRTOS Port — Protocol & Firmware Review

**Date:** 2026-12-05
**Baseline:** `main` @ `e94cfde` ("central versioning"), clean tree
**Reference:** `ORIG-sources/` (mbed NPR70 firmware, `2020_05_16-hzb-20250618`)
**Reviewer focus:** air-interface conformance (L1/L2, TDMA, signaling), Ethernet bridging, RTOS correctness, hardware bring-up

---

## 1. Executive summary

**Status update (v1.11.0): all five work-order items are done in code. Nothing has been validated on hardware yet (RF link, LAN bridge, watchdog, MSI/LSE clock); see §7. Remaining open: P2-2 (no external-SRAM TX spill), P2-9 (no 2 m band), P2-11 radio stop around saves is untested, P3-10 (ORIG-sources debug edits, reference tree only).**

**Verdict (at review time, `e94cfde`; items 1 and 2 since fixed, see the DONE notes below): the port can't currently put a frame on the air or receive one, and it can't interoperate with mbed NPR-70 nodes.**
`make build` passes (88 KB flash, 5 minor warnings), but a clean build says little about runtime here.

The port reproduces the original's **data formats** faithfully: FEC (4,3) interleave, segmenter byte, signaling TLVs, the WHOIS/CONNECT/ACK/NACK layouts and the TDMA allocation-frame layout all match byte for byte. What's missing or broken is the **machinery** that uses those formats. The mbed firmware is an interrupt-driven, time-scheduled TDMA radio. The port replaced it with a polled queue ("dequeue one frame every 5 ms, send it now"). As a result:

1. The Si4463 is **never configured**: no modem config, frequency, sync word or power, and RX is never started.
2. The Si4463 IRQ line is **never enabled in the NVIC** (EXTI0 is enabled instead of EXTI3). If it were enabled, the ISR would assert immediately.
3. `GET_INT_STATUS` is sent with `0xFF,0xFF`, which in Si446x semantics means "clear nothing". After the first IRQ, nIRQ stays low forever.
4. Frames on air have **no length byte**. Most of them also have **no or a wrong TDMA byte**, and they're sent with **zero preamble**, at arbitrary times, without PTT, and the radio never returns to RX.
5. On RX the **+90 length offset is missing**, so the FIFO parser desyncs on the first frame.
6. The Ethernet ingress path ignores the W5500 **MACRAW 2-byte header**, so no IPv4 or ARP is ever forwarded or answered. The egress path sends frames with an **all-zero Ethernet header**.
7. Several tasks **overflow their stacks** (measured with `-fstack-usage`).
8. Telnet and SNMP **self-deadlock**: they take a non-recursive mutex twice, the inner take times out, and the code then reads uninitialized data.

Most of these are mechanical to fix. The recommended route for the radio core (§5) is to **port `SI4463.cpp` / `L1L2_radio.cpp` / `TDMA.cpp` 1:1 as ISR-driven C**, with TIM2 compare channels standing in for mbed `Timeout`s. Keep FreeRTOS tasks for Ethernet, DHCP, SNMP, telnet and the CLI. Re-architecting TDMA around task polling is what broke it.

### Findings count

| Priority | Meaning | Count |
|---|---|---|
| **P0** | Blocker: no RF link, crash/hang, or total loss of a function | 17 |
| **P1** | Protocol non-conformance / interop break that will show once P0 is fixed | 14 |
| **P2** | Functional regression vs. original, robustness | 15 |
| **P3** | Hardening, cleanup, latent issues | 10 |

---

## 2. Method

- Read the full reference protocol core side by side with the port: `L1L2_radio.cpp`, `TDMA.cpp`, `signaling.cpp`, `SI4463.cpp` (state machine, config, frequency), `Eth_IPv4.cpp`, `DHCP_ARP.cpp` (structure), `config_flash.cpp`, `main.cpp`.
- Read the port's `Core/Src/*`, `Application/Tasks/*` (active ones per the Makefile), `Application/Radio`, `Application/Ethernet`, `Application/Memory`, `Application/Common`.
- Measured per-function stack usage: `arm-none-eabi-gcc -fstack-usage` with the project's flags.
- Built with `make build`: **PASS**.
- Not done: target hardware runtime and RF test. Every claim below comes from code inspection, cross-checked against the reference and the Si446x API semantics.

> **Note on the reference.** `ORIG-sources/` isn't pristine upstream. `L1L2_radio.cpp:26` includes `Application/Tasks/task_radio_processing.h`, `ethernet_buffer` was moved out, and `main.cpp` / `L1L2_radio.cpp` carry `printf("SRAM: ...")` debug lines. The protocol logic appears intact, but **restore an untouched upstream copy** (F4HDK NPR70 + hzb patches) so future diffs are trustworthy.

---

## 3. Protocol conformance matrix

| Element | Original | Port | Status |
|---|---|---|---|
| Air frame | `[len=size_w_FEC+1-90][TDMA byte][FEC payload]`, START_TX size = len+1+90 | Same layout for all producers (v1.9.0) | ✅ (v1.9.0, untested on air) |
| FEC (4,3) + XOR "CRC" | `FEC_encode2`/`FEC_decode` | `FEC_Encode`/`FEC_Decode`, identical math | ✅ |
| `size_w_FEC_compute` | `4*ceil(n/3)+4` | identical | ✅ |
| Parity tables | `parity_bit_elab/check` | identical | ✅ |
| RX length decode | `len + SI4463_offset_size(90)`, clamp 345 | `len + 90`, clamp 345 (ISR and reader) | ✅ (v1.9.0) |
| Segmentation (252 B, min 63, segmenter byte) | `segment_and_push` | `Radio_SegmentAndPush` (same layout, all-or-nothing admission) | ✅ (v1.9.0) |
| Reassembly (per-LID, 14 B header room) | yes | yes (heap buffers) | ✅ / bounds ❌ (P2) |
| TDMA byte | built at TX time by `TDMA_byte_elaboration(sync)`; master `0x40\|frame_nb`, client = uplink queue depth | built in `tx_new_frame()` | ✅ (v1.9.0) |
| TDMA allocation frame layout | ID, offset LSB/MSB (×10 µs), slots, multiframe | identical layout | ✅ |
| TDMA allocation *timing* | first frame of every master burst, `TDMA_top_measure()` at TX | same (`decide_new_TX_or_not`) | ✅ (v1.9.0) |
| Frame counter | +1 per sync frame | +1 per sync frame | ✅ (v1.9.0) |
| `TDMA_byte_RX_interp` (master learns needs; client learns top and schedules TX) | yes | `TDMA_ByteRxInterp` | ✅ (v1.9.0) |
| Client TX scheduling at `RX_time + offset` | `SI4463_prepa_TX_1_call.attach_us` | TIM2 CC1 (`Radio_SchedulePrepaTx1`) | ✅ (v1.9.0) |
| TA measurement | parity/sync checks, `measured_offset - 10*offset`, IIR filter, `0x7E` discovery | `TDMA_TA_MeasureSingleFrame` | ✅ (v1.9.0) |
| Timing constants per modulation | set in `SI4463_configure_from_XX` | `mod_table[]` in `radio_core.c` | ✅ (v1.9.0) |
| Signaling TLVs (0x01/05/06/07/0B/0C) | — | byte-exact | ✅ |
| Client connect state machine | — | ported, but boot state/ID wrong | ⚠️ P1 |
| Sync word per network ID | `hash_netID[ID]` → prop 0x11/0x03 | set in `configure_from_h()` | ✅ (v1.9.0) |
| Ethernet MACRAW RX | parse from `RX_data+2`, one frame per read | parse from `+0`; reads all of RSR at once | ❌ P0 |
| IPv4 radio→LAN | rewrite src MAC/ethertype, ARP lookup, hold-buffer, routing rules | none: zero header, no routing | ❌ P0 |
| ARP proxy / ARP client | proxy, reply learning, `ARP_client_request` | broken proxy (offsets), learning is dead code, no client request | ❌ P1 |
| Config persistence | `is_master`, MAC LS bytes, telnet, static IP… | `is_master` and MAC **not persisted**; MAC fixed `NFPR:00:01` | ❌ P1 |

---

## 4. Findings

Format: **ID — title.** Location, then evidence, impact and fix.

### P0 — Blockers

#### ✅ P0-1 — Si4463 never configured, tuned, or started
> **DONE v1.9.0:** Boot bring-up: `Radio_ConfigureAll()` (SDN 10/500/200 ms, per-modulation register table + TDMA constants, field-2 max, FIFO thresholds, sync word from network ID, PA power, TX/RX hop commands, `Radio_ComputeFreqParams()`, `set_frequency()`) runs from the TDMA housekeeping task, followed by `Radio_On(1,0,1)` when `radio_on_at_start`. `radio on` = `Radio_On(1,1,0)`, `radio off` = `Radio_Off(1)`; PHY `set` commands apply through `Radio_OffIfNecessary/RestartIfNecessary`. Register tables copied to `Application/Radio/SI4463_config/` (70 cm only; the 2 m tables are present but not built). *Not yet validated on hardware.*

- `Core/Src/main.c:351` calls only `SI4463_Init()`, which toggles CS/SDN. `SI4463_ConfigureFromArray`, `SI4463_SetPower`, frequency programming, `StartRx` and any `RADIO_on` equivalent have **no callers**. No `SI4463_config_*.h` exists outside `ORIG-sources`.
- `cli radio on` (`cli_commands.c:565`) only sets `CONF_radio.state_ON_OFF = 1`.
- **Impact:** the chip stays at power-on defaults. No modem config, no channel, no RX.
- **Fix:** port `SI4463_configure_all()` including the SDN pulse sequence (10/500/200 ms), `configure_from_XX` with its per-modulation constants (P1-9), `configure_from_h` extras (GLOBAL_CONFIG, field-2 max, FIFO thresholds, **sync word from network ID**, power), `RADIO_compute_freq_params()` (TX/RX `0x37`/`0x36` hop commands with `SI4463_NOUTDIV`, VCO_CNT) and `SI4463_set_frequency()`. Then port `RADIO_on/off/_if_necessary` and call `RADIO_on(1,1,0)` at boot when `radio_on_at_start`, as the original `main.cpp` does. Copy the `SI4463_config_*.h` headers into `Application/Radio/`.

#### ✅ P0-2 — Radio and W5500 EXTI lines never enabled in NVIC
> **DONE v1.8.2:** EXTI3 enabled (prio 5). W5500 INT is a plain polled input; EXTI9_5 left disabled until a consumer exists.

- `main.c:672-677` enables `EXTI0_IRQn`/`EXTI1_IRQn`. The pins are PA3 (EXTI3) and PA8 (EXTI9_5), and the handlers are `EXTI3_IRQHandler`/`EXTI9_5_IRQHandler` (`stm32l4xx_it.c:97,105`).
- **Fix:**
  ```c
  HAL_NVIC_SetPriority(EXTI3_IRQn, 5, 0);   HAL_NVIC_EnableIRQ(EXTI3_IRQn);
  /* W5500 is polled today; enable EXTI9_5 only once an ISR consumer exists */
  ```

#### ✅ P0-3 — GPIO map wrong: W5500 CS, LED_CONNECTED, PTT and FDD trigger
> **DONE v1.8.2:** PA11/PA12/PA9 outputs, PA10 input, initial levels set in `MX_GPIO_Init`. PTT is *driven* by the radio state machine (still open under P0-6/§5).

- `main.c:640,653` configures `W5500_CS_PIN` (PA11) and `LED_CONNECTED_PIN` (PA12) **on GPIOB**. `main.h:84,107` say GPIOA. PA11 is never made an output, so **W5500 CS floats** (SPI3 access is undefined; SRAM on the same bus can be corrupted by a selected W5500).
- `PTT_PA` (PA9) and `FDD_TRIG` (PA10) are **never configured or driven anywhere**. On the NPR-70 board PA9 keys the external PA, so the PA is never keyed.
- **Fix:** configure PA11/PA12/PA9 as PP outputs, set the initial levels the way `main.cpp:110-121` does (CS high, PTT low), and set PA10 as input for FDD. Drive PTT in `prepa_TX_1` (high) and `TX_to_RX_transition` (low), as in `SI4463.cpp:820,886`.

#### ✅ P0-4 — `GET_INT_STATUS` called with "clear nothing"
> **DONE v1.9.0:** All acknowledgements use the original's `~treated` masks via `si_clear_it()`; `si4463_driver.c` (with the `0xFF,0xFF` calls) was retired to `Application/archive/`. *Not yet validated on hardware.*

- `si4463_driver.c:584,612`, `task_radio_combined.c:169,185,194,229,236` call `SI4463_ClearInterrupts(ctx, 0xFF, 0xFF)`. In the Si446x API a **0** bit clears the pending flag and a 1 bit leaves it. The original uses `clear_IT(0,0)` or `~treated` (`SI4463.cpp:793-795,860,883`).
- **Impact:** nIRQ never de-asserts. With the falling-edge EXTI, **no second interrupt ever arrives**.
- **Fix:** `SI4463_ClearInterrupts(ctx, 0x00, 0x00)` for "clear all". Use `~mask` when acknowledging selectively (§5).

#### ✅ P0-5 — On-air frame format wrong (no length byte, wrong or missing TDMA byte)
> **DONE v1.9.0:** TX frames are stored and sent as `[timer][len][TDMA][FEC]`; `tx_new_frame()` fills the TDMA byte with `TDMA_ByteElaboration(sync)` and START_TX uses `len+1+90`. All producers (`Radio_SegmentAndPush`, `Signaling_FramePush`, `TDMA_MasterAllocation`, `TDMA_NULL_frame_init`) emit that layout. *Not yet validated on hardware.*

- TX writes `tx_pkt.data` straight to the FIFO and calls `StartTx(len)` (`task_radio_combined.c:263-276`). Producers:
  - `SegmentAndPush` → `[FEC]` only (`task_ethernet.c:586-591`)
  - `Signaling_FramePush` → `[0x00][FEC]` (`task_signaling.c:790-792`)
  - TDMA alloc / NULL → `[TDMA][FEC]` (`task_tdma.c:383,633`)
- The original transmits `[len][TDMA][FEC]` with `START_TX size = len+1+90`, and **overwrites the TDMA byte at TX time** (`SI4463.cpp:1054-1063`).
- **Impact:** every receiver, port or mbed, misreads the first FEC byte as the length. Even with the length byte added, master signaling would carry TDMA byte `0x00` (uplink), and clients drop it (`L1L2_radio.cpp:162`).
- **Fix:** keep the original `rframe_TX` layout in the TX FIFO: `[timer_coarse][len][TDMA placeholder][FEC…]`. Fill the TDMA byte in `TX_new_frame()` using `TDMA_byte_elaboration(sync)`.

#### ✅ P0-6 — TX: no burst, no FIFO streaming, no preamble, no return to RX
> **DONE v1.9.0:** `prepa_TX_1` → `prepa_TX_2` (+350 µs) → `decide_new_TX_or_not` (+530 µs) on TIM2 CC1/CC2/CC3; 30+95 byte pre-fill, refill on almost-empty (`hw_tx_it`), long/short preamble, PTT (PA9) driven, `tx_to_rx_transition()` after the burst. *Not yet validated on hardware.*

- `ProcessRadioTxQueue` (`task_radio_combined.c:240-277`):
  - `PrepareTX(…, 0)` sets **preamble length 0** (original: `CONF_preamble_TX_long`, then `_short`).
  - Writes the **whole frame (up to ~350 B) into the 129-byte TX FIFO before START_TX**, which overflows. The original pre-fills 30 + 95 bytes and refills on FIFO-almost-empty (`SI4463.cpp:1059-1071,1110-1121`).
  - Doesn't wait for PACKET_SENT. Five milliseconds later the next frame's `ChangeState(TX_TUNE)` **aborts the frame in flight**.
  - Never calls `TxToRxTransition`. START_TX `0x50` leaves the chip in TX_TUNE, so it's **deaf after the first TX**.
  - TX channel is hard 0. Original: `CONF_channel_TX` plus `TX_HOP`.
- **Fix:** port `prepa_TX_1/2`, `decide_new_TX_or_not`, `TX_new_frame`, `HW_TX_IT` and `TX_to_RX_transition` as-is (§5).

#### ✅ P0-7 — RX: reads the FIFO on any IRQ, after a 1 ms sleep, all at once
> **DONE v1.9.0:** `rx_it()` is a line-by-line port of `SI4463_RX_IT` (FRR, treated/synth XOR logic, RSSI latched at sync, threshold reads, nIRQ re-check loop) in the EXTI3 ISR. Bounded to 64 iterations, then re-pends the IRQ instead of trapping the CPU. *Not yet validated on hardware.*

- `ProcessRxInterrupt` (`task_radio_combined.c:142-230`): every IRQ is treated as "packet ready" (`event_type = 0` always, `:480`), including SYNC_DETECT and TX-side IRQs. It sleeps `vTaskDelay(1)` and reads the length byte plus up to 345 bytes from a **129-byte FIFO**. Packets longer than ~129 B overflow during reception. The original drains on RX_FIFO_ALMOST_FULL (threshold 90) and completes on PACKET_RX, inside `SI4463_RX_IT` (`SI4463.cpp:675-810`).
- RSSI is read 1 ms late instead of at sync detect. The timestamp belongs to whichever IRQ happened.
- **Fix:** port `SI4463_RX_IT` with its "treated/synth" XOR logic, FIFO-threshold reads and nIRQ-reassert loop.

#### ✅ P0-8 — RX FIFO parser drops the +90 length offset
> **DONE v1.9.0:** RX header is `[timer24][RSSI][len]`; the reader applies `+90` and the 345 clamp (`radio_RX_FIFO_dequeue`). RX frames that do not fit the FIFO are dropped, not interleaved. *Not yet validated on hardware.*

- `task_radio_combined.c:327-343`: `rframe_length = RX_FIFO_ReadByte(...)` and `size_w_FEC = rframe_length - 1`. The original uses `+ SI4463_offset_size` and clamps to `SI4463_CONF_max_field2_size` (`L1L2_radio.cpp:113-117`).
- **Impact:** FEC decodes the wrong span (always fails). `RX_FIFO_RD_point` advances 90 bytes short, so **every following header is garbage**. Also `if (rframe_length == 0) return;` returns after consuming 5 header bytes, a second desync path.
- **Fix:**
  ```c
  rframe_length = RX_FIFO_ReadByte(...) + SI4463_OFFSET_SIZE;
  if (rframe_length > SI4463_CONF_MAX_FIELD2_SIZE) rframe_length = SI4463_CONF_MAX_FIELD2_SIZE;
  ```

#### ✅ P0-9 — RX FIFO in external SPI SRAM, byte by byte, inside critical sections that take a mutex
> **DONE v1.9.0:** RX FIFO is a plain 2 KB SRAM2 ring with 32-bit free-running indices (SPSC: ISR writes, radio task reads); `FEC_Decode` indexes it directly. No mutex, no critical section, no external SRAM for the RX path (`RX_FIFO_*` accessors removed). *Not yet validated on hardware.*

- `RX_FIFO_WriteByte/ReadByte` → `ExtSRAM_Write/Read` (`app_common.c:240-253`), each of which does `xSemaphoreTake(xSPI3Mutex, 100ms)` (`ext_sram_driver.c:450-455`). They're called **inside `taskENTER_CRITICAL()`** (`task_radio_combined.c:205-227, 315-345`). Blocking in a critical section is undefined in FreeRTOS. With the tick masked, the 100 ms timeout never elapses, so if Ethernet/Telnet holds SPI3, this is a **livelock**.
- Performance: FEC decode costs ~2 SPI transactions per byte, about 700 SPI CS cycles per frame, all contending with W5500 traffic.
- Each `ExtSRAM_Read/Write` frame is **560 B of stack** (512 B dummy buffer) (P0-12).
- **Fix:** RX FIFO in **internal RAM**, as in the original (`RX_FIFO_data[0x800]`, `RX_FIFO_mask 0x7FF`), with plain array indexing and SPSC semantics (writer = radio ISR, reader = radio task). No critical section is needed when only `last_received` is published last (use `__DMB()`).

#### ✅ P0-10 — `GetMicrosecondTimer()` uses `taskENTER_CRITICAL` and is called from ISR
> **DONE v1.8.2:** reads `TIM2->CNT` directly; EXTI callback also guards a NULL queue.

- `app_common.c:164-166`, called from `HAL_GPIO_EXTI_Callback` (`task_radio_combined.c:479`). On the CM4F port, `vPortEnterCritical()` **asserts** when called from an interrupt, so `Error_Handler()` runs on the first radio IRQ. This is currently masked by P0-2.
- **Fix:** a 32-bit TIM2 CNT read is atomic: `return TIM2->CNT;`.

#### ✅ P0-11 — HAL tick never advances: `HAL_Delay`, UART and other timeouts are broken
> **DONE v1.8.2:** `stm32l4xx_hal_timebase_tim.c` (TIM6) added to the Makefile; duplicate callback removed from `main.c`. SysTick now starts only with the scheduler. Verify on hardware.

- `SysTick_Handler` is mapped to `xPortSysTickHandler` (`FreeRTOSConfig.h:142`), and `stm32l4xx_hal_timebase_tim.c` (the TIM6 HAL timebase) **isn't in the Makefile**. Nothing calls `HAL_IncTick()`, so `uwTick == 0` forever.
- Consequences:
  - `HAL_Delay()` hangs: `SI4463_Shutdown` pre-scheduler, and the SRAM-fail blink loop.
  - `HAL_UART_Receive(...,100)` never times out, so the Serial CLI busy-spins at 100 % CPU (`task_serial_cli.c:107`).
  - Every HAL timeout is meaningless (SPI, flash).
- Second problem: `HAL_Init()` starts SysTick at 1 kHz with **the FreeRTOS handler** long before `vTaskStartScheduler()`. `xTaskIncrementTick()` then runs with `pxCurrentTCB == NULL` (time-slicing reads `pxCurrentTCB->uxPriority`) and can pend PendSV with no TCB. This is a latent boot-time fault; whether it bites depends on timing.
- **Fix:** add `Core/Src/stm32l4xx_hal_timebase_tim.c` to the Makefile, enable `TIM6_DAC_IRQn` and route it, and merge its `HAL_TIM_PeriodElapsedCallback` with the TIM2 one in `main.c:688`. That gives HAL its own tick and keeps SysTick untouched until the scheduler starts.

#### ✅ P0-12 — Guaranteed task stack overflows (measured)
> **DONE v1.8.2:** 512 B SRAM/SPI dummy buffers removed (HAL_SPI_Transmit/Receive), `RadioTx_Enqueue()` replaces on-stack `RadioRxPacket_t` copies, radio scratch is static (SRAM2); stacks Radio 320w, TDMA 256w, Signaling 224w; heap 26KB. Re-check with `uxTaskGetStackHighWaterMark` on target.

Task stacks (`main.c:398-438`, in words) vs. measured worst-case frames (`-fstack-usage`, `-Og`):

| Task | Stack | Path | Bytes |
|---|---|---|---|
| Signaling | 112 w = 448 B | `PeriodicCall → WhoisTX → FramePush → Signaling_QueueFrame` (416) + `xQueueSend` | > 448 ⇒ **overflow every period** |
| TDMA | 144 w = 576 B | `TDMA_NULL_frame_init → TDMA_QueueNullFrame` (288) `→ EnqueueRadioTxPayload` (416) | 704 ⇒ **overflow** (client) |
| TDMA (master) | 576 B | `vTDMATask → EnqueueRadioTxPayload` (416) + `MasterAllocation` (176, sequential) + printf | marginal |
| Radio | 220 w = 880 B | `ProcessRxInterrupt` (384) `→ RX_FIFO_WriteByte → ExtSRAM_Write` (560) | 944 ⇒ **overflow per RX** |
| Radio | 880 B | `ProcessRadioTxQueue` (408) `→ SI4463_WriteTxFifo` (168) → HAL | ~650, ok |

- Root cause: `RadioRxPacket_t` (392 B) and 512-byte dummy SPI buffers placed on the stack.
- **Fix:** don't put packet structs on the stack. Make them `static` (single-owner) or, better, use the original static FIFOs. Drop the 512-byte dummy buffers: use `HAL_SPI_Transmit` / `HAL_SPI_Receive` (SPI sends 0xFF/garbage on RX-only, which the 23LC1024 ignores). Re-size stacks from `uxTaskGetStackHighWaterMark` after the fix, and keep `configCHECK_FOR_STACK_OVERFLOW=2`.

#### ✅ P0-13 — Telnet and SNMP double-take the non-recursive SPI3 mutex
> **DONE v1.8.2:** outer takes removed from telnet/SNMP; `W5500_ReadWord` returns 0 on lock failure. (Lock-failure propagation still open, P3.)

- `task_telnet.c:206-219` (31 occurrences) and `task_snmp.c:735-756` wrap W5500 calls in `xSemaphoreTake(xSPI3Mutex, portMAX_DELAY)`. Every W5500 primitive then takes the **same** mutex again (`w5500_driver.c:403-409`, 100 ms timeout). Each inner take fails after 100 ms. `W5500_ReadWord/ReadByte` then return **uninitialized stack bytes** (`w5500_driver.c:186-208`), and `GetRxSize`'s "read until stable" loop iterates on garbage.
- **Impact:** telnet, the primary NPR operator UI, and SNMP are non-functional. The DHCP task has one such site too.
- **Fix:** remove the outer takes. If multi-call atomicity is needed, make the driver lock recursive (`xSemaphoreCreateRecursiveMutex` + `xSemaphoreTakeRecursive`). Initialize `data[]` to 0 and propagate lock failures.

#### ✅ P0-14 — Ethernet RX ignores the MACRAW 2-byte header and frame boundaries
- **DONE v1.10.0:** `Eth_ReceiveFrame()` reads one frame at a time, honours the length prefix, always advances RD by the exact frame length (oversize/corrupt frames are consumed and dropped) and parses at frame-relative offsets; up to 8 frames per loop.
- In MACRAW mode each frame in the W5500 RX buffer is prefixed with a 2-byte length. The original reads one frame at a time (`W5500_read_MAC_pckt`) and parses from `RX_data+2` (`Eth_IPv4.cpp:107-123`).
- The port reads **all of RSR (clamped to 1600)** in one go (`task_ethernet.c:104-114`), so several frames get merged, or truncation leaves the read pointer mid-frame and **permanently desyncs** the stream. It then parses ethertype at `[14]` (correct only *with* the header) but ARP/IP/MAC fields at frame-relative offsets (`:251,256,262,335,431,442`), which are off by 2.
- **Impact:** `MAC_dest_match` never matches, so **no IPv4 is ever sent to radio**. The ARP opcode check reads `0x06` and bails, so **the ARP proxy never answers**.
- **Fix:**
  ```c
  uint8_t hdr[2]; W5500_ReadData(... rd_ptr ... , hdr, 2);
  uint16_t flen = ((hdr[0]<<8)|hdr[1]) - 2;
  /* read flen bytes into rx_buffer (drop if > buffer, but still advance RD by 2+flen) */
  ```
  Then parse the frame from offset 0 (ethertype `[12]`, ARP opcode `[20..21]`, IPv4 dst `[30]`). Loop while RSR > 0.

#### ✅ P0-15 — Radio→LAN IPv4 has no Ethernet header and no routing
- **DONE v1.10.0:** `IPv4_from_radio()`, `flush_temp_Eth_buffer` (`Eth_FlushTempBuffer`) and `lookfor_client_ID_from_IP` ported; runs in the Ethernet task (the radio task only posts the reassembled packet). The MAC comes from the ARP/DHCP table, a miss sends an ARP request and parks one packet. `RX_radio_IPv4_counter`/`TX_radio_IPv4_counter` are updated; the bandwidth counters `G_*_bandwidth_temp` are still not ported.
- `ProcessIPv4Packet` (`task_radio_combined.c:493-512`) queues `ethernet_buffer[LID]` as-is to socket 0. The 14 header bytes are **zeros** (`memset` at alloc). There's no src-MAC/ethertype rewrite, no `lookfor_MAC_from_IP`, no hold-buffer and flush-on-ARP-reply, and none of the master/client routing rules (LAN vs. gateway vs. forwarding to another radio client) from `IPv4_from_radio` (`Eth_IPv4.cpp:181-256`). Counters `RX_radio_IPv4_counter`/`G_downlink_bandwidth_temp` aren't updated.
- **Fix:** port `IPv4_from_radio`, `flush_temp_Eth_buffer` and `lookfor_client_ID_from_IP` verbatim. Use the DHCP/ARP table (`DHCP_ARP_LookforMACFromIP`) and an ARP request on a miss (P1-12). Execute it in the Ethernet task context (post the reassembled frame), not in the radio task.

#### ✅ P0-16 — No TDMA on either side
> **DONE v1.9.0:** `task_tdma.c` is now a port of `TDMA.cpp`: master allocation at `prepa_TX_1` with `TDMA_TopMeasure()` at TX, `TDMA_ByteRxInterp` for both roles (client schedules `prepa_TX_1` through TIM2 CC1 at `RX_time + offset - delay`), slave timeout, `TDMA_SlaveAllocExploitation`. *Not yet validated on hardware.*

- **Master:** the allocation frame must be the first frame of each burst, sent at `prepa_TX_1` time, with `TDMA_top_measure()` at that instant (`SI4463.cpp:991-1000`). The port enqueues it from a 1 ms-tick poll loop (`task_tdma.c:375-385`) behind whatever data is already queued. There's no burst window (`time_STOP_TX_burst`), no `CONF_radio_timeout` "master goes quiet when nobody's heard" logic, and no `RX_timeout` (mod 24).
- **Client:** `TDMA_byte_RX_interp` isn't ported, so a client never learns `TDMA_slave_last_master_top`/`frame_nb` from received frames, and never schedules TX at `RX_time + offset_time_TX_slave − CONF_delay_prepTX1_2_TX`. `TDMA_slave_timeout` is replaced by a variant that only enqueues NULL frames. Data is transmitted **whenever the queue is non-empty**, colliding with the master's downlink and other clients.
- **Master side of `TDMA_byte_RX_interp`** (uplink needs, `up2date`, force-fast) is missing too, so allocation always sees zero client demand.
- **Fix:** port `TDMA.cpp` as is, with `SI4463_prepa_TX_1_call.attach_us()` mapped to a TIM2 compare channel (§5).

#### ✅ P0-17 — External SRAM made mandatory; boards without it halt
> **DONE v1.8.2:** SRAM optional, `RX_FIFO_*` fall back to the internal SRAM2 array (2 KB), `vTaskDelay` removed from `ExtSRAM_Test`. Note P0-9 (move RX FIFO fully internal, no mutex in critical sections) is still open.

- `main.c:219-255` halts forever if the 23LC1024 isn't detected. The original treats it as optional (`is_SRAM_ext = ext_SRAM_detect()`) and works with internal FIFOs. The halt loop uses `HAL_Delay` (P0-11), so it hangs without blinking. `ExtSRAM_Test()` also calls `vTaskDelay()` **before the scheduler exists** (`ext_sram_driver.c:411`), which dereferences `pxCurrentTCB == NULL`.
- **Fix:** restore optional detection, and replace pre-scheduler delays with a TIM2 busy-wait.

### P1 — Protocol conformance / interop

| ID | Finding | Location | Fix |
|---|---|---|---|
| ✅ **P1-1** | **DONE v1.9.0:** Frame number increments only in `TDMA_ByteElaboration()` on sync frames. — *Was:* **Frame counter advances by 2 per master frame**: `TDMA_GenerateByte(1)` increments, then the loop increments again. Slow-slot multiframe IDs (`0x20+(i&3)`, mask 3) for odd clients and discovery ID 3 (`0x23`) **never match**, and slow allocation runs every 2 frames instead of 4. | `task_tdma.c:316,552,388` | Increment only in byte elaboration on sync, as the original does. |
| ✅ **P1-2** | **DONE v1.9.0:** Decay loop removed; allocation step 2 handles it once per frame. — *Was:* Per-1 ms "up2date" decay loop (`current_time - last_check_time > 1000`) **decrements `uplink_st` ~170× per frame** and clears `up2date` before the allocation reads it. Not in the original. | `task_tdma.c:438-449` | Delete; step 2 inside `MasterAllocation` already does this once per frame. |
| ✅ **P1-3** | **DONE v1.9.0:** `TDMA_TA_MeasureSingleFrame()` ported (sync/parity/uplink checks, `0x7E` branch, IIR 0.9, default `TA_local = 100000`). — *Was:* TA measurement stubbed: no sync/parity/uplink checks, no `0x7E` branch (returns 0), no `−10·offset`, no IIR, and it **overwrites** `TDMA_table_TA` with the raw 24-bit timer. Offsets then fall back to "no TA", and `TDMA_init_TA` gets 0 on connect. | `task_radio_combined.c:522-543` | Port `TDMA_TA_measure_single_frame` verbatim. Default `TA_local = 100000` as the original does. |
| ✅ **P1-4** | **DONE v1.9.0:** 24-bit RX timestamps masked as in the original; `TDMA_SlaveTimeout` uses modular 24-bit age (the original compared a 24-bit top with the 32-bit timer, which silently disabled the feature after 16.7 s). — *Was:* RX timer must be **24-bit**. The original masks `TDMA_slave_last_master_top & 0xFFFFFF` when computing offsets. The port compares 24-bit `rx_timer` with a 32-bit `TDMA_slave_last_master_top` (FDD-up branch, `:200`). | `task_radio_combined.c:199-203` | Keep the original masking everywhere. |
| ✅ **P1-5** | **DONE v1.9.0:** Allocation parsing no longer touches connection state; signaling owns it. — *Was:* `TDMA_ProcessAllocation` sets `my_client_radio_connexion_state = 2` on seeing its ID. The TDMA task sets state 1 after 3 missed tops. Neither is original behavior: state belongs to signaling (ACK/timeout). With the default `my_radio_client_ID = 0`, an unconnected client hears entry 0 and declares itself connected. | `task_tdma.c:520,430-435` | Remove; only signaling owns connection state. |
| ✅ **P1-6** | **DONE v1.10.0:** Radio_On/Off semantics ported in v1.9.0; `Config_PostLoad()` now sets client state 1 / ID `0x7E` (master state 2) after every load, and the radio state starts OFF so the housekeeping task's `Radio_On()` is not skipped. — *Was:* Boot state wrong: original sets client `state=1, ID=0x7E` (master `state=2`) in config load and `RADIO_on(need_disconnect)`. The port leaves `state=0, ID=0`, so a client **never sends CONNECT** until the operator changes `is_master`, and it uses ID 0 (a valid master-allocated ID). | `app_common.c:61-62`, `task_signaling.c:128`, `config_flash.c` | Port the `config_flash.cpp` post-load logic and `RADIO_on/off` semantics. |
| ✅ **P1-7** | **DONE v1.10.0:** `is_master` is part of config v2 (`CONFIG_VERSION` 2, carved out of `reserved`, v1 images migrate). — *Was:* `is_master` **not persisted** (not in `FlashConfig_t`). Every reboot comes up as a client. | `config_flash.h:60-108` | Add `is_master` (and the other missing fields, P2-9); bump `CONFIG_VERSION`. |
| ✅ **P1-8** | **DONE v1.10.0:** MAC LS bytes derived once from the chip UID (FNV-1a) and persisted; no shared default MAC any more. — *Was:* MAC fixed `4E:46:50:52:00:01` for every unit; the original randomizes the LS 16 bits once (ADC noise) and persists them. Duplicate MACs break ARP and bridging when units share a segment (FDD up/down pairs do). | `app_common.c:113` | Generate on first boot (ADC/RNG on PA0 or the L4 `RNG` peripheral) and persist. |
| ✅ **P1-9** | **DONE v1.9.0:** Per-modulation constants live in `mod_table[]` in `radio_core.c` (values copied from `configure_from_XX`) and are applied by `Radio_ConfigureAll()`. — *Was:* Per-modulation timing (`CONF_TDMA_frame_duration`, slot/reduced slot, byte duration, preamble durations, `preamble_TX_long/short`, `Tx_rframe_timeout`, `radio_timeout(_small)`, `signaling_period`) is set by `configure_from_XX` in the original. The port uses fixed `100000/6840/3130…` that match none (e.g. mod 22 = `176000/9480/4330`, preamble 32/16). | `app_common.c:82-88` | Port the `configure_from_XX` constant blocks together with P0-1. |
| ✅ **P1-10** | **DONE v1.9.0:** Sync word written from `hash_netID[ID & 0x0F]`; CLI already limits the ID to 0-15. — *Was:* Network-ID sync word not programmed, so nets on the same frequency aren't isolated (and no interop with mbed nodes using ID ≠ default). `CONF_radio_network_ID` is documented as 0-255; the original hash table has 16 entries. | `si4463_driver.c:206-282`, `app_common.h:210` | Add the `hash_netID` property write; clamp the ID to 0-15 in the CLI. |
| **P1-11** | `RADIO_ADDR_TABLE_SIZE = 4` (original 7). A port master accepts only 4 clients; NACK reason 3 sooner; slow-slot group 2 (IDs 4-6) never exists. Interop is fine as long as a port **client** never gets ID ≥ 4 written into a 4-entry table: `Signaling_WhoisInterpret` guards it, OK. | `app_common.h:34`, `main.h:144` | Restore 7 once the per-client 1600 B heap buffers are gone (reassembly can share a pool). |
| ✅ **P1-12** | **DONE v1.10.0:** One ARP module in `task_dhcp_arp.c` (proxy, learning, client request, ageing resolver); the duplicate in `task_ethernet.c`, the dead `ARPProxy`/`ARPRXPacketTreatment` and the second SEND are gone. — *Was:* ARP: the port's proxy is a re-implementation (and broken, P0-14). `ARPProxy`/`ARPRXPacketTreatment` in the DHCP task are **dead code** (compiler warns). `ARP_client_request`/`ARP_client_answer_treatment` (learning LAN MACs, e.g. the default gateway, needed by P0-15) are **not ported**. The ARP reply is sent with `W5500_SendData` (which issues SEND) **and** an extra `ExecCommand(SEND)`. | `task_ethernet.c:228-325`, `task_dhcp_arp.c:648,741` | One ARP module: proxy + learning + client request; delete the duplicate. Drop the second SEND. |
| ⚠️ **P1-13** | **PARTIAL v1.9.0:** Signaling TX building is serialised by a mutex (signaling task vs. radio task), `TDMA_NULL_frame_init` builds under a short critical section, producers into the TX FIFO are serialised. Posting RX signaling events to the signaling task was not done. — *Was:* **Shared TX scratch buffers across tasks**: `TX_signal_frame_raw/TX_signal_frame_point/loc_data` are used by the Signaling task (periodic) **and** the Radio task (`Signaling_ProcessRxFrame` → connect ACK/NACK → `TXAddEntry/FramePush`). `TX_TDMA_intern_data` is written by TDMA (master alloc) and by any caller of `TDMA_QueueNullFrame` (signaling, radio, CLI). In the original all of this ran in one context (main loop + ISRs with a defined order). | `task_signaling.c:51-62`, `task_tdma.c:314-319,626-630` | Signaling RX should *post* events to the signaling task (queue), not build frames in the radio task. Guard `TX_TDMA_intern_data` or keep it radio-owned. |
| ✅ **P1-14** | **DONE v1.9.0:** `TDMA_NULL_frame_init()` only *prepares* the template in `TX_TDMA_intern_data`; the TX decision sends it when the slot arrives and no data is queued. — *Was:* `TDMA_NULL_frame_init` semantics changed. Original: *prepare* the NULL/sync template (sent only when the client's slot arrives and no data is pending). Port: **enqueue a frame every call** (ACK, disconnect, timeout, CLI). | `task_tdma.c:658-663` | Restore "prepare template" semantics. The TX decision picks it at slot time. |

### P2 — Functional regressions and robustness

| ID | Finding | Location | Fix |
|---|---|---|---|
| ✅ **P2-1** | **DONE v1.9.0:** 32-bit indices, signed-difference "has data" test. — *Was:* **RX FIFO indices are `uint16_t`**, and "has data" is `last_received > RD_point`. After 64 KiB of received bytes `WR/last_received` wrap below `RD`, and the **radio RX stalls permanently** (the original's 32-bit indices make it 4 GiB). | `app_common.c:66-68`, `task_radio_combined.c:302` | 32-bit indices, or test `(uint16_t)(last_received - RD_point) != 0`. |
| ⚠️ **P2-2** | **PARTIAL v1.9.0:** Ring-buffer TX FIFO (6 KB SRAM2, 128-byte block accounting, signaling reserve, all-or-nothing admission, `Radio_TxFifoFull(priority)`). The 128 KB external-SRAM spill of the original was not ported, so capacity is ~16 full frames. — *Was:* TX buffering: a 4-entry queue of 392 B structs (≈1.5 KB) vs. the original 128×128 B internal + 1024×128 B SRAM FIFO with priorities (110/120 and 950/1000 thresholds). A 1500 B IP packet needs 6 segments, so `SegmentAndPush` **sends a partial packet** (first 4 segments) and breaks. The original checks `TX_FIFO_full_global(1)` **before** segmenting (all-or-nothing). Signaling gets no priority headroom. | `app_common.h:49`, `task_ethernet.c:539-607` | Restore the original FIFO, sizes and admission rule; signaling uses priority 0. |
| ✅ **P2-3** | **DONE v1.9.0:** Timer-coarse byte written by every producer; `txf_purge_old()` drops frames older than `CONF_Tx_rframe_timeout` at TX decide (modular 8-bit age). — *Was:* No stale-frame purge (`Radio_purge_old_frames`, `CONF_Tx_rframe_timeout`); the timer-coarse byte is never written (`timestamp = 0`). Old uplink data is transmitted seconds late after congestion. | `task_ethernet.c:589` | Restore the timer byte and purge on TX decide. |
| ✅ **P2-4** | **DONE v1.11.0:** Bounds checks on every segment (done with the radio core in v1.9.0: first segment, follow-up segments and total size are checked against the buffer capacity). — *Was:* Reassembly has no bound: 8 segments × 252 + 14 = 2030 B into a 1600 B **heap** buffer. A malformed but FEC-valid sequence (or interference) corrupts the heap. Same latent issue in the original (static buffer), but now it hits heap metadata. | `task_radio_combined.c:416-424` | `if (size_received[LID] + 14 + segment_size > buf_size) { size_received[LID]=0; break; }` |
| ✅ **P2-5** | **DONE v1.11.0:** `radio_save_RSSI_BER` ported (v1.9.0) and the duplicate arrays removed: signaling, CLI and SNMP all use the filtered `G_*` values; the client sends `G_downlink_RSSI >> 8` in WHOIS (the original passed the low byte of the 16-bit value, which is meaningless). — *Was:* RSSI/BER statistics never updated (`radio_save_RSSI_BER` not ported). WHOIS from the master reports RSSI from `radio_addr_table_RSSI` (always 0); the client reports `downlink_RSSI/BER` (never written). The original uses `G_*` filtered values. Two parallel arrays exist. | `task_signaling.c:722-735`, `app_common.c:53-54,116-123` | Port `radio_save_RSSI_BER`; delete the duplicate arrays. |
| ✅ **P2-6** | **DONE v1.11.0:** FDD up master forwards raw frames to `CONF_master_down_IP:6716` from UDP socket 4 (source port 6718, `Eth_FddUpSendRaw`, destination follows the config); FDD down injection ported with the radio core (v1.9.0) and the Ethernet bridge (v1.10.0); the pin/IRQ is set up by `Radio_ApplyFddPinMode()`. — *Was:* FDD: master-up raw forwarding (`FDDup_RX_FIFO_dequeue` → `FDD_SOCKET`) and the `G_FDD_trig` pin/IRQ aren't ported. `InjectFDDDownlink` writes at SRAM offset 0 *over the live RX FIFO*, resets `RD_point` without the original's 4-byte timer prefix handling, and posts an event that makes the radio task **read the Si4463 FIFO**. | `task_ethernet.c:389-412` | Port FDD as in `L1L2_radio.cpp:37-70` with an internal RX FIFO. |
| ✅ **P2-7** | **DONE v1.11.0:** Temperature sampling moved into the radio state machine (v1.9.0: only while idling in RX or radio off, recalibration off→configure→restart on a ±14 °C drift); `G_temperature_SI4463` is now `int16_t` and written. — *Was:* Temperature recalibration: the monitor task reads the Si4463 ADC over SPI at arbitrary times (mid-RX/TX). The original does it only at TX→RX transition or when the master is idle, and reconfigures (or resets) on a ±14 °C delta. Here the recal result is only logged; `G_temperature_SI4463` is `uint8_t` (negative temps) and never written. `SI4463_ReadTemperature` returns `int16` `0xFFFF` = −1 but the caller compares with `0xFFFF` (never true). | `task_monitor.c:106-117`, `si4463_driver.c:680,712`, `app_common.c:103` | Move into the radio state machine as the original does; use `int16_t`/sentinel `INT16_MIN`. |
| ✅ **P2-8** | **DONE v1.11.0:** LSE is started at boot and the MSI is locked to it (`HAL_RCCEx_EnableMSIPLLMode`); if no crystal answers within 1.5 s the unit continues on the free-running MSI and says so in the boot banner. **Verify the 32.768 kHz crystal exists on the NPR-70 board.** — *Was:* System clock: MSI 4 MHz → PLL 80 MHz **without LSE MSI-PLL mode**. mbed's L432KC clock setup enables LSE and `MSIPLLEN`. Raw MSI tolerance (≈±1 % over temperature) is **far beyond the TDMA budget**: at 176 ms frame / 300 µs slot margin, 0.17 % already eats the margin. UART at 921600 also degrades. | `main.c:463-507` | Enable LSE + `HAL_RCCEx_EnableMSIPLLMode()` (the board has the 32.768 kHz crystal per the Nucleo-L432KC footprint; verify on NPR-70 rev). |
| ⚠️ **P2-9** | **PARTIAL v1.10.0:** modulation validation (fallback 24), `frequency_HD` range check, network ID 0-15, DHCP range from `radio_IP_start/size_requested`, `transmission_method`, `telnet_last_active` and `is_master` done; FDD pin setup happens in `Radio_ConfigureAll()`; `frequency_band`/2 m not applicable (70 cm only). — *Was:* Config gaps vs. original: `telnet_last_active`, `client_static_IP`… are partly there, but `transmission_method`, `frequency_band`, modulation validation (fallback 24), `frequency_HD` range check (`> FREQ_MAX_RAW` → default), the `DHCP_server_active` → DHCP range from `radio_IP_start/size_requested` rule, and the FDD master up/down post-load adjustments are missing. | `config_flash.c:68-119` | Mirror `config_flash.cpp:133-205`. |
| ✅ **P2-10** | **DONE v1.10.0:** linker `FLASH` is 244K (ends `0x0803F000`), `CONFIG` is 4K at `0x0803F000` (pages 126+127); Makefile app region 249,856 B. — *Was:* Config page 126 (`0x0803F000`, the "main" copy) lies **inside** the linker `FLASH` region (`0x08002000 + 246K = 0x0803F800`) and inside `APP_REGION_SIZE_BYTES`. Today's image is 88 KB, but growth past ~242 KB means a config save erases code. Only page 127 is reserved as `CONFIG`. | `STM32L432KC.ld:36-37`, `config_flash.h:38-41`, `Makefile:11` | Shrink `FLASH` to 244K and reserve both pages, or move the backup elsewhere. |
| ✅ **P2-11** | **DONE v1.10.0:** the radio is stopped (`Radio_OffIfNecessary`) and restarted around the save, IRQs are no longer masked, concurrent saves are serialised by `xConfigMutex`, page-program uses aligned word copies and clears stale error flags. — *Was:* `Config_Flash_Save` runs with `__disable_irq()` across two page erases and programs (~50 ms+). Radio IRQs and TDMA timers are lost; the IWDG is not at risk (4 s). The original NPR saves while the radio is off. | `config_flash.c:341-366` | Require radio off (or `RADIO_off_if_necessary`) around save; don't mask all IRQs. |
| ✅ **P2-12** | **DONE v1.11.0:** The IWDG is fed only while Radio, TDMA and Ethernet check in (armed by their first check-in, 2 s limit); a stalled task now causes a watchdog reset. Signaling is not monitored (period longer than the IWDG timeout); the dead duplicate watchdog code is removed. — *Was:* Watchdog is cosmetic: `Watchdog_CheckTasks()`'s result is ignored and the IWDG is fed unconditionally; only TDMA is registered. | `main.c:118-136` | Feed the IWDG only when all registered tasks checked in; register Radio, Ethernet, Signaling. |
| ✅ **P2-13** | **DONE v1.11.0:** USART2 receive is interrupt driven (`HAL_UART_Receive_IT` → 256-byte ring + task notification, IRQ priority 6); overrun/framing errors re-arm the receiver. — *Was:* Serial CLI polls `HAL_UART_Receive` byte by byte at 921600 baud. With P0-11 it never yields, so the idle task starves; even once fixed, preemption by higher tasks for >11 µs causes **ORE** and lost characters on paste. | `task_serial_cli.c:107` | IRQ/DMA RX into a ring buffer + task notification. |
| ✅ **P2-14** | **DONE v1.11.0:** `W5500_ReadUDP()` always consumes the whole datagram (also oversize ones) and SNMP reads exactly one datagram per call. — *Was:* SNMP: if `recv_len > MAX_SNMPMSG_LEN` the datagram is **never read**, so the socket stays full and SNMP is dead until reboot. | `task_snmp.c:738-746` | Always consume (read and discard) oversize datagrams. |
| ✅ **P2-15** | **DONE v1.11.0:** DHCP is polled every 100 ms and drains up to 4 datagrams per poll; table maintenance still every 10 s. Also fixed: option parsing used the payload size against an index that includes the 8-byte header and had no bounds checks. — *Was:* DHCP server polled once per second, one datagram per poll. Slow DORA under load. | `task_dhcp_arp.c:136-160` | Loop while RSR > 0; poll faster or use the W5500 IRQ. |

### P3 — Hardening, cleanup, latent

| ID | Finding | Location |
|---|---|---|
| P3-1 | **DONE v1.11.0:** every TLV read/copy in the BER parser is bounds-checked (`parse_err`), lengths limited to 2 bytes, SET values limited to the entry size, response space checked per binding. — *Was:* SNMP BER parser trusts lengths (`ParseLength`, `COPY_SEGMENT` memcpy with attacker `seglen`), so a static buffer overflow is reachable from the LAN. Add bounds checks against `request_msg.len` / `MAX_SNMPMSG_LEN`. (Likely inherited from the Wiznet sample in the original.) | `task_snmp.c:20-36,416-500` |
| P3-2 | **DONE v1.10.0:** IHL/UDP length are bounds-checked in `IPv4_to_radio()`. — *Was:* `ProcessIPv4Packet` (Ethernet) trusts IHL and `udp_length` (`payload_size = udp_length - 8` underflows if `< 8`, and isn't checked against `size`). | `task_ethernet.c:333-372` |
| P3-3 | **DONE v1.11.0:** TLVs must fit inside the received frame and the 40-byte decoders inside the RX buffer. — *Was:* Signaling TLV loop reads up to `data_pos+31` without checking `unFECsize` (bounded by the 360 B `data_RX`, so not a crash, but it parses garbage). Same in the original. | `task_signaling.c:221-303` |
| P3-4 | **DONE v1.11.0:** N/A: `si4463_driver.c` was replaced by the interrupt-driven radio core in v1.9.0 (archived). — *Was:* `SI4463_ReadCTS` holds the SPI1 mutex while polling up to `timeout` loops; `SI4463_Init` uses CPU-speed busy loops. Fine once the radio is single-owner (§5). | `si4463_driver.c:115-167` |
| P3-5 | **DONE v1.11.0:** all warnings are gone (unused `MX_IWDG_Init`, `CompareIP`, ARP functions removed); build is warning-free. — *Was:* `ExtSRAM_Init` warning `&htim2 != NULL` is always true; `MX_IWDG_Init` unused; `CompareIP` unused (5 warnings in total). | build log |
| P3-6 | **DONE v1.11.0:** `main.h` cleaned (duplicate table size, non-existent externs/SPI2 names, unused queue/packet macros), `npr_types.h` removed, `PLACE_IN_SRAM2` guarded. — *Was:* Two definitions of `RADIO_ADDR_TABLE_SIZE`/`PLACE_IN_SRAM2` (`main.h` and `app_common.h`); `main.h` declares non-existent `hspi2`, `htim3`, `hadc1`, `xSPI1_Mutex`, `xSPI2_Mutex`; the comment says "SPI2" but SPI3 is used. | `main.h:136-199` |
| P3-7 | **DONE v1.11.0:** `uart_direct_registers.h` removed, `*~` already ignored; `Application/archive/` is kept deliberately with its README. — *Was:* `Application/archive/*`, `*.c~` backup files and `uart_direct_registers.h` at the root: remove or `.gitignore`. | tree |
| P3-8 | **DONE v1.11.0:** banner/comments in `main.c` updated (FreeRTOS 11.3.0, current task/SPI layout). — *Was:* Banner claims "FreeRTOS 11.1.0" while the tree is 11.3.0 LTS; stale comments in `main.c:701-708` refer to removed tasks. | `main.c:11,701` |
| P3-9 | **DONE v1.11.0:** N/A: `REVIEW202612.md` no longer exists in the tree. — *Was:* `REVIEW202612.md` states core completeness / "fixed" items. It should be marked superseded by this report to avoid misleading operators. | repo root |
| P3-10 | `ORIG-sources` contains local debug edits (see §2 note). | `ORIG-sources/L1L2_radio.cpp:26,510-520`, `main.cpp:42,122-126` |

---

## 5. Recommended radio-core architecture (how to fix P0-1 … P0-16)

The mbed design is a **hard real-time, interrupt-driven state machine**: the radio IRQ, three `Timeout`s (`prepa_TX_1`, `prepa_TX_2`, `1st_TX_call`/`decide`) and `RX_timeout`, plus lock-free SPSC FIFOs to the main loop. Its timing has margins of a few hundred µs (`CONF_TDMA_slot_margin = 300`, `prepa_TX_2` at +350 µs, decide at +530 µs). A 1 kHz-tick task loop can't meet that. Recommended shape:

1. **Interrupt layer (verbatim port of `SI4463.cpp` high-level functions):**
   - `EXTI3_IRQHandler` → `SI4463_HW_interrupt()` (RX_IT / HW_TX_IT, unchanged logic).
   - TIM2 is already a free-running 32-bit 1 MHz counter. Use **CC1/CC2/CC3** as one-shot "Timeouts": `attach_us(f, dt)` ⇒ `CCRx = CNT + dt; enable CCxIE;` and in the ISR disable CCxIE and call `f()`.
   - SPI1 is **owned exclusively** by this layer (no mutex). Use direct-register or LL SPI transfers; avoid HAL calls that depend on `HAL_GetTick`.
   - IRQ priorities: EXTI3 and TIM2 at 5 (= `configMAX_SYSCALL_INTERRUPT_PRIORITY`) so they may use `…FromISR` APIs to notify tasks.
   - `PTT_PA` and the RX LED are driven exactly where the original drives them.
2. **Shared state:** keep the original globals (`RX_FIFO_data[0x800]` internal; `TX_buff_intern_FIFOdata[128][128]`, or `[64][128]` in SRAM2 if RAM is tight; `TX_TDMA_intern_data`). Use 32-bit indices, the SPSC discipline (producer writes data, `__DMB()`, then publishes the index), and no critical sections around SPI.
3. **Radio task (priority high, below the ISRs):** woken by `vTaskNotifyGiveFromISR` when `RX_FIFO_last_received` advances. It runs `radio_RX_FIFO_dequeue()` (verbatim, including `TDMA_TA_measure_single_frame`, `radio_save_RSSI_BER`, `TDMA_byte_RX_interp`), `ext_SRAM_periodic_call()` (if SRAM is present), and `TDMA_slave_timeout()` every ~1 ms. Reassembled IPv4 frames are posted (by pointer from a small pool) to the Ethernet task for `IPv4_from_radio`.
4. **Signaling task:** `signaling_periodic_call()` every `2 s × CONF_signaling_period`. Received signaling TLVs arrive via a queue from the radio task, so all frame building happens in one task (fixes P1-13).
5. **Ethernet task:** one MACRAW frame per read; `Eth_RX_dequeue` / `IPv4_to_radio` / `segment_and_push` / ARP verbatim. `segment_and_push` writes into the TX FIFO through the same SPSC interface (single producer: make the Ethernet task the *only* data producer, with signaling via its own small high-priority FIFO, or serialize producers with a mutex that's **never** taken from ISR).

This keeps protocol behavior identical to the reference by construction, and confines FreeRTOS to what it's good at here: the IP-side services.

---

## 6. Suggested order of work

> **Status 2026-12-05 (v1.11.0): items 1-5 are DONE in code** (see ✅ markers). Items 2-5 have only been build-tested (plus a host FEC round-trip test); they need the bench validation of §7 before they can be called working.

1. ✅ **DONE — Bring-up blockers:** P0-11 (HAL timebase), P0-2, P0-3, P0-10, P0-12, P0-13, P0-17. After these, boot is stable and the management plane (serial, telnet, SNMP) works.
2. ✅ **DONE (v1.9.0, bench validation pending) — Radio core per §5:** P0-1, P0-4…P0-9, P0-16, P1-1…P1-5, P1-9, P1-10, P1-14, P2-1, P2-3. **Partial:** P1-6 (config-load defaults → item 4), P1-13 (mutex-serialised, no event queue), P2-2 (no external-SRAM spill). Known gaps: FDD-up UDP forwarding is a hook (`Eth_FddUpSendRaw`, no-op), `RADIO_ADDR_TABLE_SIZE` is still 4 (heap), 2 m tables not built.
3. ✅ **DONE (v1.10.0, bench validation pending) — Ethernet bridging:** P0-14, P0-15, P1-12. Known gaps: FDD-up forwarding hook still a no-op (P2-6), `G_*_bandwidth_temp` counters not ported.
4. ✅ **DONE (v1.10.0, bench validation pending) — Config / identity:** P1-6, P1-7, P1-8, P2-9 (partial: no 2 m band), P2-10, P2-11.
5. ✅ **DONE (v1.11.0, bench validation pending) — Robustness:** P2-4…P2-8, P2-12…P2-15, P3-1, P3-3…P3-9. Not done: P2-2 external-SRAM spill, P2-9 2 m band, P3-10.

Per `AGENTS.md`, group each step into its own commit, bump `FW_VERSION_*` accordingly (the radio-core rewrite is at least a MINOR bump), and run `make build` after each.

## 7. Validation plan

- **Bench, no RF (attenuated coax + 60 dB pad, or dummy loads plus sniffer):**
  1. One mbed NPR-70 as master and one port unit as client. Then swap roles. Pass criteria: CONNECT/ACK, WHOIS table on both sides, stable TA (`who` shows TA within ±20 µs between refreshes), ping 1400 B both ways, `iperf` UDP at nominal rate for mod 22/24 without FEC errors.
  2. Scope PA9 (PTT) vs. nIRQ vs. the RF envelope (diode detector): check the master burst start relative to `prepa_TX_1`, the client burst start at `top + offset`, and that the burst never exceeds `time_max_TX_burst`.
  3. Two clients plus one master: the slow/fast slot transition after ~32 idle frames, and the discovery slot (`0x7E`) admits a third client.
- **Stress:** run for 1 h+ with >64 KiB RX (P2-1), oversize SNMP/telnet input (P2-14, P3-1), a LAN broadcast storm (MACRAW parsing), and a reboot loop to check config persistence and the MAC.
- **RTOS health:** log `uxTaskGetStackHighWaterMark` and `xPortGetMinimumEverFreeHeapSize` in `show tasks`. Assert that `configCHECK_FOR_STACK_OVERFLOW` never trips.

---

*Build validation at time of review: `make build` PASS (88,432 B / 251,904 B app region, 35.1 %). No source files were changed by this review.*
