/*
 * Chums Charm: a Chums agent (Garfield by default) on the Waveshare ESP32-S3-Touch-LCD-1.85B. Hold the screen (or
 * BOOT) to talk; let go to send. The hub transcribes the clip, the agent answers, and the answer is shown and said
 * here. README.md says how to build it.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "board.h"
#include "config.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "hub.h"
#include "nvs_flash.h"
#include "setup.h"
#include "ui.h"

static const char *TAG = "charm";

#define RECORD_MAX_S 15
#define RECORD_MIN_MS 300        /* shorter is a slip: nothing is sent */
#define TALKING_HOLD_MS 2500     /* a line with no voice here keeps the talking face this long */
#define BOOT_HOLD_MS 250

/* ----- what the face shows, decided in one place (mode_task) from these ----- */
static volatile bool s_recording, s_cancel, s_sending, s_playing, s_stop_play, s_online;
static volatile int64_t s_talk_until;   /* ms */
/* the agent as the last poll had it: 0 none yet, else one of these */
enum { AGENT_UNKNOWN, AGENT_OFFLINE, AGENT_IDLE, AGENT_WORKING, AGENT_ALERT };
static volatile int s_agent;
static TaskHandle_t s_record_task, s_verdict_task;
static QueueHandle_t s_voices;          /* char[64]: /v1/speech/<id> to play */

static int64_t ms_now(void) { return esp_timer_get_time() / 1000; }

/* ----- Wi-Fi ----- */
static EventGroupHandle_t s_net;
#define NET_UP BIT0

static void on_wifi(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)data;
    if (base == WIFI_EVENT && (id == WIFI_EVENT_STA_START || id == WIFI_EVENT_STA_DISCONNECTED)) {
        xEventGroupClearBits(s_net, NET_UP);
        esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        xEventGroupSetBits(s_net, NET_UP);
    }
}

static void wifi_start(void)
{
    s_net = xEventGroupCreate();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_wifi, NULL));
    wifi_config_t cfg = { 0 };
    /* the driver's fields need no NUL at full length: 32 and 64 bytes */
    memcpy(cfg.sta.ssid, g_cfg.ssid, strnlen(g_cfg.ssid, sizeof cfg.sta.ssid));
    memcpy(cfg.sta.password, g_cfg.pass, strnlen(g_cfg.pass, sizeof cfg.sta.password));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &cfg));
    ESP_ERROR_CHECK(esp_wifi_start());
    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
}

/* ----- the face's callbacks (LVGL's task: they only signal) ----- */
static void talk_begin(void)
{
    s_stop_play = true;
    s_cancel = false;
    s_recording = true;
    xTaskNotifyGive(s_record_task);
}

static void talk_end(bool cancel)
{
    s_cancel = cancel;
    s_recording = false;
}

static char s_verdict_id[24];
static volatile bool s_verdict_allow, s_verdict_due;
static void verdict(const char *request_id, bool allow)
{
    snprintf(s_verdict_id, sizeof s_verdict_id, "%s", request_id);
    s_verdict_allow = allow;
    s_verdict_due = true;
    xTaskNotifyGive(s_verdict_task);
}

/* An answer to an approval goes at once (the long poll may be waiting for 20 s). */
static void verdict_task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (!s_verdict_due) continue;
        s_verdict_due = false;
        if (hub_verdict(s_verdict_id, s_verdict_allow) != ESP_OK) ui_caption("That answer didn't reach the hub.");
    }
}

