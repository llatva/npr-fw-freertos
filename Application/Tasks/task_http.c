/**
  ******************************************************************************
  * @file    task_http.c
  * @brief   Minimal HTTP status GUI (see task_http.h)
  ******************************************************************************
  * Flash/RAM budget: the page is one const string in flash; the only RAM is a 448-byte
  * JSON buffer in SRAM2 and a small request buffer on the task stack. Connections are
  * served one request at a time and closed afterwards (Connection: close).
  ******************************************************************************
  */

#include "task_http.h"
#include "FreeRTOS.h"
#include "task.h"
#include "app_common.h"
#include "radio_core.h"
#include "cli_commands.h"
#include "firmware_version.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#define HTTP_NUM_SOCKETS     2U
#define HTTP_FIRST_SOCKET    6U
#define HTTP_POLL_MS         25U
#define HTTP_REQ_TIMEOUT_MS  5000U     /* connected but no request */
#define HTTP_CLOSE_TIMEOUT_MS 2000U    /* stuck in a closing state */
#define HTTP_CHUNK           512U
#define HTTP_TX_BUF_BYTES    1024U     /* sockets 6/7 TX buffer size (see W5500_ConfigureAppSockets) */

static W5500_Context_t *pw5500;
static char json_buf[576] PLACE_IN_SRAM2;      /* status JSON worst case is ~510 bytes */
static char req_buf[192] PLACE_IN_SRAM2;        /* request line + headers (first bytes) */
static uint8_t cli_resp[640] PLACE_IN_SRAM2;    /* CLI response buffer for config commands */
static uint32_t csrf_token;                     /* random per boot, handed out by /config.json */
static char hdr_buf[128] PLACE_IN_SRAM2;        /* response header; keeps the task stack (heap) small */

/* Page: static, in flash. Placeholders are filled client-side from /status.json
 * (elements carry data-k="<json key>"). */
