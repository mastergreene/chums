/*
 * The face: the Muse home's layout on the 360 px round screen (the Muse Gadget SDK's muse_home.h: battery at the top,
 * the time, a state line, the character at about half the screen with a hold region over it, the mic ring on the rim,
 * a caption below), with Garfield and the Chums states in place of Muse's.
 * Any task may call these: each takes LVGL's lock.
 */
#pragma once

#include <stdbool.h>

typedef enum {
    UI_BASIC,       /* the hub or the agent can't be reached: the outline, breathing */
    UI_IDLE,
    UI_LISTENING,   /* you hold the screen or BOOT */
    UI_THINKING,    /* what you said is on its way, or the agent works */
    UI_TALKING,     /* a reply is playing (or just arrived) */
    UI_ALERT,       /* blocked, or a question waits */
} ui_mode_t;

typedef struct {
    void (*talk_begin)(void);               /* the hold passed TALK_HOLD_MS */
    void (*talk_end)(bool cancel);          /* let go (cancel: the press was lost) */
    void (*verdict)(const char *request_id, bool allow);
} ui_callbacks_t;

void ui_start(const ui_callbacks_t *cb);
void ui_set_mode(ui_mode_t mode);
/* The line under the time: the agent's name and what it does. */
void ui_set_status(const char *name, const char *status);
/* The caption under the character; it dims after a while. */
void ui_caption(const char *text);
/* 0..100, while listening: the mic ring follows it. */
void ui_mic_level(int level);
void ui_battery(int pct, bool charging);
/* The approval card; an empty or NULL id hides it. */
void ui_approval(const char *request_id, const char *text);
/* The time is set (SNTP): the clock shows. */
void ui_clock_ready(void);
/* Setup: the character and the rest give way to these lines, centred. */
void ui_setup(const char *text);
