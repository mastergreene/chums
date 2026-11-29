/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 * Copyright 2026 The Chums Authors
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

/*
 * Waveshare ESP32-S3-Touch-LCD-1.85B: ESP32-S3R8 (16 MB flash, 8 MB octal PSRAM), round 1.85" 360 px ST77916 LCD on
 * QSPI with CST816S touch, ES8311 speaker codec (amp enable on GPIO9) and ES7210 dual mic. BOOT (GPIO0) is the only
 * readable button. BQ27220 battery gauge.
 *
 * Adapted from the Muse Gadget SDK's board file (facebookincubator/muse-gadget-sdk,
 * esp32/components/muse/boards/board_waveshare_s3_185b.c and waveshare_s3_185b_power.h, Apache-2.0), which took the
 * pins, the panel's two init sequences and the codec setup from Waveshare's Apache-2.0 BSP for the board. Changed for
 * Chums: LVGL runs through Espressif's esp_lvgl_port instead of the SDK's band flusher, there is no Muse runtime, and
 * the audio is read and written here as mono samples.
 */
#include "board.h"

#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_st77916.h"
#include "esp_lcd_touch_cst816s.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "waveshare_185b_init.h"

static const char *TAG = "board";

#define LCD_HOST SPI2_HOST
#define LCD_CS GPIO_NUM_21
#define LCD_SCLK GPIO_NUM_40
#define LCD_D0 GPIO_NUM_46
#define LCD_D1 GPIO_NUM_45
#define LCD_D2 GPIO_NUM_42
#define LCD_D3 GPIO_NUM_41
#define LCD_RST GPIO_NUM_3
#define LCD_BL GPIO_NUM_5
#define LCD_ID_HZ (3 * 1000 * 1000)    /* register reads need a slow clock */
#define LCD_HZ (80 * 1000 * 1000)
#define DRAW_LINES 40                  /* each of LVGL's two buffers: 40 rows */
#define LCD_CHUNK_BYTES (BOARD_RES * DRAW_LINES * 2)

#define BL_LEDC_TIMER LEDC_TIMER_0
#define BL_LEDC_CH LEDC_CHANNEL_0

#define I2C_SDA GPIO_NUM_11
#define I2C_SCL GPIO_NUM_10
#define TP_RST GPIO_NUM_1
#define TP_INT GPIO_NUM_4
#define I2S_MCLK GPIO_NUM_2
#define I2S_BCLK GPIO_NUM_48
#define I2S_WS GPIO_NUM_38
#define I2S_DOUT GPIO_NUM_47
#define I2S_DIN GPIO_NUM_39
#define PA_GPIO GPIO_NUM_9
#define BOOT_GPIO GPIO_NUM_0

static i2c_master_bus_handle_t s_i2c;
static i2c_master_dev_handle_t s_gauge;
static esp_lcd_panel_io_handle_t s_io;
static esp_lcd_panel_handle_t s_panel;
static esp_lcd_touch_handle_t s_tp;
static esp_codec_dev_handle_t s_spk, s_mic;

esp_err_t board_init(void)
{
    const i2c_master_bus_config_t i2c_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = I2C_SDA,
        .scl_io_num = I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&i2c_cfg, &s_i2c), TAG, "i2c");

    /* The backlight's PWM, off until the UI sets a brightness. */
    const ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = BL_LEDC_TIMER,
        .freq_hz = 5000,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&timer), TAG, "backlight timer");
    const ledc_channel_config_t channel = {
        .gpio_num = LCD_BL,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = BL_LEDC_CH,
        .timer_sel = BL_LEDC_TIMER,
        .duty = 0,
    };
    ESP_RETURN_ON_ERROR(ledc_channel_config(&channel), TAG, "backlight channel");

    const gpio_config_t boot = { .pin_bit_mask = BIT64(BOOT_GPIO), .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE };
    return gpio_config(&boot);
}

