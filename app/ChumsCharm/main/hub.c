#include "hub.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board.h"
#include "cJSON.h"
#include "config.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"

static const char *TAG = "hub";

#define BODY_MAX (256 * 1024)   /* the state for one agent is a few kB; its lines are cut at 4000 characters */

static esp_http_client_handle_t open_client(const char *path, esp_http_client_method_t method, int timeout_ms)
{
    char url[256];
    snprintf(url, sizeof url, "%s%s", g_cfg.hub, path);
    const esp_http_client_config_t cfg = {
        .url = url,
        .method = method,
        .timeout_ms = timeout_ms,
        .crt_bundle_attach = esp_crt_bundle_attach,   /* Tailscale Funnel's certificate is Let's Encrypt's */
        .buffer_size = 2048,
        .buffer_size_tx = 1024,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) return NULL;
    char auth[112];
    snprintf(auth, sizeof auth, "Bearer %s", g_cfg.token);
    esp_http_client_set_header(c, "Authorization", auth);   /* esp_http_client copies it */
    esp_http_client_set_header(c, "X-Chums-Device", HUB_DEVICE);
    esp_http_client_set_header(c, "X-Chums-Agent", g_cfg.agent);
    return c;
}

/* The answer's body, NUL-terminated, in PSRAM (the caller frees it); NULL and the status on failure. */
static char *read_body(esp_http_client_handle_t c, int *status)
{
    esp_http_client_fetch_headers(c);
    *status = esp_http_client_get_status_code(c);
    char *buf = heap_caps_malloc(BODY_MAX + 1, MALLOC_CAP_SPIRAM);
    if (!buf) return NULL;
    int n = 0, r;
    while (n < BODY_MAX && (r = esp_http_client_read(c, buf + n, BODY_MAX - n)) > 0) n += r;
    if (r < 0) { free(buf); return NULL; }
    buf[n] = 0;
    return buf;
}

static void copy(char *dst, size_t n, const cJSON *item)
{
    const char *s = cJSON_GetStringValue(item);
    snprintf(dst, n, "%s", s ? s : "");
}

esp_err_t hub_poll(int since, hub_state_t *out)
{
    char path[128];
    snprintf(path, sizeof path, "/v1/state?since=%d&agent=%s&audio=0", since, g_cfg.agent);
    esp_http_client_handle_t c = open_client(path, HTTP_METHOD_GET, 30000);
    if (!c) return ESP_ERR_NO_MEM;
    esp_err_t err = esp_http_client_open(c, 0);
    int status = 0;
    char *body = err == ESP_OK ? read_body(c, &status) : NULL;
    esp_http_client_cleanup(c);
    if (!body) return err == ESP_OK ? ESP_FAIL : err;
    if (status != 200) { ESP_LOGW(TAG, "state: HTTP %d", status); free(body); return ESP_FAIL; }

    cJSON *root = cJSON_Parse(body);
    free(body);
    if (!root) return ESP_ERR_INVALID_RESPONSE;
    memset(out, 0, sizeof *out);
    out->rev = cJSON_GetObjectItem(root, "rev") ? cJSON_GetObjectItem(root, "rev")->valueint : 0;
    snprintf(out->status, sizeof out->status, "offline");
    snprintf(out->name, sizeof out->name, "%s", g_cfg.agent);

    const cJSON *a;
    cJSON_ArrayForEach(a, cJSON_GetObjectItem(root, "agents")) {
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(a, "id"));
        if (!id || strcmp(id, g_cfg.agent)) continue;
        copy(out->name, sizeof out->name, cJSON_GetObjectItem(a, "name"));
        copy(out->status, sizeof out->status, cJSON_GetObjectItem(a, "status"));
        out->needs = cJSON_IsTrue(cJSON_GetObjectItem(a, "needs"));
    }
    cJSON_ArrayForEach(a, cJSON_GetObjectItem(root, "approvals")) {
        const char *who = cJSON_GetStringValue(cJSON_GetObjectItem(a, "session"));
        if (!who || strcmp(who, g_cfg.agent) || out->approval_id[0]) continue;
        copy(out->approval_id, sizeof out->approval_id, cJSON_GetObjectItem(a, "requestId"));
        const cJSON *summary = cJSON_GetObjectItem(a, "summary");
        copy(out->approval_text, sizeof out->approval_text,
             cJSON_IsString(summary) ? summary : cJSON_GetObjectItem(a, "description"));
    }
    /* the hub sent only this agent's lines (agent=); the newest HUB_MAX_NEW past `since` are new here */
    const cJSON *spoken = cJSON_GetObjectItem(root, "spoken");
    int count = cJSON_GetArraySize(spoken);
    for (int i = 0; i < count; i++) {
        const cJSON *l = cJSON_GetArrayItem(spoken, i);
        const char *kind = cJSON_GetStringValue(cJSON_GetObjectItem(l, "kind"));
        if (kind && strcmp(kind, "echo")) copy(out->last, sizeof out->last, cJSON_GetObjectItem(l, "text"));
        const cJSON *rev = cJSON_GetObjectItem(l, "rev");
        if (since == 0 || !cJSON_IsNumber(rev) || rev->valueint <= since) continue;
        if (out->n_new == HUB_MAX_NEW) memmove(&out->lines[0], &out->lines[1], sizeof(hub_line_t) * (HUB_MAX_NEW - 1));
        hub_line_t *line = &out->lines[out->n_new < HUB_MAX_NEW ? out->n_new++ : HUB_MAX_NEW - 1];
        copy(line->text, sizeof line->text, cJSON_GetObjectItem(l, "text"));
        copy(line->kind, sizeof line->kind, cJSON_GetObjectItem(l, "kind"));
        copy(line->audio, sizeof line->audio, cJSON_GetObjectItem(l, "audio"));
        const char *device = cJSON_GetStringValue(cJSON_GetObjectItem(l, "device"));
        line->here = device && !strcmp(device, HUB_DEVICE);
    }
    cJSON_Delete(root);
    return ESP_OK;
}

