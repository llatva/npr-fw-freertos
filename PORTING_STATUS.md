# NPR-70 FreeRTOS Porting Status

**Date**: December 5, 2026  
**Port Version**: 1.8  
**Original Firmware**: F4HDK NPR-70 mbed OS (2020-05-16)  
**Target Platform**: STM32L432KC + FreeRTOS 11.1.0 LTS

---

## Current Focus

Core protocol layers are implemented; remaining work is concentrated on:
- Closing residual runtime TODOs in active task paths.
- Completing hardware validation and soak/performance testing.
- Addressing runtime heap-pressure risk under sustained traffic.

---

## Open Risks

### Runtime Heap Pressure
- [x] Add periodic low-watermark monitoring and alerting (`xPortGetMinimumEverFreeHeapSize()`).
- [ ] Replace large by-value queue payloads with pointer/pool ownership where practical.
- [ ] Cap or pool radio reassembly buffers and expose allocation failures in CLI counters.

### TX Trigger Integration
- [x] Integrate deterministic timer/event-based TX trigger in `task_tdma.c` where still required.

---

## Pending Validation and Test Plan

### End-to-End System Tests
- [ ] IP packet ping through radio link (Ethernet PC <-> Radio <-> Radio <-> Ethernet PC)
- [ ] DHCP assigns IPs to radio clients (master assigns, clients receive)
- [ ] TCP connection through radio link (for example Telnet, HTTP)
- [ ] UDP streaming through radio (audio/video/data)
- [ ] TDMA synchronization (master broadcasts, clients sync and allocate slots)
- [ ] Client registration flow (connect/disconnect/keep-alive)
- [ ] 24-hour stability test (no memory leaks, no crashes)

### Driver-Level/Platform Tests
- [ ] UART serial CLI connects and responds to commands
- [ ] SI4463 SPI communication (version read, chip present)
- [ ] W5500 SPI communication (chip ID, ping response)
- [ ] External SRAM read/write test (boot-time path)
- [ ] SNMP responds to queries
- [ ] Telnet connection and CLI behavior
- [ ] Config save/load survives reboot
- [ ] Watchdog kick in all tasks
- [ ] TIM2 microsecond counter accuracy

### Radio/TDMA Functional Tests
- [ ] Radio TX test mode verified on scope/spectrum analyzer
- [ ] Radio RX receives packets from another NPR-70
- [ ] FEC encode/decode correctness test
- [ ] TDMA master generates allocation frames
- [ ] TDMA slave parses allocation frames
- [ ] TDMA null frame transmission

### Performance and Stress Tests
- [ ] Throughput measurement (max data rate through radio link)
- [ ] Latency measurement (round-trip time)
- [ ] Heap/stack high-water mark behavior under sustained load
- [ ] FEC error recovery validation with injected bit errors
- [ ] Segment continuity/loss recovery behavior
- [ ] Multi-client scaling test (up to `RADIO_ADDR_TABLE_SIZE`)

---

## Recommended Next Execution Order

1. Add queue payload pool/pointer ownership hardening to reduce heap pressure under load.
2. Execute end-to-end hardware validation matrix.
3. Run long-duration soak/performance campaign and capture metrics.
