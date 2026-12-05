/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 zvenson (from OberVave; the Firmware Hub's look)
 * Copyright (C) 2026 illuminus5 (Skiff: the idea, a loader that draws, its 5 x 7 letters and the order of things) */
/* FM-1 update screen. The shared Barlow fonts are linked into the loader's RAM image
 * so the screen works while the application in flash is being replaced. */
#define CV_MAX (240u * 28u)        /* one strip for the largest Barlow face */
#include "../src/gfx.c"
#include "../src/ui_colors.h"
#ifndef LDR_NAME
#define LDR_NAME "LEZVIE"
#endif
#ifndef LDR_COLOUR
#define LDR_COLOUR UI_ACCENT
#endif
#define LDR_BG UI_BG
#define LDR_INK UI_TEXT
#define LDR_SUB UI_LABEL
#define LDR_DIM UI_EDGE
#define LDR_ERROR UI_RECORD
#define LDR_MIX(a, b) ((((a) >> 11) + ((b) >> 11)) / 2u << 11 | ((((a) >> 5) & 63u) + (((b) >> 5) & 63u)) / 2u << 5 | \
                       (((a) & 31u) + ((b) & 31u)) / 2u)
#define LDR_TAIL LDR_MIX(LDR_COLOUR, LDR_DIM)   /* the waiting light's afterglow: halfway to a segment off */

#define LDR_SEGS 20u                     /* the segments: 9 px and a 2 px gap, 218 px, centred */
#define LDR_SEG_W 9u
#define LDR_SEG_X 11u
#define LDR_SEG_Y 150u
#define LDR_SEG_H 10u

static void ldr_text(uint32_t y, const felucca_font_t *font, uint16_t color, const char *text)
{
    draw_text_box_bg(0, y, 240, font, text, color, LDR_BG, 1);
}

static void ldr_seg(uint32_t i, uint16_t c)
{
    lcd_fill(LDR_SEG_X + i * (LDR_SEG_W + 2u), LDR_SEG_Y, LDR_SEG_W, LDR_SEG_H, c);
}
enum { LDR_WAITING, LDR_CHECKING, LDR_WRITING, LDR_FINISHING, LDR_COMPLETE, LDR_FAILED, LDR_UNSUPPORTED };
static uint32_t ldr_stage, ldr_lit, ldr_pct;
static uint32_t ldr_pos, ldr_next;        /* The idle light's position and next update time. */

static void ldr_status(uint32_t stage)
{
    static const char *const title[] = {
        "UPDATE MODE", "CHECKING PACKAGE", "WRITING", "FINISHING", "UPDATE COMPLETE", "UPDATE FAILED", "FLASH UNSUPPORTED"
    };
    static const char *const hint[] = {
        "START UPDATE ON HOST", "KEEP USB CONNECTED", "KEEP USB CONNECTED", "KEEP USB CONNECTED",
        "RESTARTING", "RETRY FROM INSTALLER", "RESTARTING"
    };
    ldr_stage = stage;
    ldr_text(82, &FONT_MD, stage >= LDR_FAILED ? LDR_ERROR : LDR_INK, title[stage]);
    ldr_text(180, &FONT_MD, LDR_SUB, hint[stage]);
}

static void ldr_percent(uint32_t p)
{
    char t[5];
    uint32_t n = 0;
    ldr_pct = p;
    if (p > 100u) {
        ldr_text(110, &FONT_LG, LDR_INK, "");
        return;
    }
    if (p == 100u) t[n++] = '1';
    if (p >= 10u) t[n++] = (char)('0' + p / 10u % 10u);
    t[n++] = (char)('0' + p % 10u);
    t[n++] = '%';
    t[n] = 0;
    ldr_text(110, &FONT_LG, LDR_INK, t);
}

static void ldr_clear_progress(void)
{
    for (uint32_t i = 0; i < LDR_SEGS; ++i)
        ldr_seg(i, LDR_DIM);
    ldr_lit = 0;
    ldr_percent(101u);
}

static void ldr_screen(void)
{
    const felucca_font_t *name_font = text_w(&FONT_LG, LDR_NAME) <= 216 ? &FONT_LG : &FONT_MD;
    lcd_init();
    lcd_fill(0, 0, 240, 240, LDR_BG);
    ldr_text(42u - name_font->h / 2u, name_font, LDR_COLOUR, LDR_NAME);
    lcd_fill(60, 65, 120, 2, LDR_COLOUR);
    ldr_status(LDR_WAITING);
    ldr_clear_progress();
    lcd_sync();
}

static uint32_t ldr_at(uint32_t pos) { return pos < LDR_SEGS ? pos : 2u * LDR_SEGS - 2u - pos; }
static void ldr_anim(uint32_t ms)
{
    uint32_t n = 2u * LDR_SEGS - 2u;
    if (ldr_stage > LDR_CHECKING || (int32_t)(ms - ldr_next) < 0) return;
    ldr_next = ms + 60u;
    ldr_seg(ldr_at((ldr_pos + n - 1u) % n), LDR_DIM);
    ldr_seg(ldr_at(ldr_pos), LDR_TAIL);
    ldr_pos = (ldr_pos + 1u) % n;
    ldr_seg(ldr_at(ldr_pos), LDR_COLOUR);
    lcd_sync();
}

static void ldr_checking(void)
{
    ldr_pos = 0;
    ldr_clear_progress();
    ldr_status(LDR_CHECKING);
    lcd_sync();
}

static void ldr_bar(uint32_t done, uint32_t total)
{
    /* The application area is small enough for 32-bit multiplication. */
    uint32_t n = done * LDR_SEGS / total, p = done * 100u / total;
    if (ldr_stage != LDR_WRITING) {
        ldr_clear_progress();
        ldr_status(LDR_WRITING);
    }
    for (; ldr_lit < n; ++ldr_lit)
        ldr_seg(ldr_lit, LDR_COLOUR);
    if (p != ldr_pct) ldr_percent(p);
    if (done == total) ldr_status(LDR_FINISHING);
    lcd_sync();
}

static void ldr_result(uint32_t complete, uint32_t unsupported)
{
    if (!complete) ldr_clear_progress();
    ldr_status(complete ? LDR_COMPLETE : unsupported ? LDR_UNSUPPORTED : LDR_FAILED);
    lcd_sync();
}