/* A 44-byte WAV header for `bytes` of 16-bit mono PCM. */
static void wav_header(uint8_t h[44], uint32_t bytes)
{
    const uint32_t rate = BOARD_AUDIO_RATE, byte_rate = rate * 2;
    memcpy(h, "RIFF", 4);
    uint32_t v = 36 + bytes; memcpy(h + 4, &v, 4);
    memcpy(h + 8, "WAVEfmt ", 8);
    v = 16; memcpy(h + 16, &v, 4);
    uint16_t s = 1; memcpy(h + 20, &s, 2);          /* PCM */
    s = 1; memcpy(h + 22, &s, 2);                   /* mono */
    memcpy(h + 24, &rate, 4);
    memcpy(h + 28, &byte_rate, 4);
    s = 2; memcpy(h + 32, &s, 2);                   /* block align */
    s = 16; memcpy(h + 34, &s, 2);                  /* bits */
    memcpy(h + 36, "data", 4);
    memcpy(h + 40, &bytes, 4);
}

esp_err_t hub_utterance(const int16_t *pcm, size_t frames, char *echo, size_t echo_len)
{
    echo[0] = 0;
    esp_http_client_handle_t c = open_client("/v1/utterance", HTTP_METHOD_POST, 60000);
    if (!c) return ESP_ERR_NO_MEM;
    esp_http_client_set_header(c, "Content-Type", "audio/wav");
    const uint32_t bytes = frames * 2;
    uint8_t h[44];
    wav_header(h, bytes);
    esp_err_t err = esp_http_client_open(c, sizeof h + bytes);
    if (err == ESP_OK && esp_http_client_write(c, (const char *)h, sizeof h) != sizeof h) err = ESP_FAIL;
    for (uint32_t off = 0; err == ESP_OK && off < bytes;) {
        int n = bytes - off > 4096 ? 4096 : bytes - off;
        int w = esp_http_client_write(c, (const char *)pcm + off, n);
        if (w <= 0) err = ESP_FAIL; else off += w;
    }
    int status = 0;
    char *body = err == ESP_OK ? read_body(c, &status) : NULL;
    esp_http_client_cleanup(c);
    if (!body) return err == ESP_OK ? ESP_FAIL : err;
    cJSON *root = cJSON_Parse(body);
    free(body);
    if (status != 200 || !root) { cJSON_Delete(root); ESP_LOGW(TAG, "utterance: HTTP %d", status); return ESP_FAIL; }
    copy(echo, echo_len, cJSON_GetObjectItem(root, "echo"));
    ESP_LOGI(TAG, "heard \"%s\" -> %s", cJSON_GetStringValue(cJSON_GetObjectItem(root, "transcript")) ?: "",
             cJSON_GetStringValue(cJSON_GetObjectItem(root, "kind")) ?: "?");
    cJSON_Delete(root);
    return ESP_OK;
}

esp_err_t hub_verdict(const char *request_id, bool allow)
{
    esp_http_client_handle_t c = open_client("/v1/verdict", HTTP_METHOD_POST, 15000);
    if (!c) return ESP_ERR_NO_MEM;
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "requestId", request_id);
    cJSON_AddStringToObject(o, "behavior", allow ? "allow" : "deny");
    char *json = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    esp_http_client_set_header(c, "Content-Type", "application/json");
    esp_http_client_set_post_field(c, json, strlen(json));
    esp_err_t err = esp_http_client_perform(c);
    int status = esp_http_client_get_status_code(c);
    esp_http_client_cleanup(c);
    cJSON_free(json);
    return err == ESP_OK && status == 200 ? ESP_OK : ESP_FAIL;
}

esp_err_t hub_play(const char *audio_path, bool (*stop)(void))
{
    char path[96];
    snprintf(path, sizeof path, "%s?format=wav", audio_path);   /* 16 kHz mono 16-bit, a plain 44-byte header */
    esp_http_client_handle_t c = open_client(path, HTTP_METHOD_GET, 15000);
    if (!c) return ESP_ERR_NO_MEM;
    esp_err_t err = esp_http_client_open(c, 0);
    if (err == ESP_OK) {
        esp_http_client_fetch_headers(c);
        if (esp_http_client_get_status_code(c) != 200) err = ESP_FAIL;
    }
    static int16_t buf[1024];
    int skip = 44, carry = 0;   /* the header; an odd byte left from the last read */
    while (err == ESP_OK && !stop()) {
        int r = esp_http_client_read(c, (char *)buf + carry, sizeof buf - carry);
        if (r <= 0) break;
        int n = carry + r, start = 0;
        if (skip) { int s = skip < n ? skip : n; skip -= s; start = s; }
        int whole = (n - start) & ~1;
        if (whole && start % 2 == 0) board_speaker_write(buf + start / 2, whole / 2);
        else if (whole) { memmove(buf, (char *)buf + start, whole); board_speaker_write(buf, whole / 2); }
        carry = (n - start) - whole;
        if (carry) memmove(buf, (char *)buf + start + whole, carry);
    }
    esp_http_client_cleanup(c);
    return err;
}
