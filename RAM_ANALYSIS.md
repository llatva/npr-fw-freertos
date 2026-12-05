# STM32L432KC RAM Analysis (Updated 2026-12-05)

## Executive Summary

Current RAM configuration is valid and boots/builds cleanly.

- Build status: PASS
- Reported RAM usage (latest build): 41296 / 65536 bytes (63%), 24240 bytes free
- External SRAM: required and enforced at boot
- FreeRTOS heap: 24 KB via heap_4 ucHeap in .bss

Legacy assumptions in this file (12 KB heap, 64 KB SRAM1, overcommitted task stacks) were outdated and are now corrected.

## DONE Status (RAM Items)

- [DONE] Correct SRAM1 boundary to 48 KB with estack at 0x2000C000
- [DONE] Keep SRAM2 isolated at 0x10000000 for .sram2 section
- [DONE] Use heap_4 managed ucHeap (24 KB) instead of linker-reserved heap block
- [DONE] Keep main stack reserve at 0x600 (1536 bytes) via _Min_Stack_Size
- [DONE] Verify packet struct sizes align with queue copy sizes (no 512-byte truncation path)
- [DONE] Add runtime low-heap monitor warning path in monitor task
- [DONE] Keep CLI heap telemetry (free + minimum ever free)

## Linker/Map Ground Truth

From [STM32L432KC.ld](STM32L432KC.ld) and [build/NPR70_FreeRTOS.map](build/NPR70_FreeRTOS.map):

- SRAM1 region: 0x20000000..0x2000BFFF (48 KB)
- estack: 0x2000C000
- _Min_Heap_Size: 0x0000 (linker does not reserve RTOS heap)
- _Min_Stack_Size: 0x0600 (1536 B)
- ucHeap (.bss.heap_4): 0x6000 (24576 B)
- .bss end (_ebss): 0x200090C0
- ._user_heap_stack end: 0x200096C0
- .sram2 usage: 0xA88 (2696 B), leaving 13688 B free in SRAM2

## FreeRTOS Heap and Task Stack Budget

FreeRTOS heap is configured in [Core/Inc/FreeRTOSConfig.h](Core/Inc/FreeRTOSConfig.h):

- configTOTAL_HEAP_SIZE = 24 * 1024

Configured task stack allocations from [Core/Src/main.c](Core/Src/main.c):

- Radio: 220 words = 880 B
- TDMA: 144 words = 576 B
- Signaling: 112 words = 448 B
- Ethernet: 180 words = 720 B
- DHCP/ARP: 144 words = 576 B
- SNMP: 160 words = 640 B
- Telnet: 144 words = 576 B
- SerialCLI: 512 words = 2048 B
- Watchdog: 112 words = 448 B
- Monitor: 128 words = 512 B (created in monitor init)
- Idle task: 128 words = 512 B (configMINIMAL_STACK_SIZE)
- Timer task: 256 words = 1024 B (configTIMER_TASK_STACK_DEPTH)

Approximate total configured stack memory: 8960 B (+ TCB/allocator overhead)

This is below the 24 KB heap ceiling, leaving room for queues, synchronization primitives, and runtime allocations.

## Queue Memory Pressure Notes

The largest active queue payloads are still by-value packet structs:

- xRadioTxQueue: 4 x sizeof(RadioRxPacket_t)
- xEthernetTxQueue: 2 x sizeof(EthernetPacket_t)

This is functional and currently stable, but still a medium-term RAM-efficiency target.

Status:

- [DONE] Functional correctness and sizing consistency
- [OPEN] Pointer/pool queue architecture for lower copy overhead and tighter heap control

## Runtime RAM Instrumentation

Implemented telemetry paths:

- CLI command show memory reports:
  - xPortGetFreeHeapSize()
  - xPortGetMinimumEverFreeHeapSize()
- Monitor task now tracks minimum free heap and emits warning when free heap < 1024 bytes.

Relevant files:

- [Application/Common/cli_commands.c](Application/Common/cli_commands.c)
- [Application/Tasks/task_monitor.c](Application/Tasks/task_monitor.c)
- [Application/Tasks/task_monitor.h](Application/Tasks/task_monitor.h)

## Remaining Risk (Tracked)

- Runtime heap pressure under sustained traffic bursts due by-value queue items and dynamic buffer use.

This is not a blocker for current build validity, but should be the next RAM optimization phase.

## Recommended Next RAM Steps

1. Add periodic monitor output of min_heap_free and low_heap_warn_count to existing status/CLI dump.
2. Convert large packet queues to pointer + fixed-pool ownership model.
3. Keep 2+ hour soak tests with heap-min watermark capture in both TDMA master and client modes.
