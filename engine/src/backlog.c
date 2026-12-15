/*
 * backlog.c — Native-DPI Visual Novel Dialogue Backlog Overlay for Divi-Dead.
 *
 * Features:
 *   - Stores up to 200 recent dialogue lines & player choices in a ring buffer.
 *   - Parses [Speaker] tags (sky-blue), converts '@' -> '"', preserves TL Notes
 *     (pale gold), and remembers character voice clips for one-click replay.
 *   - Open with Mouse Wheel Up (or B / PageUp) during gameplay.
 *   - Scroll with Mouse Wheel / Up / Down / PageUp / PageDown / Home / End.
 *   - Close by scrolling Mouse Wheel Down past the bottom, Right-Click, Esc, or B.
 *   - Zero-lag event handling: only requests a repaint when scroll/hover/open state changes.
 */

#include "backlog.h"
#include "qol.h"
#include "tl_note.h"
#include "linux_render.h"
#include "main.h"

#include <SDL2/SDL_ttf.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BACKLOG_MAX_ENTRIES 200
#define BACKLOG_MAX_WRAPPED 12

typedef struct {
    char     script[20];
    uint32_t offset;
    char     speaker[64];
    char     text[512];
    char     voice[32];
    char     tl_note[256];
    int      is_choice;
} BacklogEntry;

static BacklogEntry g_entries[BACKLOG_MAX_ENTRIES];
static int          g_head  = 0; /* Index of oldest entry */
static int          g_count = 0; /* Number of valid entries (0..BACKLOG_MAX_ENTRIES) */

static char g_pending_voice[32] = {0};

/* UI State */
static int      g_open            = 0;
static int      g_scroll_px       = 0; /* Pixels scrolled UP from bottom (0 = bottom/newest) */
static int      g_max_scroll_px   = 0;
static int      g_scroll_step_px  = 72;
static int      g_page_step_px    = 360;
static SDL_Rect g_panel_box       = {0, 0, 0, 0};
static SDL_Rect g_close_btn       = {0, 0, 0, 0};
static int      g_hover_close     = 0;

/* Visible voice replay buttons hit-tested on hover/click */
#define BACKLOG_MAX_VOICE_BTNS 32
typedef struct {
    SDL_Rect rect;
    int      entry_idx; /* Logical index 0..g_count-1 */
} VoiceBtn;

static VoiceBtn g_voice_btns[BACKLOG_MAX_VOICE_BTNS];
static int      g_voice_btn_count = 0;
static int      g_hover_voice_idx = -1; /* Logical entry index hovered */

/* -------------------------------------------------------------------------- */
/* Helpers                                                                    */
/* -------------------------------------------------------------------------- */

static BacklogEntry *entry_at(int logical_idx) {
    if (logical_idx < 0 || logical_idx >= g_count) return NULL;
    return &g_entries[(g_head + logical_idx) % BACKLOG_MAX_ENTRIES];
}

static int has_non_ascii(const char *s) {
    if (!s) return 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p >= 0x80) return 1;
    }
    return 0;
}

