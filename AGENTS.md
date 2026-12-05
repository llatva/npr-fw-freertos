# AGENTS.md

This file defines default working conventions for coding agents in this repository.

## Firmware Versioning Policy

Firmware version is centralized in [Core/Inc/firmware_version.h](Core/Inc/firmware_version.h).

Use semantic format:
- `major.minor.subminor`
- `FW_VERSION_MAJOR`
- `FW_VERSION_MINOR`
- `FW_VERSION_SUBMINOR`

Rules:
1. Increment `FW_VERSION_SUBMINOR` for bug fixes, small behavior changes, and doc/observability changes.
2. Increment `FW_VERSION_MINOR` for backward-compatible feature additions; reset `FW_VERSION_SUBMINOR` to `0`.
3. Increment `FW_VERSION_MAJOR` for breaking changes or protocol/behavior changes that require coordinated rollout; reset `FW_VERSION_MINOR` and `FW_VERSION_SUBMINOR` to `0`.
4. Do not hardcode version strings elsewhere. Use `FW_VERSION` macro only.

## Sensible Agent Defaults

1. Keep changes minimal and scoped to the request.
2. Prefer preserving behavior unless a behavior change is explicitly requested.
3. Add concise comments only where intent is non-obvious.
4. Validate with `make build` after code changes.
5. Do not revert unrelated local changes.
6. Update docs when command behavior, configuration, or operational workflows change.
7. For feature work touching CLI or protocol behavior:
   - keep backward-compatible aliases when practical,
   - include clear operator-facing output for success/failure states.
8. For risky runtime transitions (radio/network):
   - prefer explicit safe-apply flows,
   - preserve queue/task ownership boundaries,
   - avoid silent failures.

## Commit Hygiene Guidance

When preparing commits:
1. Group related code and doc updates together.
2. Mention version impact in commit message when changing `firmware_version.h`.
3. Include build validation status in commit/PR description.