/* Waveshare's BSP picks the init sequence by the panel's register 0x04. */
static void pick_init(const uint8_t id[4], st77916_vendor_config_t *vendor)
{
    if (id[0] == 0x00 && id[1] == 0x7F && id[2] == 0x7F && id[3] == 0x7F) {
        vendor->init_cmds = s_lcd_init_v1;
        vendor->init_cmds_size = sizeof(s_lcd_init_v1) / sizeof(s_lcd_init_v1[0]);
    } else if (id[0] == 0x00 && id[1] == 0x02 && id[2] == 0x7F && id[3] == 0x7F) {
        vendor->init_cmds = s_lcd_init_v2;
        vendor->init_cmds_size = sizeof(s_lcd_init_v2) / sizeof(s_lcd_init_v2[0]);
    }
    ESP_LOGI(TAG, "panel id %02x %02x %02x %02x: %s", id[0], id[1], id[2], id[3],
             vendor->init_cmds == s_lcd_init_v1 ? "init v1" :
             vendor->init_cmds == s_lcd_init_v2 ? "init v2" : "unknown, driver's default init");
}

/* The ST77916's QSPI windows start on even pixels and end on odd ones (as in the Muse SDK's 1.85B and 1.85C ports). */
static void round_area(lv_event_t *e)
{
    lv_area_t *a = lv_event_get_param(e);
    a->x1 &= ~1;
    a->y1 &= ~1;
    a->x2 |= 1;
    a->y2 |= 1;
}

lv_display_t *board_display_start(void)
{
    /* Reset the panel first so its ID reads back, as the BSP does. */
    const gpio_config_t rst = { .pin_bit_mask = BIT64(LCD_RST), .mode = GPIO_MODE_OUTPUT };
    if (gpio_config(&rst) != ESP_OK) return NULL;
    gpio_set_level(LCD_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(LCD_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(10));

    const spi_bus_config_t bus =
        ST77916_PANEL_BUS_QSPI_CONFIG(LCD_SCLK, LCD_D0, LCD_D1, LCD_D2, LCD_D3, LCD_CHUNK_BYTES);
    if (spi_bus_initialize(LCD_HOST, &bus, SPI_DMA_CH_AUTO) != ESP_OK) return NULL;
    esp_lcd_panel_io_spi_config_t io_cfg = ST77916_PANEL_IO_QSPI_CONFIG(LCD_CS, NULL, NULL);
    io_cfg.pclk_hz = LCD_ID_HZ;
    if (esp_lcd_new_panel_io_spi(LCD_HOST, &io_cfg, &s_io) != ESP_OK) return NULL;
    uint8_t id[4] = { 0 };
    if (esp_lcd_panel_io_rx_param(s_io, (0x0B << 24) | (0x04 << 8), id, sizeof(id)) != ESP_OK) {
        ESP_LOGW(TAG, "panel id unreadable");
    }
    if (esp_lcd_panel_io_del(s_io) != ESP_OK) return NULL;
    io_cfg.pclk_hz = LCD_HZ;
    if (esp_lcd_new_panel_io_spi(LCD_HOST, &io_cfg, &s_io) != ESP_OK) return NULL;
    st77916_vendor_config_t vendor_cfg = { .flags.use_qspi_interface = 1 };
    pick_init(id, &vendor_cfg);
    const esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = LCD_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
        .vendor_config = &vendor_cfg,
    };
    if (esp_lcd_new_panel_st77916(s_io, &panel_cfg, &s_panel) != ESP_OK) return NULL;
    if (esp_lcd_panel_reset(s_panel) != ESP_OK || esp_lcd_panel_init(s_panel) != ESP_OK ||
        esp_lcd_panel_disp_on_off(s_panel, true) != ESP_OK) {
        ESP_LOGE(TAG, "panel initialization");
        return NULL;
    }

    lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    port_cfg.task_stack = 8 * 1024;
    port_cfg.task_affinity = 1;            /* the network and audio run on core 0 */
    if (lvgl_port_init(&port_cfg) != ESP_OK) return NULL;
    const lvgl_port_display_cfg_t disp_cfg = {
        .io_handle = s_io,
        .panel_handle = s_panel,
        .buffer_size = BOARD_RES * DRAW_LINES,
        .double_buffer = true,
        .hres = BOARD_RES,
        .vres = BOARD_RES,
        .monochrome = false,
        .color_format = LV_COLOR_FORMAT_RGB565,
        .rotation = { .swap_xy = false, .mirror_x = false, .mirror_y = false },
        .flags = { .buff_dma = true, .swap_bytes = true },
    };
    lv_display_t *disp = lvgl_port_add_disp(&disp_cfg);
    if (!disp) return NULL;
    lv_display_add_event_cb(disp, round_area, LV_EVENT_INVALIDATE_AREA, NULL);

    esp_lcd_panel_io_handle_t tp_io;
    esp_lcd_panel_io_i2c_config_t tp_io_cfg = ESP_LCD_TOUCH_IO_I2C_CST816S_CONFIG();
    tp_io_cfg.scl_speed_hz = 400000;
    if (esp_lcd_new_panel_io_i2c(s_i2c, &tp_io_cfg, &tp_io) != ESP_OK) return NULL;
    const esp_lcd_touch_config_t tp_cfg = {
        .x_max = BOARD_RES,
        .y_max = BOARD_RES,
        .rst_gpio_num = TP_RST,
        .int_gpio_num = TP_INT,
    };
    if (esp_lcd_touch_new_i2c_cst816s(tp_io, &tp_cfg, &s_tp) != ESP_OK) return NULL;
    const lvgl_port_touch_cfg_t touch_cfg = { .disp = disp, .handle = s_tp };
    if (!lvgl_port_add_touch(&touch_cfg)) return NULL;
    return disp;
}