static const char page_html[] =
"<!doctype html><html lang=en><head><meta charset=utf-8>"
"<meta name=viewport content='width=device-width,initial-scale=1'>"
"<title>NPR (New Packet Radio)</title><style>"
":root{--bg:#f3f5f8;--card:#fff;--fg:#1b2430;--mut:#6b7686;--line:#dde2ea;--acc:#0b63ce;--ok:#1a8d4a;--off:#8a94a3}"
"@media(prefers-color-scheme:dark){:root{--bg:#10151c;--card:#18202a;--fg:#e6ebf2;--mut:#93a0b2;--line:#263040;--acc:#5aa2ff;--ok:#42c27a;--off:#6b7686}}"
"*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--fg);font:15px/1.4 system-ui,-apple-system,Segoe UI,Roboto,sans-serif}"
"header{background:var(--card);border-bottom:1px solid var(--line);padding:12px 16px;display:flex;align-items:center;gap:12px;flex-wrap:wrap}"
"h1{font-size:18px;margin:0;font-weight:650}h1 span{color:var(--acc)}"
"nav{display:flex;gap:4px;margin-left:auto}nav a{padding:6px 12px;border-radius:6px;color:var(--mut);text-decoration:none;font-size:14px}"
"nav a{cursor:pointer}nav a.on{background:var(--acc);color:#fff}"
"main{max-width:960px;margin:0 auto;padding:16px;display:grid;gap:14px;grid-template-columns:repeat(auto-fit,minmax(260px,1fr))}"
".c{background:var(--card);border:1px solid var(--line);border-radius:10px;padding:14px 16px}"
".c h2{margin:0 0 8px;font-size:12px;letter-spacing:.06em;text-transform:uppercase;color:var(--mut);font-weight:600}"
".r{display:flex;justify-content:space-between;gap:12px;padding:5px 0;border-top:1px solid var(--line)}.r:first-of-type{border-top:0}"
".r b{font-weight:500;text-align:right;font-variant-numeric:tabular-nums}.r i{font-style:normal;color:var(--mut)}"
".p{display:inline-block;padding:1px 9px;border-radius:99px;font-size:13px;background:var(--off);color:#fff}.p.on{background:var(--ok)}"
"#e{display:none;background:#b3261e;color:#fff;text-align:center;padding:6px;font-size:14px}"
".f{display:grid;gap:8px;margin-top:6px}.f label{display:flex;justify-content:space-between;align-items:center;gap:10px;color:var(--mut)}"
"input,select{width:55%;padding:6px 8px;border:1px solid var(--line);border-radius:6px;background:var(--bg);color:var(--fg);font:inherit}"
"button{padding:7px 14px;border:0;border-radius:6px;background:var(--acc);color:#fff;font:inherit;cursor:pointer;margin:4px 6px 0 0}button.s{background:var(--off)}button.d{background:#b3261e}"
"pre{margin:8px 0 0;white-space:pre-wrap;font-size:12px;color:var(--mut)}.w{color:#b3761e;font-size:13px}"
"footer{text-align:center;color:var(--mut);font-size:12px;padding:8px 16px 24px}"
"</style></head><body><div id=e>Connection to modem lost - retrying...</div>"
"<header><h1>NPR <span data-k=call>-</span></h1><nav><a class=on id=t0 onclick=V(0)>Status</a><a id=t1 onclick=V(1)>Configuration</a><a id=t2 onclick=V(2)>Console info</a></nav></header>"
"<main id=st>"
"<section class=c><h2>Radio</h2>"
"<div class=r><i>Callsign</i><b data-k=call>-</b></div>"
"<div class=r><i>Radio</i><b><span class=p id=rp>-</span></b></div>"
"<div class=r><i>Mode</i><b data-k=mode>-</b></div>"
"<div class=r><i>Frequency</i><b><span data-k=freq>-</span> MHz</b></div>"
"<div class=r><i>RF power</i><b data-k=pwr>-</b></div>"
"<div class=r><i>Modulation</i><b data-k=mod>-</b></div>"
"<div class=r><i>Network ID</i><b data-k=net>-</b></div>"
"<div class=r><i>Temperature</i><b><span data-k=temp>-</span> &deg;C</b></div></section>"
"<section class=c><h2>Link</h2>"
"<div class=r><i>State</i><b data-k=link>-</b></div>"
"<div class=r><i>Client ID</i><b data-k=cid>-</b></div>"
"<div class=r><i>RSSI down</i><b><span data-k=rssi>-</span> dBm</b></div>"
"<div class=r><i>BER down</i><b><span data-k=ber>-</span> %</b></div></section>"
"<section class=c><h2>Traffic (IPv4 packets)</h2>"
"<div class=r><i>LAN &rarr; radio</i><b data-k=rxe>-</b></div>"
"<div class=r><i>Radio TX</i><b data-k=txr>-</b></div>"
"<div class=r><i>Radio RX</i><b data-k=rxr>-</b></div></section>"
"<section class=c><h2>Network</h2>"
"<div class=r><i>IP address</i><b data-k=ip>-</b></div>"
"<div class=r><i>Netmask</i><b data-k=mask>-</b></div>"
"<div class=r><i>Default route</i><b data-k=gw>-</b></div>"
"<div class=r><i>DNS</i><b data-k=dns>-</b></div>"
"<div class=r><i>DHCP server</i><b data-k=dhcp>-</b></div>"
"<div class=r><i>Radio IP pool</i><b data-k=pool>-</b></div>"
"<div class=r><i>MAC</i><b data-k=mac>-</b></div></section>"
"<section class=c><h2>System</h2>"
"<div class=r><i>Firmware</i><b data-k=fw>-</b></div>"
"<div class=r><i>Uptime</i><b id=up>-</b></div>"
"<div class=r><i>Free heap</i><b><span data-k=heap>-</span> B</b></div></section>"
"</main>"
"<main id=cfg style=display:none><section class=c><h2>Settings</h2><div class=f id=ff></div>"
"<p class=w>Changing the modem IP disconnects this page. Radio settings apply at once; use Save to keep them after a reboot.</p>"
"<button onclick=A()>Apply changes</button><button class=s onclick=\"C('save').then(L)\">Save to flash</button>"
"<button class=s onclick=\"C('radio on').then(L)\">Radio on</button><button class=s onclick=\"C('radio off').then(L)\">Radio off</button>"
"<button class=d onclick=\"confirm('Reboot the modem?')&&C('reboot').then(L)\">Reboot</button>"
"<button class=d onclick=\"confirm('Restore factory defaults and reboot?')&&C('reset_to_default').then(L)\">Factory reset</button>"
"<pre id=lg></pre></section></main>"
"<main id=det style=display:none><section class=c style=grid-column:1/-1><h2>Console info</h2>"
"<select id=sc onchange=D() style=width:auto><option>status<option>who<option>show config<option>radio diag<option>show dhcp<option>show tasks<option>show memory<option>show buffers<option>version<option>uptime</select>"
"<pre id=dt></pre></section></main>"
"<footer><div>Updates every 2 s &middot; configuration from the Ethernet side only</div>"
"<div>Firmware version: " FW_VERSION_SEMVER " (FreeRTOS)</div>"
"<div>Original NPR protocol, hardware & firmware by Guillaume F4HDK, FreeRTOS fw port by Lasse OH3HZB.</div></footer>"
"<script>"
"function T(s){var d=Math.floor(s/86400),h=Math.floor(s%86400/3600),m=Math.floor(s%3600/60);"
"return (d?d+'d ':'')+h+'h '+m+'m '+s%60+'s'}"
"function U(){fetch('/status.json',{cache:'no-store'}).then(function(r){return r.json()}).then(function(j){"
"document.getElementById('e').style.display='none';"
"document.querySelectorAll('[data-k]').forEach(function(n){var v=j[n.dataset.k];if(v!==undefined)n.textContent=v});"
"var p=document.getElementById('rp');p.textContent=j.radio;p.className='p'+(j.radio=='on'?' on':'');"
"document.getElementById('up').textContent=T(j.up);document.title='NPR '+j.call;"
"}).catch(function(){document.getElementById('e').style.display='block'})}"
"var K,TK,FS=[['call','callsign','text'],['m','is_master','yes|no'],['net','network_id','number'],['freq','frequency','text'],['shift','freq_shift','text'],"
"['pwr','RF_power','number'],['mod','modulation','11|12|13|14|20|21|22|23|24'],['ron','radio_on_at_start','yes|no'],['ip','modem_IP','text'],['mask','netmask','text']];"
"function L(t){document.getElementById('lg').textContent=t+'\\n'+document.getElementById('lg').textContent}"
"function C(c){return fetch('/api/cmd?t='+TK+'&c='+encodeURIComponent(c),{method:'POST'}).then(function(r){return r.text()})}"
"function A(){var p=Promise.resolve();FS.forEach(function(f){var v=document.getElementById('f_'+f[0]).value.trim();"
"if(v!=K[f[0]])p=p.then(function(){return C('set '+f[1]+' '+v)}).then(L)});p.then(function(){return fetch('/config.json')}).then(function(r){return r.json()}).then(function(j){K=j})}"
"var TB=0;function D(){fetch('/api/show?c='+encodeURIComponent(document.getElementById('sc').value),{cache:'no-store'}).then(function(r){return r.text()}).then(function(t){document.getElementById('dt').textContent=t})}"
"function V(n){TB=n;['st','cfg','det'].forEach(function(id,i){document.getElementById(id).style.display=i==n?'grid':'none'});"
"for(var i=0;i<3;i++)document.getElementById('t'+i).className=i==n?'on':'';if(n==2)D();"
"if(n==1)fetch('/config.json',{cache:'no-store'}).then(function(r){if(!r.ok)throw 0;return r.json()}).then(function(j){K=j;TK=j.tok;var h='';"
"FS.forEach(function(f){h+='<label>'+f[1]+(f[2].indexOf('|')>0?'<select id=f_'+f[0]+'>'+f[2].split('|').map(function(o){return '<option'+(o==j[f[0]]?' selected':'')+'>'+o+'</option>'}).join('')+'</select>':'<input id=f_'+f[0]+' value=\"'+j[f[0]]+'\">')+'</label>'});"
"document.getElementById('ff').innerHTML=h}).catch(function(){document.getElementById('ff').innerHTML='<p class=w>Configuration is not available right now.</p>'})}"
"U();setInterval(U,2000);setInterval(function(){if(TB==2)D()},3000)"
"</script></body></html>";

