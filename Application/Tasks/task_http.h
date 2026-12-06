/**
  ******************************************************************************
  * @file    task_http.h
  * @brief   Minimal HTTP status/configuration GUI for NPR-70
  ******************************************************************************
  * Tiny HTTP/1.1 server on TCP port 80 (W5500 sockets 6 and 7, 1 KB buffers each).
  *   GET /             single-page status GUI (static, lives in flash)
  *   GET /status.json  live status, polled by the page every 2 s
  *   GET /config.json  current settings + per-boot CSRF token
  *   POST /api/cmd?t=<token>&c=<url-encoded command>
  * Configuration reuses the CLI command handlers (same validation / apply logic) behind an
  * allowlist: "set <param> <value>", "radio on|off", "save", "reboot", "reset_to_default".
  * Reachability is the same as telnet: the server lives in the W5500's own TCP/IP stack, so it
  * only ever sees traffic that arrived on the Ethernet port, never radio traffic (off-subnet
  * peers work when the modem has a default route, as with telnet_routed). There is no password.
  ******************************************************************************
  */

#ifndef TASK_HTTP_H
#define TASK_HTTP_H

#ifdef __cplusplus
extern "C" {
#endif

#include "w5500_driver.h"

#define HTTP_TASK_STACK_WORDS   (352)
#define HTTP_PORT               (80)

int  HTTPTask_Init(W5500_Context_t *w5500_ctx);
void vHTTPTask(void *argument);

#ifdef __cplusplus
}
#endif

#endif /* TASK_HTTP_H */
