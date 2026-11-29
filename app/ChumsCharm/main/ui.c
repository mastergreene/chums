#include "ui.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "board.h"
#include "esp_random.h"
#include "lvgl.h"

/* The Muse home's palette (muse_home.c), with Garfield's fur as the accent. */
#define COLOR_BG 0x000000
#define COLOR_TEXT 0xf2efff
#define COLOR_DIM 0x8b84a8
#define COLOR_CARD 0x1a1530
#define COLOR_ALLOW 0x2fbf71
#define COLOR_DENY 0x232328
#define COLOR_FUR 0xF5902F
#define COLOR_PORCH 0x3DB2FF        /* house alerts only, never on the cat (GarfieldRig.kt) */
#define COLOR_BATTERY_LOW 0xe53935

#define TALK_HOLD_MS 250            /* the Muse home's hold threshold */
#define CAPTION_BRIGHT_MS 8000      /* a caption is bright this long, then dims */
#define SPRITE_PX 192
#define SPRITE_Y 14                 /* its centre, below the screen's */
#define FRAME_MS 33

/* ----- the sprites (tools/charm-sprites.mjs), embedded as PNGs and decoded by LVGL's lodepng, then cached ----- */
#define SPRITE(name) \
    extern const uint8_t name##_png_start[] asm("_binary_" #name "_png_start"); \
    extern const uint8_t name##_png_end[] asm("_binary_" #name "_png_end");
SPRITE(idle) SPRITE(blink) SPRITE(listening) SPRITE(thinking) SPRITE(talk_open) SPRITE(talk_shut)
SPRITE(alert) SPRITE(approval) SPRITE(basic) SPRITE(bubble)

enum { S_IDLE, S_BLINK, S_LISTENING, S_THINKING, S_TALK_OPEN, S_TALK_SHUT, S_ALERT, S_APPROVAL, S_BASIC, S_BUBBLE, S_COUNT };
static lv_image_dsc_t s_png[S_COUNT];

static void sprite(int i, const uint8_t *start, const uint8_t *end)
{
    s_png[i] = (lv_image_dsc_t){
        .header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RAW_ALPHA, .w = SPRITE_PX, .h = SPRITE_PX },
        .data_size = end - start,
        .data = start,
    };
}

/* ----- the face ----- */
static ui_callbacks_t s_cb;
static lv_obj_t *s_time, *s_status, *s_batt, *s_cat, *s_bubble, *s_caption, *s_rim, *s_hold;
static lv_obj_t *s_card, *s_card_text;
static char s_card_id[24];
static ui_mode_t s_mode = UI_BASIC;
static uint32_t s_mode_at, s_caption_at, s_press_at, s_next_blink, s_blink_until, s_next_mouth, s_alarm_from;
static bool s_pressed, s_talking, s_mouth_open, s_clock;
static int s_level;

static uint32_t now(void) { return lv_tick_get(); }
static uint32_t rnd(uint32_t lo, uint32_t hi) { return lo + esp_random() % (hi - lo); }

/* The built-in fonts are ASCII: the hub's curly quotes, dashes and ellipses become their ASCII kin, anything else
 * outside ASCII is left out. */
static void ascii(char *out, size_t n, const char *in)
{
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)(in ? in : ""); *p && o + 4 < n;) {
        if (*p < 0x80) { out[o++] = (char)*p++; continue; }
        if (p[0] == 0xE2 && p[1] == 0x80) {
            unsigned c = p[2];
            if (c == 0x9C || c == 0x9D) out[o++] = '"';
            else if (c == 0x98 || c == 0x99) out[o++] = '\'';
            else if (c == 0x93 || c == 0x94) out[o++] = '-';
            else if (c == 0xA6) { memcpy(out + o, "...", 3); o += 3; }
            p += p[2] ? 3 : 2;
            continue;
        }
        p++;
        while ((*p & 0xC0) == 0x80) p++;   /* the rest of that character */
    }
    out[o] = 0;
}

static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *font, uint32_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(l, "");
    return l;
}

static void on_hold(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) {
        s_pressed = true;
        s_press_at = now();
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        bool lost = code == LV_EVENT_PRESS_LOST;
        s_pressed = false;
        if (s_talking) {
            s_talking = false;
            if (s_cb.talk_end) s_cb.talk_end(lost);
        } else if (!lost && s_mode == UI_IDLE) {
            s_blink_until = now() + 160;   /* a poke: it blinks */
        }
    }
}

static void on_verdict(lv_event_t *e)
{
    bool allow = (bool)(intptr_t)lv_event_get_user_data(e);
    if (s_card_id[0] && s_cb.verdict) s_cb.verdict(s_card_id, allow);
    lv_obj_add_flag(s_card, LV_OBJ_FLAG_HIDDEN);
    s_card_id[0] = 0;
}