/* ---- W5500 helpers ------------------------------------------------------------- */

static void sock_cmd(uint8_t sock, uint8_t cmd)
{
    (void)W5500_ExecCommand(pw5500, sock, cmd);
}

/* Open a listening TCP socket without touching the buffer sizes (set in ConfigureAppSockets) */
static void http_listen(uint8_t sock)
{
    uint8_t blk = W5500_SOCKET_REG_BLOCK(sock);
    W5500_WriteByte(pw5500, W5500_Sn_MR, blk, W5500_Sn_MR_TCP);
    W5500_WriteByte(pw5500, W5500_Sn_PORT0, blk, (HTTP_PORT >> 8) & 0xFF);
    W5500_WriteByte(pw5500, W5500_Sn_PORT0 + 1, blk, HTTP_PORT & 0xFF);
    sock_cmd(sock, W5500_Sn_CR_OPEN);
    vTaskDelay(pdMS_TO_TICKS(5));
    sock_cmd(sock, W5500_Sn_CR_LISTEN);
}

/* Wait until everything queued has been sent and acknowledged (TX free space back to full), so the
 * following DISCON cannot cut the response short (browser: ERR_CONTENT_LENGTH_MISMATCH). */
static void http_flush(uint8_t sock)
{
    for (uint32_t waited = 0; waited < 2000U; waited += 2U) {
        uint8_t st = W5500_GetSocketStatus(pw5500, sock);
        if (W5500_GetTxFreeSize(pw5500, sock) >= HTTP_TX_BUF_BYTES ||
            (st != W5500_SOCK_ESTABLISHED && st != W5500_SOCK_CLOSE_WAIT)) {
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(2));
    }
}

