/*
 * Setup over the board's own Wi-Fi: with no settings (a firmware flashed from a browser), or BOOT held while it
 * starts, the board opens a hotspot whose name and password it shows, and serves a form at http://192.168.4.1 for the
 * Wi-Fi, the hub's address, the watch's token and the agent. Saving writes them to NVS (config.c) and restarts.
 */
#include "setup.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "ui.h"

static const char *TAG = "setup";

/* The form. Secrets are never sent back: an empty password or token field keeps what's saved. */
static const char PAGE_HEAD[] =
    "<!doctype html><html><head><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
    "<title>Chums Charm setup</title><style>body{font-family:system-ui,sans-serif;background:#000;color:#f2efff;"
    "max-width:480px;margin:0 auto;padding:16px}label{display:block;margin:14px 0 4px;color:#8b84a8}"
    "input,select{width:100%;box-sizing:border-box;padding:10px;font-size:16px;border-radius:10px;border:1px solid #333;"
    "background:#1a1530;color:#f2efff}button{margin-top:20px;width:100%;padding:12px;font-size:17px;border:0;"
    "border-radius:22px;background:#F5902F;color:#000}small{color:#8b84a8}</style></head><body>"
    "<h2>Chums Charm</h2><form method=post action=/save>";

static const char PAGE_TAIL[] =
    "<label>Time zone</label><select name=tz id=tz>"
    "<option value='UTC0'>UTC</option>"
    "<option value='EST5EDT,M3.2.0,M11.1.0'>US Eastern</option>"
    "<option value='CST6CDT,M3.2.0,M11.1.0'>US Central</option>"
    "<option value='MST7MDT,M3.2.0,M11.1.0'>US Mountain</option>"
    "<option value='MST7'>US Arizona</option>"
    "<option value='PST8PDT,M3.2.0,M11.1.0'>US Pacific</option>"
    "<option value='AKST9AKDT,M3.2.0,M11.1.0'>Alaska</option>"
    "<option value='HST10'>Hawaii</option>"
    "<option value='AST4'>Puerto Rico</option>"
    "<option value='GMT0BST,M3.5.0/1,M10.5.0'>UK, Ireland</option>"
    "<option value='CET-1CEST,M3.5.0,M10.5.0/3'>Central Europe</option>"
    "<option value='EET-2EEST,M3.5.0/3,M10.5.0/4'>Eastern Europe</option>"
    "<option value='IST-5:30'>India</option>"
    "<option value='CST-8'>China, Singapore</option>"
    "<option value='JST-9'>Japan, Korea</option>"
    "<option value='AEST-10AEDT,M10.1.0,M4.1.0/3'>Sydney, Melbourne</option>"
    "</select>"
    "<button>Save and restart</button></form>"
    "<p><small>The token is the watch's token from your Mac. In Terminal: "
    "<code>python3 -c 'import json,os;print(json.load(open(os.path.expanduser(\"~/.chums/config.json\")))[\"watchToken\"])'</code>"
    " The address is your hub's Tailscale Funnel address (publicURL in the same file).</small></p>"
    "<script>var z={'America/New_York':1,'America/Detroit':1,'America/Toronto':1,'America/Chicago':2,"
    "'America/Denver':3,'America/Phoenix':4,'America/Los_Angeles':5,'America/Vancouver':5,'America/Anchorage':6,"
    "'Pacific/Honolulu':7,'America/Puerto_Rico':8,'Europe/London':9,'Europe/Dublin':9,'Europe/Paris':10,"
    "'Europe/Berlin':10,'Europe/Madrid':10,'Europe/Rome':10,'Europe/Amsterdam':10,'Europe/Athens':11,"
    "'Europe/Helsinki':11,'Asia/Kolkata':12,'Asia/Shanghai':13,'Asia/Singapore':13,'Asia/Tokyo':14,'Asia/Seoul':14,"
    "'Australia/Sydney':15,'Australia/Melbourne':15};var t=document.getElementById('tz'),cur=t.dataset.cur;"
    "for(var o of t.options)if(o.value===cur)o.selected=true;"
    "if(cur==='UTC0'){var i=z[Intl.DateTimeFormat().resolvedOptions().timeZone];if(i)t.selectedIndex=i}</script>"
    "</body></html>";