bool board_lock(int timeout_ms) { return lvgl_port_lock(timeout_ms); }
void board_unlock(void) { lvgl_port_unlock(); }

void board_set_brightness(int pct)
{
    ledc_set_duty(LEDC_LOW_SPEED_MODE, BL_LEDC_CH, 1023 * pct / 100);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, BL_LEDC_CH);
}

/* ES8311 plays and ES7210 records, over one duplex I2S bus clocked from MCLK. */
esp_err_t board_audio_start(void)
{
    i2s_chan_handle_t tx, rx;
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.auto_clear = true;
    ESP_RETURN_ON_ERROR(i2s_new_channel(&chan_cfg, &tx, &rx), TAG, "i2s channel");
    const i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(BOARD_AUDIO_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = { .mclk = I2S_MCLK, .bclk = I2S_BCLK, .ws = I2S_WS, .dout = I2S_DOUT, .din = I2S_DIN },
    };
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(tx, &std_cfg), TAG, "i2s tx");
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(rx, &std_cfg), TAG, "i2s rx");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(tx), TAG, "i2s tx on");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(rx), TAG, "i2s rx on");

    audio_codec_i2s_cfg_t i2s_cfg = { .port = I2S_NUM_0, .rx_handle = rx, .tx_handle = tx };
    const audio_codec_data_if_t *data_if = audio_codec_new_i2s_data(&i2s_cfg);
    audio_codec_i2c_cfg_t spk_i2c = { .port = I2C_NUM_0, .addr = ES8311_CODEC_DEFAULT_ADDR, .bus_handle = s_i2c };
    audio_codec_i2c_cfg_t mic_i2c = { .port = I2C_NUM_0, .addr = ES7210_CODEC_DEFAULT_ADDR, .bus_handle = s_i2c };
    const audio_codec_ctrl_if_t *spk_ctrl = audio_codec_new_i2c_ctrl(&spk_i2c);
    const audio_codec_ctrl_if_t *mic_ctrl = audio_codec_new_i2c_ctrl(&mic_i2c);
    const audio_codec_gpio_if_t *gpio_if = audio_codec_new_gpio();
    ESP_RETURN_ON_FALSE(data_if && spk_ctrl && mic_ctrl && gpio_if, ESP_ERR_NO_MEM, TAG, "codec interfaces");

    es8311_codec_cfg_t es8311_cfg = {
        .ctrl_if = spk_ctrl,
        .gpio_if = gpio_if,
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC,
        .pa_pin = PA_GPIO,
        .use_mclk = true,
        .hw_gain = { .pa_voltage = 5.0, .codec_dac_voltage = 3.3 },
    };
    const audio_codec_if_t *es8311 = es8311_codec_new(&es8311_cfg);
    ESP_RETURN_ON_FALSE(es8311, ESP_FAIL, TAG, "ES8311 not responding");
    es7210_codec_cfg_t es7210_cfg = { .ctrl_if = mic_ctrl, .mic_selected = ES7210_SEL_MIC1 | ES7210_SEL_MIC2 };
    const audio_codec_if_t *es7210 = es7210_codec_new(&es7210_cfg);
    ESP_RETURN_ON_FALSE(es7210, ESP_FAIL, TAG, "ES7210 not responding");

    esp_codec_dev_cfg_t out_cfg = { .dev_type = ESP_CODEC_DEV_TYPE_OUT, .codec_if = es8311, .data_if = data_if };
    esp_codec_dev_cfg_t in_cfg = { .dev_type = ESP_CODEC_DEV_TYPE_IN, .codec_if = es7210, .data_if = data_if };
    s_spk = esp_codec_dev_new(&out_cfg);
    s_mic = esp_codec_dev_new(&in_cfg);
    ESP_RETURN_ON_FALSE(s_spk && s_mic, ESP_FAIL, TAG, "codec devices");

    esp_codec_dev_sample_info_t fs = { .sample_rate = BOARD_AUDIO_RATE, .channel = 2, .bits_per_sample = 16 };
    ESP_RETURN_ON_FALSE(esp_codec_dev_open(s_spk, &fs) == ESP_CODEC_DEV_OK, ESP_FAIL, TAG, "speaker open");
    ESP_RETURN_ON_FALSE(esp_codec_dev_open(s_mic, &fs) == ESP_CODEC_DEV_OK, ESP_FAIL, TAG, "mic open");
    esp_codec_dev_set_in_gain(s_mic, 30.0f);   /* ES7210 PGA, 3 dB steps */
    esp_codec_dev_set_out_vol(s_spk, 70);
    return ESP_OK;
}