/* Queue data into the socket TX buffer in chunks, waiting for free space. 0 = ok. */
static int http_send(uint8_t sock, const void *data, uint16_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t waited = 0;

    while (len > 0U) {
        uint16_t room = W5500_GetTxFreeSize(pw5500, sock);
        uint16_t n = (len < HTTP_CHUNK) ? len : HTTP_CHUNK;
        if (n > room) { n = room; }
        if (n == 0U) {
            uint8_t st = W5500_GetSocketStatus(pw5500, sock);
            if ((st != W5500_SOCK_ESTABLISHED && st != W5500_SOCK_CLOSE_WAIT) || waited > 2000U) {
                return -1;
            }
            vTaskDelay(pdMS_TO_TICKS(5));
            waited += 5U;
            continue;
        }
        if (W5500_SendData(pw5500, sock, p, n) != HAL_OK) { return -1; }
        p += n;
        len = (uint16_t)(len - n);
    }
    return 0;
}

static void http_reply(uint8_t sock, const char *status, const char *ctype, const char *body, uint16_t blen)
{
    char *hdr = hdr_buf;
    int n = snprintf(hdr, sizeof(hdr_buf),
                     "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %u\r\n"
                     "Cache-Control: no-store\r\nConnection: close\r\n\r\n",
                     status, ctype, (unsigned)blen);
    if (n > 0 && http_send(sock, hdr, (uint16_t)n) == 0 && blen > 0U) {
        (void)http_send(sock, body, blen);
    }
}

/* ---- Status JSON --------------------------------------------------------------- */

static void ip_txt(char *dst, uint32_t ip)      /* dst >= 16 bytes */
{
    snprintf(dst, 16, "%u.%u.%u.%u", (unsigned)((ip >> 24) & 0xFFU), (unsigned)((ip >> 16) & 0xFFU),
             (unsigned)((ip >> 8) & 0xFFU), (unsigned)(ip & 0xFFU));
}