/* Copy string while converting '@' -> '"', stripping CR/LF, and validating UTF-8. */
static void sanitize_text(const char *src, char *dst, size_t dst_sz) {
    if (!dst || dst_sz == 0) return;
    if (!src) { dst[0] = '\0'; return; }

    size_t out = 0;
    const unsigned char *p = (const unsigned char *)src;
    while (*p && out + 4 < dst_sz) {
        unsigned char c = *p;
        if (c < 0x80) {
            if (c == '@') c = '"';
            else if (c == '\r' || c == '\n' || c == '\t') c = ' ';
            else if (c < 0x20) { p++; continue; }
            dst[out++] = (char)c;
            p++;
        } else if ((c & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) {
            dst[out++] = (char)p[0];
            dst[out++] = (char)p[1];
            p += 2;
        } else if ((c & 0xF0) == 0xE0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) {
            dst[out++] = (char)p[0];
            dst[out++] = (char)p[1];
            dst[out++] = (char)p[2];
            p += 3;
        } else if ((c & 0xF8) == 0xF0 && (p[1] & 0xC0) == 0x80 &&
                   (p[2] & 0xC0) == 0x80 && (p[3] & 0xC0) == 0x80) {
            dst[out++] = (char)p[0];
            dst[out++] = (char)p[1];
            dst[out++] = (char)p[2];
            dst[out++] = (char)p[3];
            p += 4;
        } else {
            /* Invalid UTF-8 byte (e.g. raw Shift-JIS in untranslated script) */
            dst[out++] = '?';
            p++;
        }
    }
    dst[out] = '\0';
}

static void trim_inplace(char *s) {
    if (!s || !*s) return;
    char *start = s;
    while (*start == ' ') start++;
    if (start != s) memmove(s, start, strlen(start) + 1);
    size_t len = strlen(s);
    while (len > 0 && s[len - 1] == ' ') s[--len] = '\0';
}

static int point_in_rect(int x, int y, SDL_Rect r) {
    return (r.w > 0 && r.h > 0 && x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h);
}

/* -------------------------------------------------------------------------- */
/* Public Data API                                                            */
/* -------------------------------------------------------------------------- */

void backlog_clear(void) {
    g_head = 0;
    g_count = 0;
    g_pending_voice[0] = '\0';
    g_scroll_px = 0;
    g_max_scroll_px = 0;
    g_open = 0;
    g_voice_btn_count = 0;
    g_hover_voice_idx = -1;
    g_hover_close = 0;
}

void backlog_set_pending_voice(const char *voice_name) {
    if (!voice_name || !voice_name[0]) {
        g_pending_voice[0] = '\0';
        return;
    }
    snprintf(g_pending_voice, sizeof(g_pending_voice), "%s", voice_name);
}

void backlog_push_line(const char *script_name, uint32_t offset,
                       const char *raw_text, const char *tl_note_text) {
    if (!raw_text || !raw_text[0]) return;

    /* Avoid duplicate consecutive push for the exact same script+offset */
    if (g_count > 0 && script_name && script_name[0]) {
        BacklogEntry *last = entry_at(g_count - 1);
        if (last && !last->is_choice && last->offset == offset &&
            strcmp(last->script, script_name) == 0) {
            return;
        }
    }

    char clean[512];
    sanitize_text(raw_text, clean, sizeof(clean));
    trim_inplace(clean);
    if (!clean[0]) {
        g_pending_voice[0] = '\0';
        return;
    }

    int slot;
    if (g_count < BACKLOG_MAX_ENTRIES) {
        slot = (g_head + g_count) % BACKLOG_MAX_ENTRIES;
        g_count++;
    } else {
        slot = g_head;
        g_head = (g_head + 1) % BACKLOG_MAX_ENTRIES;
    }

    BacklogEntry *e = &g_entries[slot];
    memset(e, 0, sizeof(*e));
    if (script_name) snprintf(e->script, sizeof(e->script), "%s", script_name);
    e->offset = offset;
    e->is_choice = 0;

    /* Parse leading [Speaker] tag if present */
    if (clean[0] == '[') {
        char *close_br = strchr(clean + 1, ']');
        if (close_br && (size_t)(close_br - (clean + 1)) < sizeof(e->speaker) - 1) {
            size_t slen = (size_t)(close_br - (clean + 1));
            memcpy(e->speaker, clean + 1, slen);
            e->speaker[slen] = '\0';
            trim_inplace(e->speaker);

            const char *rest = close_br + 1;
            while (*rest == ' ') rest++;
            snprintf(e->text, sizeof(e->text), "%s", rest);
        } else {
            snprintf(e->text, sizeof(e->text), "%s", clean);
        }
    } else {
        snprintf(e->text, sizeof(e->text), "%s", clean);
    }

    if (g_pending_voice[0]) {
        snprintf(e->voice, sizeof(e->voice), "%s", g_pending_voice);
        g_pending_voice[0] = '\0';
    }

    if (tl_note_text && tl_note_text[0]) {
        sanitize_text(tl_note_text, e->tl_note, sizeof(e->tl_note));
        trim_inplace(e->tl_note);
    }
}

void backlog_push_choice(const char *choice_text) {
    if (!choice_text || !choice_text[0]) return;

    char clean[512];
    sanitize_text(choice_text, clean, sizeof(clean));
    trim_inplace(clean);
    if (!clean[0]) return;

    int slot;
    if (g_count < BACKLOG_MAX_ENTRIES) {
        slot = (g_head + g_count) % BACKLOG_MAX_ENTRIES;
        g_count++;
    } else {
        slot = g_head;
        g_head = (g_head + 1) % BACKLOG_MAX_ENTRIES;
    }

    BacklogEntry *e = &g_entries[slot];
    memset(e, 0, sizeof(*e));
    e->is_choice = 1;
    snprintf(e->text, sizeof(e->text), "%s", clean);
    g_pending_voice[0] = '\0';
}

/* -------------------------------------------------------------------------- */
/* Overlay State & Event Handling                                             */
/* -------------------------------------------------------------------------- */

int backlog_is_open(void) {
    return g_open;
}

int backlog_count(void) {
    return g_count;
}

void backlog_open(void) {
    if (g_count == 0) {
        qol_toast("Backlog is empty");
        return;
    }
    qol_stop_skip_lock();
    qol_set_skip_held(0);
    g_open = 1;
    g_scroll_px = 0; /* Start at bottom (newest entries) */
    g_hover_voice_idx = -1;
    g_hover_close = 0;
}

void backlog_close(void) {
    g_open = 0;
    g_hover_voice_idx = -1;
    g_hover_close = 0;
}

static int scroll_by(int delta_up, int close_past_bottom) {
    if (delta_up < 0 && g_scroll_px <= 0 && close_past_bottom) {
        backlog_close();
        return 1;
    }
    int prev = g_scroll_px;
    g_scroll_px += delta_up;
    if (g_scroll_px < 0) g_scroll_px = 0;
    if (g_scroll_px > g_max_scroll_px) g_scroll_px = g_max_scroll_px;
    return (g_scroll_px != prev);
}

static int find_voice_btn_at(int ox, int oy) {
    for (int i = 0; i < g_voice_btn_count; i++) {
        if (point_in_rect(ox, oy, g_voice_btns[i].rect)) {
            return g_voice_btns[i].entry_idx;
        }
    }
    return -1;
}

int backlog_handle_event(const SDL_Event *ev, int *needs_redraw) {
    if (needs_redraw) *needs_redraw = 0;
    if (!g_open || !ev) return 0;

    switch (ev->type) {
        case SDL_MOUSEWHEEL: {
            int wy = ev->wheel.y;
#if SDL_VERSION_ATLEAST(2, 0, 4)
            if (ev->wheel.direction == SDL_MOUSEWHEEL_FLIPPED) wy = -wy;
#endif
            if (wy != 0) {
                int changed = scroll_by(wy * g_scroll_step_px, 1);
                if (changed && needs_redraw) *needs_redraw = 1;
            }
            return 1;
        }
        case SDL_KEYDOWN: {
            SDL_Keycode sym = ev->key.keysym.sym;
            if (sym == SDLK_ESCAPE || sym == SDLK_b) {
                if (!ev->key.repeat) {
                    backlog_close();
                    if (needs_redraw) *needs_redraw = 1;
                }
                return 1;
            }
            if (sym == SDLK_F1) {
                if (!ev->key.repeat) {
                    backlog_close();
                    qol_menu_open();
                    if (needs_redraw) *needs_redraw = 1;
                }
                return 1;
            }
            if (sym == SDLK_UP || sym == SDLK_w) {
                if (scroll_by(+g_scroll_step_px, 0) && needs_redraw) *needs_redraw = 1;
                return 1;
            }
            if (sym == SDLK_DOWN || sym == SDLK_s) {
                if (scroll_by(-g_scroll_step_px, 1) && needs_redraw) *needs_redraw = 1;
                return 1;
            }
            if (sym == SDLK_PAGEUP) {
                if (scroll_by(+g_page_step_px, 0) && needs_redraw) *needs_redraw = 1;
                return 1;
            }
            if (sym == SDLK_PAGEDOWN) {
                if (scroll_by(-g_page_step_px, 1) && needs_redraw) *needs_redraw = 1;
                return 1;
            }
            if (sym == SDLK_HOME) {
                if (g_scroll_px != g_max_scroll_px) {
                    g_scroll_px = g_max_scroll_px;
                    if (needs_redraw) *needs_redraw = 1;
                }
                return 1;
            }
            if (sym == SDLK_END) {
                if (g_scroll_px != 0) {
                    g_scroll_px = 0;
                    if (needs_redraw) *needs_redraw = 1;
                }
                return 1;
            }
            return 1;
        }
        case SDL_KEYUP:
            return 1;
        case SDL_MOUSEMOTION: {
            int ox = ev->motion.x, oy = ev->motion.y;
            linux_render_window_to_output(ev->motion.x, ev->motion.y, &ox, &oy);
            int hc = point_in_rect(ox, oy, g_close_btn);
            int hv = find_voice_btn_at(ox, oy);
            if (hc != g_hover_close || hv != g_hover_voice_idx) {
                g_hover_close = hc;
                g_hover_voice_idx = hv;
                if (needs_redraw) *needs_redraw = 1;
            }
            return 1;
        }
        case SDL_MOUSEBUTTONUP: {
            if (ev->button.button == SDL_BUTTON_RIGHT) {
                backlog_close();
                if (needs_redraw) *needs_redraw = 1;
                return 1;
            }
            if (ev->button.button == SDL_BUTTON_LEFT) {
                int ox = ev->button.x, oy = ev->button.y;
                linux_render_window_to_output(ev->button.x, ev->button.y, &ox, &oy);
                if (point_in_rect(ox, oy, g_close_btn) || !point_in_rect(ox, oy, g_panel_box)) {
                    backlog_close();
                    if (needs_redraw) *needs_redraw = 1;
                    return 1;
                }
                int v_idx = find_voice_btn_at(ox, oy);
                if (v_idx >= 0) {
                    BacklogEntry *e = entry_at(v_idx);
                    if (e && e->voice[0]) {
                        GAME_VOICE_PLAY(e->voice);
                    }
                    return 1;
                }
                return 1;
            }
            return 1;
        }
        case SDL_MOUSEBUTTONDOWN:
            return 1;
        default:
            return 0;
    }
}

/* -------------------------------------------------------------------------- */
/* Word Wrapping & Native-DPI Rendering                                       */
/* -------------------------------------------------------------------------- */

static int wrap_lines(TTF_Font *font, const char *text, int max_w,
                      char out[][256], int max_lines) {
    if (!font || !text || !text[0] || max_lines <= 0) return 0;

    int count = 0;
    const char *p = text;
    while (*p && count < max_lines) {
        while (*p == ' ') p++;
        if (!*p) break;

        char line[256] = {0};
        size_t len = 0;

        while (*p) {
            const char *word_start = p;
            while (*p && *p != ' ') p++;
            size_t wlen = (size_t)(p - word_start);
            while (*p == ' ') p++;

            char cand[256];
            if (len == 0) {
                size_t copy = (wlen < sizeof(cand) - 1) ? wlen : sizeof(cand) - 1;
                memcpy(cand, word_start, copy);
                cand[copy] = '\0';
            } else {
                if (len + 1 + wlen >= sizeof(cand)) {
                    p = word_start;
                    break;
                }
                memcpy(cand, line, len);
                cand[len] = ' ';
                memcpy(cand + len + 1, word_start, wlen);
                cand[len + 1 + wlen] = '\0';
            }

            int tw = 0, th = 0;
            TTF_SizeUTF8(font, cand, &tw, &th);
            if (tw <= max_w || len == 0) {
                snprintf(line, sizeof(line), "%s", cand);
                len = strlen(line);
            } else {
                p = word_start;
                break;
            }
        }

        snprintf(out[count], 256, "%s", line);
        count++;
    }
    return count;
}

static void draw_text_at(SDL_Renderer *ren, TTF_Font *font, const char *text,
                         int x, int y, SDL_Color color, int align) {
    if (!font || !text || !text[0]) return;
    SDL_Surface *surf = TTF_RenderUTF8_Blended(font, text, color);
    if (!surf) return;
    SDL_Texture *tex = SDL_CreateTextureFromSurface(ren, surf);
    if (!tex) { SDL_FreeSurface(surf); return; }

    int dx = x;
    if (align == 1) dx = x - surf->w / 2;
    else if (align == 2) dx = x - surf->w;

    SDL_Rect dst = { dx, y, surf->w, surf->h };
    SDL_RenderCopy(ren, tex, NULL, &dst);
    SDL_DestroyTexture(tex);
    SDL_FreeSurface(surf);
}

static TTF_Font *pick_font(const char *s, TTF_Font *latin, int pt_cjk) {
    if (has_non_ascii(s)) {
        TTF_Font *cjk = tl_note_get_cjk_font(pt_cjk);
        if (cjk) return cjk;
    }
    return latin;
}

typedef struct {
    int total_h;
    int speaker_h;
    int body_lines;
    int note_lines;
} EntryLayout;

static EntryLayout measure_entry(const BacklogEntry *e, TTF_Font *f_body,
                                 TTF_Font *f_small, int pt_body, int pt_small,
                                 int content_w, int pad_entry_y,
                                 char body_buf[][256], char note_buf[][256]) {
    EntryLayout lay = {0, 0, 0, 0};
    int lh_body  = TTF_FontLineSkip(f_body);
    int lh_small = TTF_FontLineSkip(f_small);

    lay.total_h = pad_entry_y;
    if (e->is_choice) {
        char choice_str[544];
        snprintf(choice_str, sizeof(choice_str), "> Choice: %s", e->text);
        TTF_Font *fb = pick_font(choice_str, f_small, pt_small);
        lay.body_lines = wrap_lines(fb, choice_str, content_w, body_buf, 4);
        lay.total_h += lay.body_lines * lh_small + pad_entry_y;
        return lay;
    }

    if (e->speaker[0] || e->voice[0]) {
        lay.speaker_h = lh_small + 2;
        lay.total_h += lay.speaker_h;
    }

    TTF_Font *fb = pick_font(e->text, f_body, pt_body);
    lay.body_lines = wrap_lines(fb, e->text, content_w, body_buf, BACKLOG_MAX_WRAPPED);
    if (lay.body_lines < 1) lay.body_lines = 1;
    lay.total_h += lay.body_lines * lh_body;

    if (e->tl_note[0]) {
        TTF_Font *fn = pick_font(e->tl_note, f_small, pt_small);
        lay.note_lines = wrap_lines(fn, e->tl_note, content_w - 16, note_buf, 6);
        lay.total_h += 4 + lay.note_lines * lh_small;
    }

    lay.total_h += pad_entry_y;
    return lay;
}

void backlog_render(SDL_Renderer *renderer, const SDL_Rect *viewport) {
    if (!g_open || !renderer || !viewport) return;

    int pt_title = viewport->h / 32;
    int pt_body  = viewport->h / 40;
    int pt_small = viewport->h / 50;
    TTF_Font *f_title = qol_get_font(pt_title);
    TTF_Font *f_body  = qol_get_font(pt_body);
    TTF_Font *f_small = qol_get_font(pt_small);
    if (!f_title || !f_body || !f_small) return;

    int lh_body  = TTF_FontLineSkip(f_body);
    int lh_small = TTF_FontLineSkip(f_small);
    g_scroll_step_px = lh_body * 3;
    if (g_scroll_step_px < 40) g_scroll_step_px = 40;

    /* Dim backdrop */
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(renderer, 6, 7, 12, 188);
    SDL_RenderFillRect(renderer, viewport);

    /* Centered panel (86% width x 86% height of viewport) */
    int panel_w = (viewport->w * 86) / 100;
    int panel_h = (viewport->h * 86) / 100;
    if (panel_w < 540) panel_w = 540;
    if (panel_w > viewport->w - 20) panel_w = viewport->w - 20;
    if (panel_h > viewport->h - 20) panel_h = viewport->h - 20;

    SDL_Rect box = {
        viewport->x + (viewport->w - panel_w) / 2,
        viewport->y + (viewport->h - panel_h) / 2,
        panel_w,
        panel_h
    };
    g_panel_box = box;

    /* Charcoal panel + double gold border */
    SDL_SetRenderDrawColor(renderer, 12, 13, 21, 246);
    SDL_RenderFillRect(renderer, &box);
    SDL_SetRenderDrawColor(renderer, 212, 175, 55, 245);
    SDL_RenderDrawRect(renderer, &box);
    SDL_Rect inner = { box.x + 2, box.y + 2, box.w - 4, box.h - 4 };
    SDL_SetRenderDrawColor(renderer, 212, 175, 55, 85);
    SDL_RenderDrawRect(renderer, &inner);

    SDL_Color c_gold    = { 246, 224, 152, 255 };
    SDL_Color c_white   = { 238, 240, 246, 255 };
    SDL_Color c_speaker = { 142, 198, 255, 255 };
    SDL_Color c_note    = { 228, 206, 138, 255 };
    SDL_Color c_choice  = { 148, 232, 196, 255 };
    SDL_Color c_dim     = { 164, 170, 188, 255 };

    int pad_x = 24;
    int pad_y = 14;
    int header_h = TTF_FontLineSkip(f_title) + 14;
    int footer_h = lh_small + 16;

    /* Header */
    char title_buf[64];
    snprintf(title_buf, sizeof(title_buf), "Dialogue Backlog (%d)", g_count);
    draw_text_at(renderer, f_title, title_buf, box.x + pad_x, box.y + pad_y, c_gold, 0);

    /* Close button [Close] in top-right of header */
    {
        const char *clbl = "Close [Esc]";
        int cw = 0, ch = 0;
        TTF_SizeUTF8(f_small, clbl, &cw, &ch);
        int bw = cw + 18;
        int bh = ch + 8;
        SDL_Rect cr = {
            box.x + box.w - pad_x - bw,
            box.y + pad_y + (TTF_FontLineSkip(f_title) - bh) / 2,
            bw, bh
        };
        g_close_btn = cr;
        if (g_hover_close) {
            SDL_SetRenderDrawColor(renderer, 212, 175, 55, 215);
            SDL_RenderFillRect(renderer, &cr);
            draw_text_at(renderer, f_small, clbl, cr.x + 9, cr.y + 4, (SDL_Color){14, 16, 24, 255}, 0);
        } else {
            SDL_SetRenderDrawColor(renderer, 28, 30, 44, 220);
            SDL_RenderFillRect(renderer, &cr);
            SDL_SetRenderDrawColor(renderer, 212, 175, 55, 175);
            SDL_RenderDrawRect(renderer, &cr);
            draw_text_at(renderer, f_small, clbl, cr.x + 9, cr.y + 4, c_gold, 0);
        }
    }

    int div_top_y = box.y + pad_y + header_h - 4;
    int div_bot_y = box.y + box.h - pad_y - footer_h + 4;
    SDL_SetRenderDrawColor(renderer, 212, 175, 55, 110);
    SDL_RenderDrawLine(renderer, box.x + pad_x, div_top_y, box.x + box.w - pad_x, div_top_y);
    SDL_RenderDrawLine(renderer, box.x + pad_x, div_bot_y, box.x + box.w - pad_x, div_bot_y);

    /* Scrollable content area */
    int scrollbar_w = 8;
    SDL_Rect list_rect = {
        box.x + pad_x,
        div_top_y + 6,
        box.w - pad_x * 2 - scrollbar_w - 10,
        div_bot_y - div_top_y - 12
    };
    if (list_rect.h < 40) list_rect.h = 40;
    g_page_step_px = (list_rect.h * 80) / 100;
    if (g_page_step_px < 100) g_page_step_px = 100;

    int pad_entry_y = 10;
    int heights[BACKLOG_MAX_ENTRIES];
    int total_h = 0;

    char tmp_body[BACKLOG_MAX_WRAPPED][256];
    char tmp_note[6][256];

    for (int i = 0; i < g_count; i++) {
        BacklogEntry *e = entry_at(i);
        EntryLayout lay = measure_entry(e, f_body, f_small, pt_body, pt_small,
                                        list_rect.w - 8, pad_entry_y, tmp_body, tmp_note);
        heights[i] = lay.total_h;
        total_h += lay.total_h;
    }

    g_max_scroll_px = total_h - list_rect.h;
    if (g_max_scroll_px < 0) g_max_scroll_px = 0;
    if (g_scroll_px > g_max_scroll_px) g_scroll_px = g_max_scroll_px;
    if (g_scroll_px < 0) g_scroll_px = 0;

    /* Position top of content:
     * When total_h <= list_rect.h, align near bottom (or top? top is easier to read when only 2 lines exist!)
     * When total_h > list_rect.h, scroll=0 pins bottom of content to bottom of list_rect. */
    int content_top_y;
    if (total_h <= list_rect.h) {
        content_top_y = list_rect.y;
    } else {
        content_top_y = (list_rect.y + list_rect.h) - total_h + g_scroll_px;
    }

    /* Render visible entries clipped to list_rect */
    g_voice_btn_count = 0;
    SDL_RenderSetClipRect(renderer, &list_rect);

    int cur_y = content_top_y;
    for (int i = 0; i < g_count; i++) {
        int eh = heights[i];
        int ey_end = cur_y + eh;

        if (ey_end >= list_rect.y && cur_y <= list_rect.y + list_rect.h) {
            BacklogEntry *e = entry_at(i);
            EntryLayout lay = measure_entry(e, f_body, f_small, pt_body, pt_small,
                                            list_rect.w - 8, pad_entry_y, tmp_body, tmp_note);

            /* Subtle highlight tint on the newest (current) line */
            if (i == g_count - 1 && !e->is_choice) {
                SDL_Rect hi = { list_rect.x, cur_y + 2, list_rect.w, eh - 4 };
                SDL_SetRenderDrawColor(renderer, 34, 42, 66, 95);
                SDL_RenderFillRect(renderer, &hi);
            }

            int ty = cur_y + pad_entry_y;
            int tx = list_rect.x + 6;

            if (e->is_choice) {
                char choice_str[544];
                snprintf(choice_str, sizeof(choice_str), "> Choice: %s", e->text);
                TTF_Font *fb = pick_font(choice_str, f_small, pt_small);
                for (int l = 0; l < lay.body_lines; l++) {
                    draw_text_at(renderer, fb, tmp_body[l], tx, ty, c_choice, 0);
                    ty += lh_small;
                }
            } else {
                if (e->speaker[0] || e->voice[0]) {
                    if (e->speaker[0]) {
                        TTF_Font *fs = pick_font(e->speaker, f_small, pt_small);
                        draw_text_at(renderer, fs, e->speaker, tx, ty, c_speaker, 0);
                    }
                    if (e->voice[0] && g_voice_btn_count < BACKLOG_MAX_VOICE_BTNS) {
                        const char *vlbl = "Play Voice";
                        int vw = 0, vh = 0;
                        TTF_SizeUTF8(f_small, vlbl, &vw, &vh);
                        int bx = list_rect.x + list_rect.w - vw - 16;
                        int bh = vh + 4;
                        SDL_Rect vr = { bx, ty - 2, vw + 12, bh };
                        /* Only register hit-rect if visible inside list_rect */
                        if (vr.y >= list_rect.y - 4 && vr.y + vr.h <= list_rect.y + list_rect.h + 4) {
                            g_voice_btns[g_voice_btn_count].rect = vr;
                            g_voice_btns[g_voice_btn_count].entry_idx = i;
                            g_voice_btn_count++;
                        }
                        int hovered = (g_hover_voice_idx == i);
                        if (hovered) {
                            SDL_SetRenderDrawColor(renderer, 212, 175, 55, 225);
                            SDL_RenderFillRect(renderer, &vr);
                            draw_text_at(renderer, f_small, vlbl, vr.x + 6, vr.y + 2,
                                         (SDL_Color){14, 16, 24, 255}, 0);
                        } else {
                            SDL_SetRenderDrawColor(renderer, 30, 38, 58, 210);
                            SDL_RenderFillRect(renderer, &vr);
                            SDL_SetRenderDrawColor(renderer, 142, 198, 255, 170);
                            SDL_RenderDrawRect(renderer, &vr);
                            draw_text_at(renderer, f_small, vlbl, vr.x + 6, vr.y + 2, c_speaker, 0);
                        }
                    }
                    ty += lay.speaker_h;
                }

                TTF_Font *fb = pick_font(e->text, f_body, pt_body);
                for (int l = 0; l < lay.body_lines; l++) {
                    draw_text_at(renderer, fb, tmp_body[l], tx, ty, c_white, 0);
                    ty += lh_body;
                }

                if (e->tl_note[0] && lay.note_lines > 0) {
                    ty += 4;
                    TTF_Font *fn = pick_font(e->tl_note, f_small, pt_small);
                    for (int l = 0; l < lay.note_lines; l++) {
                        draw_text_at(renderer, fn, tmp_note[l], tx + 12, ty, c_note, 0);
                        ty += lh_small;
                    }
                }
            }

            /* Subtle separator line between entries */
            if (i + 1 < g_count) {
                SDL_SetRenderDrawColor(renderer, 212, 175, 55, 42);
                SDL_RenderDrawLine(renderer, list_rect.x + 4, ey_end - 1,
                                   list_rect.x + list_rect.w - 4, ey_end - 1);
            }
        }

        cur_y = ey_end;
    }

    SDL_RenderSetClipRect(renderer, NULL);

    /* Scrollbar (when content overflows) */
    if (g_max_scroll_px > 0) {
        int track_x = list_rect.x + list_rect.w + 8;
        SDL_Rect track = { track_x, list_rect.y, scrollbar_w, list_rect.h };
        SDL_SetRenderDrawColor(renderer, 28, 32, 46, 200);
        SDL_RenderFillRect(renderer, &track);

        int thumb_h = (int)((double)list_rect.h * ((double)list_rect.h / (double)total_h));
        if (thumb_h < 28) thumb_h = 28;
        if (thumb_h > list_rect.h) thumb_h = list_rect.h;

        double frac_from_top = 1.0 - ((double)g_scroll_px / (double)g_max_scroll_px);
        int thumb_y = list_rect.y + (int)(frac_from_top * (double)(list_rect.h - thumb_h));
        SDL_Rect thumb = { track_x, thumb_y, scrollbar_w, thumb_h };
        SDL_SetRenderDrawColor(renderer, 212, 175, 55, 220);
        SDL_RenderFillRect(renderer, &thumb);
    }

    /* Footer hint */
    const char *foot = (g_scroll_px <= 0)
        ? "Wheel / Up-Down: Scroll  |  Wheel Down at bottom / Right-Click / Esc: Close"
        : "Wheel / Up-Down / PgUp-PgDn: Scroll  |  Right-Click / Esc: Close";
    draw_text_at(renderer, f_small, foot,
                 box.x + box.w / 2, div_bot_y + 8, c_dim, 1);
}
