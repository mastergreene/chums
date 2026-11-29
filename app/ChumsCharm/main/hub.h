/*
 * The Chums hub's watch API (docs/architecture.md), as the 1.85B uses it: the long poll for one agent's state and
 * lines, a clip of speech, a verdict on an approval, and a reply's voice as WAV.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#define HUB_DEVICE "charm"   /* what the hub tags this device's orders and replies with (x-chums-device) */
#define HUB_MAX_NEW 4

typedef struct {
    char text[400];
    char kind[16];       /* done, question, blocked, working, status, ask, info, echo, verdict... */
    char audio[64];      /* /v1/speech/<id>, or empty */
    bool here;           /* said on this device: its voice plays here */
} hub_line_t;

typedef struct {
    int rev;
    char name[32];       /* the agent's name, as its soul has it */
    char status[16];     /* offline, idle, working, waiting, blocked... */
    bool needs;          /* an approval or a question waits */
    char approval_id[24];      /* the first approval waiting for this agent, or empty */
    char approval_text[200];   /* its summary */
    int n_new;
    hub_line_t lines[HUB_MAX_NEW];   /* lines new since the poll's `since`, oldest first (0 on the first poll) */
    char last[400];      /* the agent's latest line, for the caption on the first poll */
} hub_state_t;

/* The state after revision `since`: answers at once when it has moved on, else waits (up to 20 s, the hub's). */
esp_err_t hub_poll(int since, hub_state_t *out);
/* A clip of speech (mono, BOARD_AUDIO_RATE) for the agent. `echo`: what the hub says it heard or will do. */
esp_err_t hub_utterance(const int16_t *pcm, size_t frames, char *echo, size_t echo_len);
/* Allows or denies an approval. */
esp_err_t hub_verdict(const char *request_id, bool allow);
/* Plays a reply's voice (its /v1/speech/<id>) on the speaker. `stop` is asked between pieces; true stops it. */
esp_err_t hub_play(const char *audio_path, bool (*stop)(void));