static uint16_t build_status_json(void)
{
    static const char *const link_txt[] = { "Disconnected", "Waiting", "Connected", "Rejected" };
    char call[16];
    uint32_t ip = LAN_conf_applied.LAN_modem_IP;
    uint32_t up_s = xTaskGetTickCount() / configTICK_RATE_HZ;
    unsigned lk = (my_client_radio_connexion_state > 3U) ? 0U : my_client_radio_connexion_state;
    char ip_s[16], mask_s[16], gw_s[16] = "off", dns_s[16] = "off", pool_s[28] = "-";
    char rssi_txt[12] = "--", ber_txt[12] = "--";    /* shown as "--" until the client has link data */
    int n = 0;

    /* Callsign comes from user input: keep JSON/HTML-safe characters only */
    for (int i = 0; i < 15; i++) {
        char c = CONF_radio_my_callsign[2 + i];
        if (c == 0) { call[i] = 0; break; }
        call[i] = ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-' || c == '/') ? c : '?';
        call[i + 1] = 0;
    }
    call[15] = 0;

    ip_txt(ip_s, ip);
    ip_txt(mask_s, LAN_conf_applied.LAN_subnet_mask);
    if (LAN_conf_applied.LAN_def_route_activ) { ip_txt(gw_s, LAN_conf_applied.LAN_def_route); }
    if (LAN_conf_applied.LAN_DNS_activ) { ip_txt(dns_s, LAN_conf_applied.LAN_DNS_value); }
    if (is_TDMA_master && CONF_radio.master_FDD < 2U) {
        char b[16];
        ip_txt(b, CONF_radio_IP_start);
        snprintf(pool_s, sizeof(pool_s), "%s +%lu", b, (unsigned long)CONF_radio_IP_size);
    }

    if (!is_TDMA_master && RSSI_stat_pkt_nb > 0U) {
        int rssi10 = (int)(((int32_t)G_downlink_RSSI * 10) / 512) - 1360;     /* tenths of dBm */
        int ber100 = (int)(((uint32_t)G_downlink_BER * 100U) / 500U);          /* hundredths of % */
        snprintf(rssi_txt, sizeof(rssi_txt), "%s%d.%d", (rssi10 < 0 && rssi10 > -10) ? "-" : "",
                 rssi10 / 10, (rssi10 < 0 ? -rssi10 : rssi10) % 10);
        snprintf(ber_txt, sizeof(ber_txt), "%d.%02d", ber100 / 100, ber100 % 100);
    }

    n = snprintf(json_buf, sizeof(json_buf),
        "{\"call\":\"%s\",\"mode\":\"%s\",\"radio\":\"%s\",\"freq\":\"%u.%03u\",\"pwr\":%u,\"mod\":%u,\"net\":%u,"
        "\"temp\":%d,\"link\":\"%s\",\"cid\":%u,\"rssi\":\"%s\",\"ber\":\"%s\","
        "\"rxe\":%lu,\"txr\":%lu,\"rxr\":%lu,\"fw\":\"%s\",\"ip\":\"%s\",\"mask\":\"%s\",\"gw\":\"%s\",\"dns\":\"%s\","
        "\"dhcp\":\"%s\",\"pool\":\"%s\",\"mac\":\"%02X:%02X:%02X:%02X:%02X:%02X\",\"up\":%lu,\"heap\":%lu}",
        call, is_TDMA_master ? "master" : "client", CONF_radio.state_ON_OFF ? "on" : "off",
        (unsigned)(420U + CONF_frequency_HD / 1000U), (unsigned)(CONF_frequency_HD % 1000U),
        (unsigned)CONF_radio_PA_PWR, (unsigned)CONF_radio.modulation, (unsigned)CONF_radio_network_ID,
        (int)G_temperature_SI4463, link_txt[lk], (unsigned)my_radio_client_ID,
        rssi_txt, ber_txt,
        (unsigned long)RX_Eth_IPv4_counter, (unsigned long)TX_radio_IPv4_counter,
        (unsigned long)RX_radio_IPv4_counter, FW_VERSION, ip_s, mask_s, gw_s, dns_s,
        LAN_conf_applied.DHCP_server_active ? "on" : "off", pool_s,
        CONF_modem_MAC[0], CONF_modem_MAC[1], CONF_modem_MAC[2], CONF_modem_MAC[3], CONF_modem_MAC[4], CONF_modem_MAC[5],
        (unsigned long)up_s, (unsigned long)xPortGetFreeHeapSize());
    if (n < 0) { n = 0; }
    if (n > (int)sizeof(json_buf) - 1) { n = (int)sizeof(json_buf) - 1; }
    return (uint16_t)n;
}

/* ---- Configuration  ----------------------------------------- */

