# Web GUI

The modem serves a small status and configuration page on port 80. It is a single static page built into the firmware (`Application/Tasks/task_http.c`), with no external assets.

Open `http://<modem-ip>/` for a status page (radio incl. callsign, link quality, traffic, network/IP settings, system), refreshed every 2 s from `/status.json`, a **Configuration** tab and a **Console info** tab.
- **Console info** shows the output of the read-only console commands (`status`, `who`, `show config|dhcp|tasks|memory|buffers`, `radio diag`, `version`, `uptime`) exactly as the CLI prints them, via `GET /api/show?c=<command>` (streamed text, refreshed every 3 s).
- One static page in flash (about 8 KB, no external assets, light/dark theme, works on phones); RAM cost is a task stack plus about 1.5 KB of SRAM2. Served by `Application/Tasks/task_http.c` on W5500 sockets 6 and 7 (1 KB buffers each), one request per connection.
- **Configuration** edits callsign, mode, network ID, frequency, frequency shift, RF power, modulation, radio-on-at-start, modem IP and netmask, and offers *Save to flash*, *Radio on/off*, *Reboot* and *Factory reset*. Other parameters stay CLI-only.
- It reuses the CLI command handlers (same validation and safe-apply logic) behind an allowlist: `set <param> <value>`, `radio on|off`, `save`, `reboot`, `reset_to_default`. Endpoints: `GET /config.json`, `POST /api/cmd?t=<token>&c=<url-encoded command>`.
- **Ethernet side only, like telnet:** the server is part of the W5500's own TCP/IP stack, so it only sees traffic that arrived on the Ethernet port. Radio traffic is forwarded out onto the LAN and is never delivered to the modem's own sockets, so configuration cannot be reached over the radio link. Any host that can reach the modem's IP can use it (off-subnet hosts need a default route on the modem, as with telnet).
- Requests need a per-boot token (handed out by `/config.json` to local peers) so another web page cannot make your browser change settings (CSRF). There is no password, as with telnet; protect the LAN accordingly.