/* Writes s HTML-escaped. */
static void put_escaped(httpd_req_t *req, const char *s)
{
    char buf[8];
    for (; *s; s++) {
        const char *e = *s == '<' ? "&lt;" : *s == '>' ? "&gt;" : *s == '&' ? "&amp;" : *s == '\'' ? "&#39;" : *s == '"' ? "&quot;" : NULL;
        if (e) httpd_resp_sendstr_chunk(req, e);
        else { buf[0] = *s; buf[1] = 0; httpd_resp_sendstr_chunk(req, buf); }
    }
}

static void field(httpd_req_t *req, const char *label, const char *name, const char *type, const char *value, const char *hint)
{
    httpd_resp_sendstr_chunk(req, "<label>");
    httpd_resp_sendstr_chunk(req, label);
    httpd_resp_sendstr_chunk(req, "</label><input name=");
    httpd_resp_sendstr_chunk(req, name);
    httpd_resp_sendstr_chunk(req, " type=");
    httpd_resp_sendstr_chunk(req, type);
    httpd_resp_sendstr_chunk(req, " autocapitalize=off autocorrect=off placeholder='");
    put_escaped(req, hint);
    httpd_resp_sendstr_chunk(req, "' value='");
    put_escaped(req, value);
    httpd_resp_sendstr_chunk(req, "'>");
}

static esp_err_t get_root(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html");
    httpd_resp_sendstr_chunk(req, PAGE_HEAD);
    field(req, "Wi-Fi network (2.4 GHz)", "ssid", "text", g_cfg.ssid, "Home");
    field(req, "Wi-Fi password", "pass", "password", "", g_cfg.pass[0] ? "(saved; leave empty to keep it)" : "");
    field(req, "Hub address", "hub", "url", g_cfg.hub, "https://your-mac.your-tailnet.ts.net");
    field(req, "Watch token", "token", "password", "", g_cfg.token[0] ? "(saved; leave empty to keep it)" : "");
    field(req, "Agent id", "agent", "text", g_cfg.agent, "garfield");
    field(req, "Agent name", "name", "text", g_cfg.name, "Garfield");
    /* the time zone select, with the saved rule in data-cur for its script */
    const char *tail = PAGE_TAIL;
    const char *at = strstr(tail, "id=tz>");
    httpd_resp_send_chunk(req, tail, at - tail);
    httpd_resp_sendstr_chunk(req, "id=tz data-cur='");
    put_escaped(req, g_cfg.tz);
    httpd_resp_sendstr_chunk(req, "'>");
    httpd_resp_sendstr_chunk(req, at + strlen("id=tz>"));
    return httpd_resp_sendstr_chunk(req, NULL);
}

static int hex(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* The value of `key` in a urlencoded body, decoded into out; false when it isn't there. */
static bool form_value(const char *body, const char *key, char *out, size_t n)
{
    size_t klen = strlen(key);
    for (const char *p = body; p && *p; p = strchr(p, '&') ? strchr(p, '&') + 1 : NULL) {
        if (strncmp(p, key, klen) || p[klen] != '=') continue;
        size_t o = 0;
        for (const char *v = p + klen + 1; *v && *v != '&' && o + 1 < n; v++) {
            if (*v == '+') out[o++] = ' ';
            else if (*v == '%' && hex(v[1]) >= 0 && hex(v[2]) >= 0) { out[o++] = (char)(hex(v[1]) * 16 + hex(v[2])); v += 2; }
            else out[o++] = *v;
        }
        out[o] = 0;
        return true;
    }
    return false;
}

static void restart_soon(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(1500));
    esp_restart();
}