static uint16_t build_config_json(void)
{
    static const char *const fdd[] = { "no", "down", "up" };
    int16_t sh = CONF_freq_shift;
    uint32_t ip = LAN_conf_applied.LAN_modem_IP, mk = LAN_conf_applied.LAN_subnet_mask;
    char call[16];
    int n;

    if (csrf_token == 0U) {        /* first use: mix chip UID, tick and the free-running microsecond timer */
        csrf_token = HAL_GetUIDw0() ^ (HAL_GetUIDw1() * 2654435761U) ^ HAL_GetUIDw2() ^
                     (xTaskGetTickCount() * 40503U) ^ (TIM2->CNT << 3);
        if (csrf_token == 0U) { csrf_token = 1U; }
    }
    for (int i = 0; i < 15; i++) {
        char c = CONF_radio_my_callsign[2 + i];
        call[i] = ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-' || c == '/') ? c : 0;
        if (call[i] == 0) { call[i + 1] = 0; break; }
    }
    call[15] = 0;

    n = snprintf(json_buf, sizeof(json_buf),
        "{\"tok\":\"%08lX\",\"call\":\"%s\",\"m\":\"%s\",\"net\":%u,\"freq\":\"%u.%03u\",\"shift\":\"%s%d.%03d\","
        "\"pwr\":%u,\"mod\":%u,\"ron\":\"%s\",\"fdd\":\"%s\",\"ip\":\"%u.%u.%u.%u\",\"mask\":\"%u.%u.%u.%u\"}",
        (unsigned long)csrf_token, call, is_TDMA_master ? "yes" : "no", (unsigned)CONF_radio_network_ID,
        (unsigned)(420U + CONF_frequency_HD / 1000U), (unsigned)(CONF_frequency_HD % 1000U),
        sh < 0 ? "-" : "", (int)((sh < 0 ? -sh : sh) / 1000), (int)((sh < 0 ? -sh : sh) % 1000),
        (unsigned)CONF_radio_PA_PWR, (unsigned)CONF_radio.modulation,
        CONF_radio.default_state_ON_OFF ? "yes" : "no", fdd[CONF_radio.master_FDD > 2U ? 0U : CONF_radio.master_FDD],
        (unsigned)((ip >> 24) & 0xFFU), (unsigned)((ip >> 16) & 0xFFU), (unsigned)((ip >> 8) & 0xFFU), (unsigned)(ip & 0xFFU),
        (unsigned)((mk >> 24) & 0xFFU), (unsigned)((mk >> 16) & 0xFFU), (unsigned)((mk >> 8) & 0xFFU), (unsigned)(mk & 0xFFU));
    if (n < 0) { n = 0; }
    if (n > (int)sizeof(json_buf) - 1) { n = (int)sizeof(json_buf) - 1; }
    return (uint16_t)n;
}

/* Collects what the CLI prints so it can be returned as the HTTP body */
static uint16_t cap_len;
static void cap_out(const uint8_t *data, uint16_t len, void *user)
{
    (void)user;
    while (len > 0U && cap_len < sizeof(json_buf) - 1U) {
        json_buf[cap_len++] = (char)*data++;
        len--;
    }
    json_buf[cap_len] = 0;
}

/* Percent-decode src (up to delimiter '&' / end) into dst; returns 0 on overflow or control characters */
static int url_decode(const char *src, char *dst, size_t dst_size)
{
    size_t o = 0;
    while (*src != 0 && *src != '&') {
        char c = *src++;
        if (c == '%' && src[0] != 0 && src[1] != 0) {
            unsigned v = 0;
            for (int k = 0; k < 2; k++) {
                char h = *src++;
                v <<= 4;
                v |= (h >= '0' && h <= '9') ? (unsigned)(h - '0') : (h >= 'a' && h <= 'f') ? (unsigned)(h - 'a' + 10) : (h >= 'A' && h <= 'F') ? (unsigned)(h - 'A' + 10) : 0U;
            }
            c = (char)v;
        } else if (c == '+') {
            c = ' ';
        }
        if ((unsigned char)c < 0x20U || (unsigned char)c > 0x7EU || o + 1U >= dst_size) { return 0; }
        dst[o++] = c;
    }
    dst[o] = 0;
    return 1;
}

