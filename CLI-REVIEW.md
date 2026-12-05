# CLI Review Against mbed Reference

Date: 2026-12-05
Scope: Compare FreeRTOS CLI behavior to mbed reference command support and track remaining parity gaps only.

## Sources Reviewed

- Current shared parser and command handlers:
  - Application/Common/cli_commands.c
  - Application/Tasks/task_telnet.c
  - Application/Tasks/task_serial_cli.c
- mbed reference parser and behavior:
  - ORIG-sources/HMI_telnet.cpp
  - ORIG-sources/main.cpp

## Executive Summary

FreeRTOS CLI now includes the previously planned parity work:
- Real queue-based TX test backend (`test tx`) plus legacy alias (`TX_test`)
- Centralized `set` apply-side-effect pipeline (LAN apply, DHCP reset, queue/reconnect actions, RF reconfigure guidance)
- `status watch` and `who watch` streaming modes with Ctrl+C stop
- Compatibility/doc cleanup (`display static` alias and updated command docs)

The remaining differences are now mostly architectural choices or low-risk behavior differences.

## Command Coverage Matrix

Legend:
- Parity: broadly equivalent user-visible behavior.
- Partial: command exists but behavior differs materially.
- Gap: missing or effectively non-functional.
- Intentional divergence: deliberate security or architecture change.

### Core Commands

- help / ? / apua: Parity
- version: Parity
- status / status watch: Parity
- who / who watch: Parity
- show|display config: Parity
- show|display DHCP_ARP: Parity
- set <param> <value>: Partial parity (see remaining gap below)
- save: Parity
- reset_to_default: Parity
- reboot: Parity
- exit / logout: Parity
- 73: Parity

### Radio/Test Commands

- radio on/off: Partial
  - mbed path called `RADIO_on`/`RADIO_off` directly.
  - FreeRTOS path relies on shared state/task behavior and queue ownership.
- TX_test (mbed) and test tx (FreeRTOS): Parity (implemented via shared queue-based RF test path)

### Observability Commands

- show static (mbed help): Parity via alias (`display static` -> `show buffers`)

### Security-Sensitive Commands

- dfu:
  - Intentional divergence: FreeRTOS supports DFU only on local serial context.
  - This is a security hardening improvement and should be kept.

## Remaining Gap (Pending)

### Runtime Radio Reconfigure Semantics (Medium Priority)

The `set` apply pipeline now performs immediate LAN and session side effects, but RF parameter changes still use a conservative model that may require reboot for full PHY reconfiguration parity with mbed's `RADIO_restart_if_necessary` path.

Potential follow-up:
1. Add an explicit `radio reapply` command that performs safe queue drain + SI4463 reconfigure + RX restart under task ownership.
2. Keep current reboot guidance as fallback.

## Notes on Intentional Divergence

- DFU restricted to local serial only is a deliberate security improvement and should remain out of telnet scope.
- Additional FreeRTOS-native diagnostics (show tasks, show memory, show buffers) are improvements and not regressions.
