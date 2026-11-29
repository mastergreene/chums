/*
 * The Waveshare ESP32-S3-Touch-LCD-1.85B: the round 360 px screen with touch, the speaker and the microphones, the
 * BOOT button and the battery gauge. board.c says where each part comes from.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "lvgl.h"

#define BOARD_RES 360            /* the screen is 360 x 360, round */
#define BOARD_AUDIO_RATE 16000   /* what the hub's Whisper takes and its WAV voices are */

/* I2C, the backlight (off) and BOOT. First. */
esp_err_t board_init(void);
/* The panel, LVGL (esp_lvgl_port's task) and touch. NULL on failure. */
lv_display_t *board_display_start(void);
/* LVGL calls from any task other than LVGL's own go between these. */
bool board_lock(int timeout_ms);
void board_unlock(void);
void board_set_brightness(int pct);
/* The speaker (ES8311) and the microphones (ES7210), open at BOARD_AUDIO_RATE, 16 bit, two channels. */
esp_err_t board_audio_start(void);
/* Reads `frames` mono samples from the microphones (the two averaged). Blocks until they're there. */
esp_err_t board_mic_read(int16_t *mono, size_t frames);
/* Plays `frames` mono samples on the speaker. Blocks while the I2S queue is full. */
esp_err_t board_speaker_write(const int16_t *mono, size_t frames);
void board_speaker_volume(int pct);
/* BOOT (GPIO0) is down. */
bool board_boot_down(void);
/* The battery: percent (or -1 when there's no reading) and whether it's charging. */
void board_battery(int *pct, bool *charging);