static const char *query_param(const char *q, const char *key)    /* q: text after '?' */
{
    size_t kl = strlen(key);
    while (q != NULL && *q != 0) {
        if (strncmp(q, key, kl) == 0 && q[kl] == '=') { return q + kl + 1; }
        q = strchr(q, '&');
        if (q != NULL) { q++; }
    }
    return NULL;
}

static int cmd_allowed(const char *c)
{
    return strncmp(c, "set ", 4) == 0 || strcmp(c, "radio on") == 0 || strcmp(c, "radio off") == 0 ||
           strcmp(c, "save") == 0 || strcmp(c, "reboot") == 0 || strcmp(c, "reset_to_default") == 0;
}

/* Returns 1 if the modem must reboot after the reply has been sent */
static int http_config_cmd(uint8_t sock, const char *query)
{
    char cmd[96];
    const char *t = query_param(query, "t");
    const char *c = query_param(query, "c");
    CLI_Context_t ctx;
    int res;
    int reboot = 0;

    if (csrf_token == 0U || t == NULL || strtoul(t, NULL, 16) != csrf_token || c == NULL ||
        !url_decode(c, cmd, sizeof(cmd)) || !cmd_allowed(cmd)) {
        http_reply(sock, "400 Bad Request", "text/plain", "Rejected", 8);
        return 0;
    }

    cap_len = 0;
    json_buf[0] = 0;
    CLI_Init(&ctx, cap_out, NULL, cli_resp, sizeof(cli_resp));
    res = CLI_ProcessCommand(&ctx, cmd);
    reboot = (res == 2);
    if (cap_len == 0U) {
        strcpy(json_buf, "OK\r\n");
        cap_len = 4;
    }
    http_reply(sock, (strncmp(json_buf, "ERROR", 5) == 0 || strncmp(json_buf, "Usage", 5) == 0) ? "400 Bad Request" : "200 OK",
               "text/plain", json_buf, cap_len);
    return reboot;
}

/* ---- Console info: read-only CLI commands, streamed as text (no Content-Length, closed at end) ---- */

static uint8_t show_sock;
static int show_err;

static void stream_out(const uint8_t *data, uint16_t len, void *user)
{
    (void)user;
    if (!show_err && http_send(show_sock, data, len) != 0) { show_err = 1; }
}

static int show_allowed(const char *c)
{
    static const char *const ok[] = { "status", "who", "show config", "radio diag", "show dhcp",
                                      "show tasks", "show memory", "show buffers", "version", "uptime" };
    for (unsigned i = 0; i < sizeof(ok) / sizeof(ok[0]); i++) {
        if (strcmp(c, ok[i]) == 0) { return 1; }
    }
    return 0;
}

static void http_show(uint8_t sock, const char *query)
{
    static const char hdr[] = "HTTP/1.1 200 OK\r\nContent-Type: text/plain; charset=utf-8\r\n"
                              "Cache-Control: no-store\r\nConnection: close\r\n\r\n";
    char cmd[32];
    const char *c = query_param(query, "c");
    CLI_Context_t ctx;

    if (c == NULL || !url_decode(c, cmd, sizeof(cmd)) || !show_allowed(cmd)) {
        http_reply(sock, "400 Bad Request", "text/plain", "Rejected", 8);
        return;
    }
    show_sock = sock;
    show_err = 0;
    if (http_send(sock, hdr, (uint16_t)(sizeof(hdr) - 1U)) != 0) { return; }
    CLI_Init(&ctx, stream_out, NULL, cli_resp, sizeof(cli_resp));
    (void)CLI_ProcessCommand(&ctx, cmd);
}

/* ---- Request handling ---------------------------------------------------------- */