static lv_obj_t *card_button(lv_obj_t *card, const char *text, uint32_t color, bool allow, lv_align_t align)
{
    lv_obj_t *b = lv_button_create(card);
    lv_obj_set_size(b, 96, 40);
    lv_obj_align(b, align, allow ? -14 : 14, -10);
    lv_obj_set_style_radius(b, 20, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(color), 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_t *l = label(b, &lv_font_montserrat_20, COLOR_TEXT);
    lv_label_set_text(l, text);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, on_verdict, LV_EVENT_CLICKED, (void *)(intptr_t)allow);
    return b;
}

static void set_cat(int s, lv_opa_t opa)
{
    if (lv_image_get_src(s_cat) != &s_png[s]) lv_image_set_src(s_cat, &s_png[s]);
    lv_obj_set_style_image_opa(s_cat, opa, 0);
}

static void rim(bool on, uint32_t color, int width, lv_opa_t opa, int start, int end)
{
    if (!on) { lv_obj_add_flag(s_rim, LV_OBJ_FLAG_HIDDEN); return; }
    lv_obj_remove_flag(s_rim, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_arc_color(s_rim, lv_color_hex(color), LV_PART_INDICATOR);
    lv_obj_set_style_arc_width(s_rim, width, LV_PART_INDICATOR);
    lv_obj_set_style_arc_opa(s_rim, opa, LV_PART_INDICATOR);
    lv_arc_set_angles(s_rim, start, end);
}

/* Every frame: the hold, then what the mode draws (GarfieldRig.kt's timings, on fewer frames). */
static void tick(lv_timer_t *t)
{
    (void)t;
    uint32_t ms = now(), in = ms - s_mode_at;
    if (s_pressed && !s_talking && ms - s_press_at >= TALK_HOLD_MS && s_cb.talk_begin) {
        s_talking = true;
        s_cb.talk_begin();
    }

    int y = SPRITE_Y;
    switch (s_mode) {
    case UI_BASIC: {   /* breathes between 45 % and 58 % over 5 s */
        float b = 0.5f - 0.5f * cosf(2 * (float)M_PI * (ms % 5000) / 5000.0f);
        set_cat(S_BASIC, (lv_opa_t)(255 * (0.45f + 0.13f * b)));
        rim(false, 0, 0, 0, 0, 0);
        break;
    }
    case UI_IDLE:      /* blinks every 4 to 9 s */
        if (ms >= s_next_blink) { s_blink_until = ms + 160; s_next_blink = ms + rnd(4000, 9000); }
        set_cat(ms < s_blink_until ? S_BLINK : S_IDLE, LV_OPA_COVER);
        rim(false, 0, 0, 0, 0, 0);
        break;
    case UI_LISTENING: /* the mic ring on the rim, as wide and bright as the voice */
        set_cat(S_LISTENING, LV_OPA_COVER);
        rim(true, COLOR_FUR, 4 + s_level / 10, (lv_opa_t)(110 + s_level * 145 / 100), 0, 360);
        break;
    case UI_THINKING: {/* a 42° arc laps the rim in 1.4 s, 2.4 s after 6 s */
        int lap = in < 6000 ? 1400 : 2400, a = (int)(ms % lap) * 360 / lap;
        set_cat(S_THINKING, LV_OPA_COVER);
        rim(true, COLOR_FUR, 5, LV_OPA_COVER, a, (a + 42) % 360);
        break;
    }
    case UI_TALKING:   /* one hop as it starts, the bubble for 2 s, the mouth talking */
        if (ms >= s_next_mouth) { s_mouth_open = !s_mouth_open; s_next_mouth = ms + rnd(140, 220); }
        if (in < 580) y += (int)(-10.0f * sinf((float)M_PI * fminf(in, 380) / 380.0f));
        set_cat(s_mouth_open ? S_TALK_OPEN : S_TALK_SHUT, LV_OPA_COVER);
        if (in > 120 && in < 2120) lv_obj_remove_flag(s_bubble, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(s_bubble, LV_OBJ_FLAG_HIDDEN);
        rim(false, 0, 0, 0, 0, 0);
        break;
    case UI_ALERT: {   /* the porch-blue rim pulses twice, then holds at 60 %; again every 30 s, three times more */
        uint32_t since = ms - s_alarm_from, phase = since % 30000;
        int opa = 153;
        if (since < 4 * 30000 && phase < 500) opa = (phase % 250) < 100 ? 255 : 51;
        set_cat(s_card_id[0] ? S_APPROVAL : S_ALERT, LV_OPA_COVER);
        rim(true, COLOR_PORCH, 6, (lv_opa_t)opa, 0, 360);
        break;
    }
    }
    if (s_mode != UI_TALKING) lv_obj_add_flag(s_bubble, LV_OBJ_FLAG_HIDDEN);
    lv_obj_align(s_cat, LV_ALIGN_CENTER, 0, y);

    if (s_caption_at && ms - s_caption_at > CAPTION_BRIGHT_MS) {
        lv_obj_set_style_text_color(s_caption, lv_color_hex(COLOR_DIM), 0);
        s_caption_at = 0;
    }
    static uint32_t clock_at;
    if (s_clock && ms - clock_at > 1000) {
        clock_at = ms;
        time_t t = time(NULL);
        struct tm tm;
        localtime_r(&t, &tm);
        lv_label_set_text_fmt(s_time, "%d:%02d", tm.tm_hour, tm.tm_min);
    }
}

void ui_start(const ui_callbacks_t *cb)
{
    s_cb = *cb;
    sprite(S_IDLE, idle_png_start, idle_png_end);
    sprite(S_BLINK, blink_png_start, blink_png_end);
    sprite(S_LISTENING, listening_png_start, listening_png_end);
    sprite(S_THINKING, thinking_png_start, thinking_png_end);
    sprite(S_TALK_OPEN, talk_open_png_start, talk_open_png_end);
    sprite(S_TALK_SHUT, talk_shut_png_start, talk_shut_png_end);
    sprite(S_ALERT, alert_png_start, alert_png_end);
    sprite(S_APPROVAL, approval_png_start, approval_png_end);
    sprite(S_BASIC, basic_png_start, basic_png_end);
    sprite(S_BUBBLE, bubble_png_start, bubble_png_end);

    board_lock(0);
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    s_rim = lv_arc_create(scr);                       /* the rim: mic ring, thinking arc, alert ring */
    lv_obj_set_size(s_rim, BOARD_RES - 4, BOARD_RES - 4);
    lv_obj_center(s_rim);
    lv_arc_set_bg_angles(s_rim, 0, 360);
    lv_arc_set_rotation(s_rim, 270);
    lv_obj_remove_style(s_rim, NULL, LV_PART_KNOB);
    lv_obj_set_style_arc_opa(s_rim, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(s_rim, true, LV_PART_INDICATOR);
    lv_obj_remove_flag(s_rim, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_rim, LV_OBJ_FLAG_HIDDEN);

    s_batt = label(scr, &lv_font_montserrat_14, COLOR_DIM);   /* the top row */
    lv_obj_align(s_batt, LV_ALIGN_TOP_MID, 0, 16);
    s_time = label(scr, &lv_font_montserrat_28, COLOR_TEXT);
    lv_obj_align(s_time, LV_ALIGN_TOP_MID, 0, 36);
    s_status = label(scr, &lv_font_montserrat_14, COLOR_DIM);
    lv_obj_align(s_status, LV_ALIGN_TOP_MID, 0, 72);

    s_cat = lv_image_create(scr);
    lv_image_set_src(s_cat, &s_png[S_BASIC]);
    lv_obj_align(s_cat, LV_ALIGN_CENTER, 0, SPRITE_Y);
    s_bubble = lv_image_create(scr);
    lv_image_set_src(s_bubble, &s_png[S_BUBBLE]);
    lv_obj_align(s_bubble, LV_ALIGN_CENTER, 0, SPRITE_Y);
    lv_obj_add_flag(s_bubble, LV_OBJ_FLAG_HIDDEN);

    s_caption = label(scr, &lv_font_montserrat_14, COLOR_TEXT);
    lv_obj_set_width(s_caption, 230);
    lv_label_set_long_mode(s_caption, LV_LABEL_LONG_DOT);
    lv_obj_set_height(s_caption, 40);                 /* two lines; the rest is cut with … */
    lv_obj_align(s_caption, LV_ALIGN_CENTER, 0, 128);

    s_hold = lv_obj_create(scr);                      /* the hold region: a disc over the character */
    lv_obj_remove_style_all(s_hold);
    lv_obj_set_size(s_hold, 240, 240);
    lv_obj_set_style_radius(s_hold, LV_RADIUS_CIRCLE, 0);
    lv_obj_align(s_hold, LV_ALIGN_CENTER, 0, SPRITE_Y);
    lv_obj_add_flag(s_hold, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_hold, on_hold, LV_EVENT_ALL, NULL);

    s_card = lv_obj_create(scr);                      /* the approval card, over the lower half */
    lv_obj_set_size(s_card, 280, 150);
    lv_obj_align(s_card, LV_ALIGN_BOTTOM_MID, 0, -20);
    lv_obj_set_style_radius(s_card, 28, 0);
    lv_obj_set_style_bg_color(s_card, lv_color_hex(COLOR_CARD), 0);
    lv_obj_set_style_border_color(s_card, lv_color_hex(COLOR_PORCH), 0);
    lv_obj_set_style_border_width(s_card, 2, 0);
    lv_obj_remove_flag(s_card, LV_OBJ_FLAG_SCROLLABLE);
    s_card_text = label(s_card, &lv_font_montserrat_14, COLOR_TEXT);
    lv_obj_set_width(s_card_text, 240);
    lv_label_set_long_mode(s_card_text, LV_LABEL_LONG_DOT);
    lv_obj_set_height(s_card_text, 58);
    lv_obj_align(s_card_text, LV_ALIGN_TOP_MID, 0, 4);
    card_button(s_card, "Deny", COLOR_DENY, false, LV_ALIGN_BOTTOM_LEFT);
    card_button(s_card, "Allow", COLOR_ALLOW, true, LV_ALIGN_BOTTOM_RIGHT);
    lv_obj_add_flag(s_card, LV_OBJ_FLAG_HIDDEN);

    s_mode_at = now();
    lv_timer_create(tick, FRAME_MS, NULL);
    board_unlock();
}

void ui_set_mode(ui_mode_t mode)
{
    board_lock(0);
    if (mode != s_mode) {
        if (mode == UI_ALERT) s_alarm_from = now();
        s_mode = mode;
        s_mode_at = now();
    }
    board_unlock();
}

void ui_set_status(const char *name, const char *status)
{
    board_lock(0);
    char n[32];
    ascii(n, sizeof n, name);
    lv_label_set_text_fmt(s_status, "%s - %s", n, status);
    board_unlock();
}

void ui_caption(const char *text)
{
    board_lock(0);
    static char t[400];
    ascii(t, sizeof t, text);
    lv_label_set_text(s_caption, t);
    lv_obj_set_style_text_color(s_caption, lv_color_hex(COLOR_TEXT), 0);
    s_caption_at = now();
    board_unlock();
}

void ui_mic_level(int level)
{
    s_level = level < 0 ? 0 : level > 100 ? 100 : level;   /* read by the next frame */
}

void ui_battery(int pct, bool charging)
{
    board_lock(0);
    if (pct < 0) {
        lv_label_set_text(s_batt, charging ? LV_SYMBOL_CHARGE : "");
    } else {
        const char *sym = pct > 80 ? LV_SYMBOL_BATTERY_FULL : pct > 55 ? LV_SYMBOL_BATTERY_3
                        : pct > 30 ? LV_SYMBOL_BATTERY_2 : pct > 10 ? LV_SYMBOL_BATTERY_1 : LV_SYMBOL_BATTERY_EMPTY;
        lv_label_set_text_fmt(s_batt, "%s%s %d%%", charging ? LV_SYMBOL_CHARGE " " : "", sym, pct);
        lv_obj_set_style_text_color(s_batt, lv_color_hex(pct <= 15 && !charging ? COLOR_BATTERY_LOW : COLOR_DIM), 0);
    }
    board_unlock();
}

void ui_approval(const char *request_id, const char *text)
{
    board_lock(0);
    if (!request_id || !request_id[0]) {
        s_card_id[0] = 0;
        lv_obj_add_flag(s_card, LV_OBJ_FLAG_HIDDEN);
    } else if (strcmp(request_id, s_card_id)) {
        snprintf(s_card_id, sizeof s_card_id, "%s", request_id);
        static char t[200];
        ascii(t, sizeof t, text && text[0] ? text : "Allow this?");
        lv_label_set_text(s_card_text, t);
        lv_obj_remove_flag(s_card, LV_OBJ_FLAG_HIDDEN);
    }
    board_unlock();
}

void ui_clock_ready(void)
{
    board_lock(0);
    s_clock = true;
    board_unlock();
}

void ui_setup(const char *text)
{
    board_lock(0);
    lv_obj_t *scr = lv_screen_active();
    for (int i = lv_obj_get_child_count(scr) - 1; i >= 0; i--) lv_obj_add_flag(lv_obj_get_child(scr, i), LV_OBJ_FLAG_HIDDEN);
    lv_obj_t *l = label(scr, &lv_font_montserrat_20, COLOR_TEXT);
    lv_obj_set_width(l, 280);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_label_set_text(l, text);
    lv_obj_center(l);
    s_caption = l;   /* ui_caption writes here from now on ("Saved. Restarting...") */
    s_caption_at = 0;
    board_unlock();
}