/* ----- recording: the hold's clip, sent when you let go ----- */
static void record_task(void *arg)
{
    (void)arg;
    const size_t max = RECORD_MAX_S * BOARD_AUDIO_RATE;
    int16_t *pcm = heap_caps_malloc(max * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    int16_t scratch[512];
    char echo[400];
    int64_t boot_down_at = 0;
    for (;;) {
        /* BOOT is a talk button too: polled while nothing is recorded */
        if (!s_recording) {
            if (board_boot_down()) {
                if (!boot_down_at) boot_down_at = ms_now();
                else if (ms_now() - boot_down_at >= BOOT_HOLD_MS) { s_stop_play = true; s_cancel = false; s_recording = true; }
            } else {
                boot_down_at = 0;
            }
            if (!s_recording) {
                board_mic_read(scratch, 512);   /* keep the I2S queue drained: the first frames of a clip are fresh */
                ulTaskNotifyTake(pdTRUE, 0);
                continue;
            }
        }
        bool by_boot = boot_down_at != 0;
        size_t n = 0;
        while (s_recording && n < max) {
            size_t k = max - n < 512 ? max - n : 512;
            if (board_mic_read(pcm + n, k) != ESP_OK) break;
            int64_t sum = 0;
            for (size_t i = 0; i < k; i++) sum += (int32_t)pcm[n + i] * pcm[n + i];
            float db = 10.0f * log10f((float)sum / k + 1.0f);   /* about 30 (quiet) to 80 (loud) */
            ui_mic_level((int)((db - 35.0f) * 2.5f));
            n += k;
            if (by_boot && !board_boot_down()) s_recording = false;
        }
        s_recording = false;
        boot_down_at = 0;
        ui_mic_level(0);
        if (s_cancel || n < (size_t)(RECORD_MIN_MS * BOARD_AUDIO_RATE / 1000)) continue;
        s_sending = true;
        esp_err_t err = hub_utterance(pcm, n, echo, sizeof echo);
        s_sending = false;
        ui_caption(err == ESP_OK ? echo : "I couldn't reach the hub.");
    }
}

/* ----- the voice: replies said on this device, one after another ----- */
static bool stop_play(void) { return s_stop_play; }

static void play_task(void *arg)
{
    (void)arg;
    char path[64];
    for (;;) {
        if (xQueueReceive(s_voices, path, portMAX_DELAY) != pdTRUE) continue;
        if (s_recording) continue;
        s_stop_play = false;
        s_playing = true;
        if (hub_play(path, stop_play) != ESP_OK) ESP_LOGW(TAG, "couldn't play %s", path);
        s_playing = false;
        s_talk_until = ms_now() + 400;
    }
}

/* ----- the long poll ----- */
static const char *say_status(const hub_state_t *st)
{
    if (!strcmp(st->status, "offline")) return "asleep";
    if (!strcmp(st->status, "working")) return "working";
    if (!strcmp(st->status, "blocked")) return "stuck";
    if (st->needs) return "needs you";
    if (!strcmp(st->status, "waiting")) return "waiting";
    return "here";
}

static void poll_task(void *arg)
{
    (void)arg;
    static hub_state_t st;
    int since = 0, fails = 0;
    for (;;) {
        xEventGroupWaitBits(s_net, NET_UP, pdFALSE, pdTRUE, portMAX_DELAY);
        if (hub_poll(since, &st) != ESP_OK) {
            if (++fails >= 2) { s_online = false; ui_set_status(g_cfg.name, "can't reach the hub"); }
            vTaskDelay(pdMS_TO_TICKS(fails < 5 ? 2000 : 10000));
            continue;
        }
        fails = 0;
        s_online = true;
        if (since == 0 && st.last[0]) ui_caption(st.last);      /* the conversation so far: its last line */
        if (since > st.rev) since = 0;                           /* the hub restarted: its numbering did too */
        else since = st.rev;
        for (int i = 0; i < st.n_new; i++) {
            const hub_line_t *l = &st.lines[i];
            if (!strcmp(l->kind, "echo")) continue;              /* what you said: the utterance's answer showed it */
            ui_caption(l->text);
            if (l->here && l->audio[0]) xQueueSend(s_voices, l->audio, 0);
            else s_talk_until = ms_now() + TALKING_HOLD_MS;
        }
        ui_set_status(st.name, say_status(&st));
        ui_approval(st.approval_id, st.approval_text);
        s_agent = !strcmp(st.status, "offline") ? AGENT_OFFLINE
                : st.approval_id[0] || st.needs || !strcmp(st.status, "blocked") ? AGENT_ALERT
                : !strcmp(st.status, "working") ? AGENT_WORKING : AGENT_IDLE;
    }
}

/* ----- the face's mode, and the battery ----- */
static void mode_task(void *arg)
{
    (void)arg;
    int64_t battery_at = 0;
    bool clock = false;
    for (;;) {
        ui_mode_t m;
        int agent = s_agent;
        if (s_recording) m = UI_LISTENING;
        else if (s_playing || ms_now() < s_talk_until) m = UI_TALKING;
        else if (s_sending) m = UI_THINKING;
        else if (!s_online || agent == AGENT_UNKNOWN || agent == AGENT_OFFLINE) m = UI_BASIC;
        else if (agent == AGENT_ALERT) m = UI_ALERT;
        else if (agent == AGENT_WORKING) m = UI_THINKING;
        else m = UI_IDLE;
        ui_set_mode(m);

        if (ms_now() - battery_at > 30000) {
            battery_at = ms_now();
            int pct; bool charging;
            board_battery(&pct, &charging);
            ui_battery(pct, charging);
        }
        if (!clock && time(NULL) > 1700000000) { clock = true; ui_clock_ready(); }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
    bool configured = config_load();
    ESP_ERROR_CHECK(board_init());
    if (!board_display_start()) { ESP_LOGE(TAG, "no display"); abort(); }
    const ui_callbacks_t cb = { .talk_begin = talk_begin, .talk_end = talk_end, .verdict = verdict };
    ui_start(&cb);
    ui_set_status(g_cfg.name, "connecting");
    board_set_brightness(80);
    if (board_audio_start() != ESP_OK) ui_caption("The speaker or the microphones didn't start.");
    /* no Wi-Fi, hub or token (a firmware flashed from a browser), or BOOT pressed in the first 2 s: the setup hotspot
     * (BOOT held while the board powers on would start the chip's own download mode instead) */
    bool boot_pressed = false;
    if (configured) {
        ui_caption("Press BOOT now for setup");
        for (int i = 0; i < 20 && !boot_pressed; i++) { vTaskDelay(pdMS_TO_TICKS(100)); boot_pressed = board_boot_down(); }
        ui_caption("");
    }
    if (!configured || boot_pressed) {
        setup_start();
        return;
    }

    wifi_start();
    setenv("TZ", g_cfg.tz, 1);
    tzset();
    esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    esp_netif_sntp_init(&sntp);

    s_voices = xQueueCreate(4, 64);
    xTaskCreatePinnedToCore(record_task, "record", 8192, NULL, 6, &s_record_task, 0);
    xTaskCreatePinnedToCore(play_task, "play", 8192, NULL, 5, NULL, 0);
    xTaskCreatePinnedToCore(poll_task, "poll", 12288, NULL, 4, NULL, 0);
    xTaskCreatePinnedToCore(mode_task, "mode", 4096, NULL, 3, NULL, 0);
    xTaskCreatePinnedToCore(verdict_task, "verdict", 8192, NULL, 4, &s_verdict_task, 0);
}