static esp_err_t post_save(httpd_req_t *req)
{
    if (req->content_len > 2048) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "too long");
    char body[2049];
    int n = 0, r;
    while (n < (int)req->content_len && (r = httpd_req_recv(req, body + n, req->content_len - n)) > 0) n += r;
    body[n] = 0;

    charm_config_t c = g_cfg;
    char v[200];
    if (form_value(body, "ssid", v, sizeof v)) snprintf(c.ssid, sizeof c.ssid, "%s", v);
    if (form_value(body, "pass", v, sizeof v) && v[0]) snprintf(c.pass, sizeof c.pass, "%s", v);
    if (form_value(body, "hub", v, sizeof v)) snprintf(c.hub, sizeof c.hub, "%s", v);
    if (form_value(body, "token", v, sizeof v) && v[0]) snprintf(c.token, sizeof c.token, "%s", v);
    if (form_value(body, "agent", v, sizeof v) && v[0]) snprintf(c.agent, sizeof c.agent, "%s", v);
    if (form_value(body, "name", v, sizeof v) && v[0]) snprintf(c.name, sizeof c.name, "%s", v);
    if (form_value(body, "tz", v, sizeof v) && v[0]) snprintf(c.tz, sizeof c.tz, "%s", v);
    if (!c.ssid[0] || !c.hub[0] || !c.token[0]) {
        httpd_resp_set_type(req, "text/html");
        return httpd_resp_sendstr(req, "<meta name=viewport content='width=device-width'><body style='font-family:system-ui'>"
                                       "<p>The Wi-Fi network, the hub address and the token are all needed.</p>"
                                       "<p><a href=/>Back</a></p>");
    }
    if (config_save(&c) != ESP_OK) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "couldn't save");
    httpd_resp_set_type(req, "text/html");
    httpd_resp_sendstr(req, "<meta name=viewport content='width=device-width'><body style='font-family:system-ui;"
                            "background:#000;color:#f2efff'><h2>Saved</h2><p>The board restarts and joins your Wi-Fi. "
                            "You can leave this network now.</p>");
    ui_caption("Saved. Restarting...");
    xTaskCreate(restart_soon, "restart", 2048, NULL, 5, NULL);
    return ESP_OK;
}

void setup_start(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_ap();
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));

    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    char ssid[32], pass[12];
    snprintf(ssid, sizeof ssid, "Chums-Charm-%02X%02X", mac[4], mac[5]);
    snprintf(pass, sizeof pass, "%08lu", (unsigned long)(esp_random() % 100000000UL));   /* new at every setup */
    wifi_config_t ap = { 0 };
    snprintf((char *)ap.ap.ssid, sizeof ap.ap.ssid, "%s", ssid);
    snprintf((char *)ap.ap.password, sizeof ap.ap.password, "%s", pass);
    ap.ap.ssid_len = strlen(ssid);
    ap.ap.channel = 6;
    ap.ap.max_connection = 2;
    ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap));
    ESP_ERROR_CHECK(esp_wifi_start());

    httpd_handle_t server = NULL;
    httpd_config_t hc = HTTPD_DEFAULT_CONFIG();
    hc.stack_size = 8192;
    ESP_ERROR_CHECK(httpd_start(&server, &hc));
    const httpd_uri_t root = { .uri = "/", .method = HTTP_GET, .handler = get_root };
    const httpd_uri_t save = { .uri = "/save", .method = HTTP_POST, .handler = post_save };
    httpd_register_uri_handler(server, &root);
    httpd_register_uri_handler(server, &save);

    char text[200];
    snprintf(text, sizeof text, "SETUP\n\nJoin this Wi-Fi:\n%s\nPassword: %s\n\nthen open\nhttp://192.168.4.1", ssid, pass);
    ui_setup(text);
    ESP_LOGI(TAG, "setup hotspot %s up; the form is at http://192.168.4.1", ssid);
}
