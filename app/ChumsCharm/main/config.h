/*
 * The board's settings, in the NVS namespace "charm": bin/chums-charm-flash writes them beside the firmware, so one
 * build serves every board and the token is never in the firmware file.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

typedef struct {
    char ssid[33];       /* "ssid": the Wi-Fi network (2.4 GHz) */
    char pass[65];       /* "pass": its password */
    char hub[160];       /* "hub": the hub's public address (bin/chums-tunnel), no trailing slash */
    char token[96];      /* "token": the watch's token */
    char agent[32];      /* "agent": the agent's id (garfield) */
    char name[32];       /* "name": its name, until the hub says */
    char tz[64];         /* "tz": a POSIX TZ rule */
} charm_config_t;

extern charm_config_t g_cfg;

/* Reads the settings (after nvs_flash_init). False when the Wi-Fi, the hub or the token is missing. */
bool config_load(void);

/* Saves settings to NVS and makes them current. */
esp_err_t config_save(const charm_config_t *c);

/* Copies src into dst (n bytes, NUL included), cut to fit. */
void config_copy(char *dst, size_t n, const char *src);