static int http_serve(uint8_t sock, uint16_t rx_size)       /* 1 = reboot requested */
{
    char *req = req_buf;
    uint16_t n = (rx_size < sizeof(req_buf) - 1U) ? rx_size : (uint16_t)(sizeof(req_buf) - 1U);
    int post;

    if (W5500_RecvData(pw5500, sock, (uint8_t *)req, n) != HAL_OK) { return 0; }
    req[n] = 0;

    post = (strncmp(req, "POST ", 5) == 0);
    if (!post && strncmp(req, "GET ", 4) != 0) {
        http_reply(sock, "405 Method Not Allowed", "text/plain", "Method Not Allowed", 18);
        return 0;
    }
    char *path = req + (post ? 5 : 4);
    char *end = path;
    char *query = NULL;
    while (*end != 0 && *end != ' ' && *end != '\r' && *end != '\n') {
        if (*end == '?' && query == NULL) { *end = 0; query = end + 1; }
        end++;
    }
    *end = 0;

    if (post) {
        if (strcmp(path, "/api/cmd") == 0 && query != NULL) { return http_config_cmd(sock, query); }
        http_reply(sock, "404 Not Found", "text/plain", "Not Found", 9);
    } else if (strcmp(path, "/") == 0 || strcmp(path, "/index.html") == 0) {
        http_reply(sock, "200 OK", "text/html; charset=utf-8", page_html, (uint16_t)(sizeof(page_html) - 1U));
    } else if (strcmp(path, "/status.json") == 0) {
        uint16_t jl = build_status_json();
        http_reply(sock, "200 OK", "application/json", json_buf, jl);
    } else if (strcmp(path, "/api/show") == 0 && query != NULL) {
        http_show(sock, query);
    } else if (strcmp(path, "/config.json") == 0) {
        uint16_t jl = build_config_json();
        http_reply(sock, "200 OK", "application/json", json_buf, jl);
    } else if (strcmp(path, "/favicon.ico") == 0) {
        http_reply(sock, "204 No Content", "image/x-icon", NULL, 0);
    } else {
        http_reply(sock, "404 Not Found", "text/plain", "Not Found", 9);
    }
    return 0;
}

/* ---- Task ----------------------------------------------------------------------- */

int HTTPTask_Init(W5500_Context_t *w5500_ctx)
{
    pw5500 = w5500_ctx;
    return 0;
}

void vHTTPTask(void *argument)
{
    TickType_t since[HTTP_NUM_SOCKETS];
    uint8_t last_st[HTTP_NUM_SOCKETS];
    (void)argument;

    /* The Ethernet task sizes all W5500 socket buffers first; opening before that would be undone */
    while (!W5500_AppSocketsReady) { vTaskDelay(pdMS_TO_TICKS(100)); }

    for (unsigned i = 0; i < HTTP_NUM_SOCKETS; i++) { since[i] = xTaskGetTickCount(); last_st[i] = 0xFF; }

    for (;;) {
        for (unsigned i = 0; i < HTTP_NUM_SOCKETS; i++) {
            uint8_t sock = (uint8_t)(HTTP_FIRST_SOCKET + i);
            uint8_t st = W5500_GetSocketStatus(pw5500, sock);
            TickType_t now = xTaskGetTickCount();
            uint32_t age_ms;

            if (st != last_st[i]) { last_st[i] = st; since[i] = now; }
            age_ms = (uint32_t)(now - since[i]) * portTICK_PERIOD_MS;

            switch (st) {
            case W5500_SOCK_CLOSED:
                http_listen(sock);
                break;
            case W5500_SOCK_INIT:
                sock_cmd(sock, W5500_Sn_CR_LISTEN);
                break;
            case W5500_SOCK_ESTABLISHED:
            case W5500_SOCK_CLOSE_WAIT: {
                uint16_t rx = W5500_GetRxSize(pw5500, sock);
                if (rx > 0U) {
                    int reboot = http_serve(sock, rx);
                    http_flush(sock);
                    sock_cmd(sock, W5500_Sn_CR_DISCON);
                    if (reboot) {                       /* let the reply leave before resetting */
                        vTaskDelay(pdMS_TO_TICKS(400));
                        NVIC_SystemReset();
                    }
                } else if (st == W5500_SOCK_CLOSE_WAIT || age_ms > HTTP_REQ_TIMEOUT_MS) {
                    sock_cmd(sock, W5500_Sn_CR_DISCON);
                }
                break;
            }
            case W5500_SOCK_LISTEN:
                break;
            default:                                   /* SYN*, FIN_WAIT, CLOSING, TIME_WAIT, LAST_ACK */
                if (age_ms > HTTP_CLOSE_TIMEOUT_MS) { sock_cmd(sock, W5500_Sn_CR_CLOSE); }
                break;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(HTTP_POLL_MS));
    }
}
