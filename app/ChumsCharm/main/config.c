#include "config.h"

#include <stdio.h>
#include <string.h>

#include "nvs.h"

charm_config_t g_cfg;

static void get(nvs_handle_t h, const char *key, char *out, size_t n, const char *fallback)
{
    size_t len = n;
    if (nvs_get_str(h, key, out, &len) != ESP_OK) snprintf(out, n, "%s", fallback);
}

bool config_load(void)
{
    nvs_handle_t h;
    bool opened = nvs_open("charm", NVS_READONLY, &h) == ESP_OK;
    if (!opened) {
        memset(&g_cfg, 0, sizeof g_cfg);
        snprintf(g_cfg.agent, sizeof g_cfg.agent, "garfield");
        snprintf(g_cfg.name, sizeof g_cfg.name, "Garfield");
        snprintf(g_cfg.tz, sizeof g_cfg.tz, "UTC0");
        return false;
    }
    get(h, "ssid", g_cfg.ssid, sizeof g_cfg.ssid, "");
    get(h, "pass", g_cfg.pass, sizeof g_cfg.pass, "");
    get(h, "hub", g_cfg.hub, sizeof g_cfg.hub, "");
    get(h, "token", g_cfg.token, sizeof g_cfg.token, "");
    get(h, "agent", g_cfg.agent, sizeof g_cfg.agent, "garfield");
    get(h, "name", g_cfg.name, sizeof g_cfg.name, "Garfield");
    get(h, "tz", g_cfg.tz, sizeof g_cfg.tz, "UTC0");
    nvs_close(h);
    size_t n = strlen(g_cfg.hub);
    if (n && g_cfg.hub[n - 1] == '/') g_cfg.hub[n - 1] = 0;
    return g_cfg.ssid[0] && g_cfg.hub[0] && g_cfg.token[0];
}

esp_err_t config_save(const charm_config_t *c)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open("charm", NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    const struct { const char *key; const char *value; } kv[] = {
        { "ssid", c->ssid }, { "pass", c->pass }, { "hub", c->hub }, { "token", c->token },
        { "agent", c->agent }, { "name", c->name }, { "tz", c->tz },
    };
    for (size_t i = 0; err == ESP_OK && i < sizeof kv / sizeof kv[0]; i++) err = nvs_set_str(h, kv[i].key, kv[i].value);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    if (err == ESP_OK) g_cfg = *c;
    return err;
}

void config_copy(char *dst, size_t n, const char *src)
{
    size_t len = strnlen(src, n - 1);
    memcpy(dst, src, len);
    dst[len] = 0;
}