#define AUDIO_CHUNK 256   /* frames per I2S read or write */

esp_err_t board_mic_read(int16_t *mono, size_t frames)
{
    int16_t st[AUDIO_CHUNK * 2];
    while (frames) {
        size_t n = frames < AUDIO_CHUNK ? frames : AUDIO_CHUNK;
        if (esp_codec_dev_read(s_mic, st, n * 4) != ESP_CODEC_DEV_OK) return ESP_FAIL;
        for (size_t i = 0; i < n; i++) mono[i] = (int16_t)(((int32_t)st[2 * i] + st[2 * i + 1]) / 2);
        mono += n;
        frames -= n;
    }
    return ESP_OK;
}

esp_err_t board_speaker_write(const int16_t *mono, size_t frames)
{
    int16_t st[AUDIO_CHUNK * 2];
    while (frames) {
        size_t n = frames < AUDIO_CHUNK ? frames : AUDIO_CHUNK;
        for (size_t i = 0; i < n; i++) st[2 * i] = st[2 * i + 1] = mono[i];
        if (esp_codec_dev_write(s_spk, st, n * 4) != ESP_CODEC_DEV_OK) return ESP_FAIL;
        mono += n;
        frames -= n;
    }
    return ESP_OK;
}

void board_speaker_volume(int pct) { esp_codec_dev_set_out_vol(s_spk, pct); }

bool board_boot_down(void) { return gpio_get_level(BOOT_GPIO) == 0; }

/* BQ27220 standard, read-only commands, little-endian words (TI SLUUBD4A, sections 2.6-2.8, 2.21 and 2.27): the Muse
 * SDK's waveshare_s3_185b_power.h. No unsealing, calibration or capacity writes. */
static esp_err_t gauge_word(uint8_t reg, uint16_t *value)
{
    uint8_t data[2];
    esp_err_t err = i2c_master_transmit_receive(s_gauge, &reg, 1, data, sizeof(data), 100);
    if (err == ESP_OK) *value = (uint16_t)data[0] | (uint16_t)data[1] << 8;
    return err;
}

void board_battery(int *pct, bool *charging)
{
    *pct = -1;
    *charging = false;
    if (!s_gauge) {
        const i2c_device_config_t cfg = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = 0x55, .scl_speed_hz = 100000 };
        if (i2c_master_bus_add_device(s_i2c, &cfg, &s_gauge) != ESP_OK) { s_gauge = NULL; return; }
    }
    uint16_t status, operation, mv, soc, current;
    if (gauge_word(0x0a, &status) != ESP_OK || !(status & (1u << 3))) return;               /* BATTPRES */
    if (gauge_word(0x3a, &operation) != ESP_OK) return;
    if (!(operation & (1u << 5)) || (operation & (1u << 10))) return;                        /* INITCOMP, not CFGUPDATE */
    if (gauge_word(0x08, &mv) != ESP_OK || gauge_word(0x2c, &soc) != ESP_OK || gauge_word(0x0c, &current) != ESP_OK) return;
    if (soc > 100 || mv < 2000 || mv > 5000) return;
    const int ma = current < 0x8000 ? (int)current : (int)current - 65536;
    *pct = soc;
    *charging = ma > 0 && !(status & 1u);   /* DSG clear alone also means relaxation */
}
