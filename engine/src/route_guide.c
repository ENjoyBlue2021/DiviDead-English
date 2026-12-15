/*
 * route_guide.c — Spoiler-free Scenario Route Markers & Progress Overlay.
 *
 * Inspects runtime save.script, save.flags[], and the target bytecode at
 * (script + ptr) directly so markers remain 100% accurate across JP, EN,
 * and retranslated .AB scripts regardless of byte offset shifts.
 *
 * Strictly spoiler-free: displays only S1 / S2 / S1-S2 / End A / End B tags
 * and raw S1/S2 counts (no character names, ending titles, or plot hints).
 */

#include "route_guide.h"
#include "main.h"
#include "tl_note.h"

#include <SDL2/SDL_ttf.h>
#include <ctype.h>
#include <stdio.h>
#include <string.h>

#define MAX_ACTIVE_ITEMS 32

static RouteHintMode g_mode = ROUTE_HINT_MARKERS;

static int      g_active_kind = 0; /* 0 = none, 1 = dialogue options, 2 = map options */
static int      g_active_count = 0;
static int      g_active_sel = -1;
static SDL_Rect g_active_rects[MAX_ACTIVE_ITEMS];
static RouteTag g_active_tags[MAX_ACTIVE_ITEMS];
static int      g_active_chosen[MAX_ACTIVE_ITEMS];

/* Shared font helper (defined in qol.c) */
extern TTF_Font *qol_get_font(int pt_size);

void route_guide_set_mode(RouteHintMode mode) {
    if (mode < ROUTE_HINT_OFF || mode > ROUTE_HINT_PROGRESS) mode = ROUTE_HINT_OFF;
    g_mode = mode;
}

RouteHintMode route_guide_get_mode(void) {
    return g_mode;
}

void route_guide_cycle_mode(void) {
    g_mode = (RouteHintMode)((g_mode + 1) % 3);
}

const char *route_guide_mode_name(RouteHintMode mode) {
    switch (mode) {
        case ROUTE_HINT_OFF:      return "Off";
        case ROUTE_HINT_MARKERS:  return "Markers Only";
        case ROUTE_HINT_PROGRESS: return "Markers + Progress";
        default:                  return "Off";
    }
}

static void upper_stem(const char *in, char *out, size_t sz) {
    size_t i = 0;
    if (!in) { out[0] = '\0'; return; }
    while (in[i] && in[i] != '.' && i + 1 < sz) {
        out[i] = (char)toupper((unsigned char)in[i]);
        i++;
    }
    out[i] = '\0';
}

/* Advance past one instruction at script[pos], returning next pos or -1 on error */
static int step_insn(uint32_t pos, uint16_t *out_op,
                     uint16_t *out_flag, char *out_fop, uint16_t *out_fval,
                     uint32_t *out_ptr, char *out_str, size_t str_sz) {
    if (pos + 2 > sizeof(script)) return -1;
    uint16_t op = (uint16_t)(script[pos] | (script[pos + 1] << 8));
    if (out_op) *out_op = op;
    if (out_str && str_sz > 0) out_str[0] = '\0';
    pos += 2;

    switch (op) {
        case 0x06: case 0x07: case 0x0A: case 0x19:
        case 0x1E: case 0x1F: case 0x28: case 0x36:
        case 0x38: case 0x41: case 0x4D: case 0x4E: case 0x4F:
            return (int)pos;
        case 0x11: case 0x14: case 0x4A:
            return (pos + 2 <= sizeof(script)) ? (int)(pos + 2) : -1;
        case 0x02:
            if (pos + 4 > sizeof(script)) return -1;
            if (out_ptr) *out_ptr = mem4(script + pos);
            return (int)(pos + 4);
        case 0x03:
            return (pos + 6 <= sizeof(script)) ? (int)(pos + 6) : -1;
        case 0x04:
            if (pos + 5 > sizeof(script)) return -1;
            if (out_flag) *out_flag = mem2(script + pos);
            if (out_fop)  *out_fop  = (char)script[pos + 2];
            if (out_fval) *out_fval = mem2(script + pos + 3);
            return (int)(pos + 5);
        case 0x10:
            if (pos + 9 > sizeof(script)) return -1;
            if (out_flag) *out_flag = mem2(script + pos);
            if (out_fop)  *out_fop  = (char)script[pos + 2];
            if (out_fval) *out_fval = mem2(script + pos + 3);
            if (out_ptr)  *out_ptr  = mem4(script + pos + 5);
            return (int)(pos + 9);
        case 0x30:
            return (pos + 8 <= sizeof(script)) ? (int)(pos + 8) : -1;
        case 0x40:
            return (pos + 12 <= sizeof(script)) ? (int)(pos + 12) : -1;
        case 0x01: {
            if (pos + 4 > sizeof(script)) return -1;
            pos += 4;
            while (pos < sizeof(script) && script[pos] != 0) pos++;
            return (pos < sizeof(script)) ? (int)(pos + 1) : -1;
        }
        case 0x00: case 0x16: case 0x18: case 0x26:
        case 0x2B: case 0x35: case 0x46: case 0x47:
        case 0x4B: case 0x50: {
            size_t len = 0;
            uint32_t s = pos;
            while (pos < sizeof(script) && script[pos] != 0) pos++;
            if (pos >= sizeof(script)) return -1;
            if (out_str && str_sz > 0) {
                len = pos - s;
                if (len >= str_sz) len = str_sz - 1;
                memcpy(out_str, script + s, len);
                out_str[len] = '\0';
            }
            return (int)(pos + 1);
        }
        case 0x37: case 0x4C: {
            for (int k = 0; k < 2; k++) {
                while (pos < sizeof(script) && script[pos] != 0) pos++;
                if (pos >= sizeof(script)) return -1;
                pos++;
            }
            return (int)pos;
        }
        default:
            return -1;
    }
}

/* Classify a destination script name given the current script and save.flags[] */
static RouteTag classify_dest_script(const char *cur_stem, const char *dst_raw) {
    char dst[32];
    upper_stem(dst_raw, dst, sizeof(dst));
    if (!dst[0]) return ROUTE_TAG_NONE;

    uint32_t f0 = save.flags[0];
    int on_map = (strncmp(cur_stem, "MAP", 3) == 0);

    /* Direct S1 / S2 scripts */
    if (strcmp(dst, "F704") == 0 || strcmp(dst, "F707") == 0) return ROUTE_TAG_S1;
    if (strcmp(dst, "F804") == 0 || strcmp(dst, "F807") == 0) return ROUTE_TAG_S2;

    /* Decision 1 (F[0] == 12): Main Building -> 2nd floor (S1) vs Roof (S2) */
    if (f0 == 12) {
        if (strcmp(dst, "F11_2") == 0) return ROUTE_TAG_S1;
        if (strcmp(dst, "F13_2") == 0) return ROUTE_TAG_S2;
        if (on_map && strcmp(dst, "F10_2") == 0) return ROUTE_TAG_BOTH;
    }

    /* Decision 2 (Phase _3, F4_3 first visit before F[702]/F[802] set) */
    if (strcmp(dst, "F4_3") == 0 && save.flags[4] == 0 &&
        save.flags[702] == 0 && save.flags[802] == 0) {
        return ROUTE_TAG_BOTH;
    }

    /* Decision 3 (F[0] == 23): F15_5 (S1) vs F4_5 (S2) */
    if (f0 == 23) {
        if (strcmp(dst, "F15_5") == 0) return ROUTE_TAG_S1;
        if (strcmp(dst, "F4_5") == 0)  return ROUTE_TAG_S2;
    }

    /* Decision 5 (F[0] == 105): Main Building -> 2nd fl Art room (S1) vs Roof (S2) */
    if (f0 == 105) {
        if (strcmp(dst, "F11_14") == 0) return ROUTE_TAG_S1;
        if (strcmp(dst, "F13_14") == 0) return ROUTE_TAG_S2;
        if (on_map && strcmp(dst, "F10_14") == 0) return ROUTE_TAG_BOTH;
    }

    /* Decision 6 (F[0] == 111): F14_16 (S1) vs Main Building 3rd fl Tea Club (S2) */
    if (f0 == 111) {
        if (strcmp(dst, "F14_16") == 0) return ROUTE_TAG_S1;
        if (strcmp(dst, "F12_16") == 0) return ROUTE_TAG_S2;
        if (on_map && strcmp(dst, "F10_16") == 0) return ROUTE_TAG_S2;
    }

    /* Decision 7 (F[0] == 114): F17/F18 (S1 -> F707) vs F10_17 Nurse's office (S2 -> F807) */
    if (f0 == 114) {
        if (strcmp(dst, "F17_17") == 0 || strcmp(dst, "F17_18") == 0 ||
            strcmp(dst, "F18_17") == 0 || strcmp(dst, "F18_18") == 0) {
            return ROUTE_TAG_S1;
        }
        if (strcmp(dst, "F10_17") == 0) return ROUTE_TAG_S2;
    }

    return ROUTE_TAG_NONE;
}

/* Simulate a short bytecode trace from target_ptr (following unconditional JUMPs and true JUMP_IFs) */
static RouteTag peek_bytecode_tag(const char *cur_stem, uint32_t ptr) {
    uint32_t pos = ptr;
    for (int steps = 0; steps < 24; steps++) {
        uint16_t op = 0, flag = 0, fval = 0;
        char fop = 0;
        uint32_t jptr = 0;
        char str[64] = {0};

        int next = step_insn(pos, &op, &flag, &fop, &fval, &jptr, str, sizeof(str));
        if (next < 0) break;

        if (op == 0x04) { /* FLAG_SET */
            if (flag == 700 && fop == '+') return ROUTE_TAG_S1;
            if (flag == 800 && fop == '+') return ROUTE_TAG_S2;
            if (flag >= 701 && flag <= 708) return ROUTE_TAG_S1;
            if (flag >= 801 && flag <= 808) return ROUTE_TAG_S2;
            pos = (uint32_t)next;
            continue;
        }
        if (op == 0x18) { /* SCRIPT_CHANGE */
            return classify_dest_script(cur_stem, str);
        }
        if (op == 0x02) { /* JUMP */
            pos = jptr;
            continue;
        }
        if (op == 0x10) { /* JUMP_IF */
            uint32_t cur = (flag < 1000) ? save.flags[flag] : 0;
            int cond = 0;
            if (fop == '=') cond = (cur == fval);
            else if (fop == '}') cond = (cur > fval);
            else if (fop == '{') cond = (cur < fval);
            pos = cond ? (uint32_t)next : jptr;
            continue;
        }
        /* Stop scanning on interactive/end opcodes */
        if (op == 0x07 || op == 0x41 || op == 0x0A || op == 0x19) {
            break;
        }
        /* Allow skipping non-branching setup ops (sound/image/text) before SCRIPT_CHANGE */
        pos = (uint32_t)next;
    }
    return ROUTE_TAG_NONE;
}

RouteTag route_guide_eval_option(const char *script_name, uint32_t target_ptr, int opt_index, int opt_count) {
    char stem[32];
    upper_stem(script_name, stem, sizeof(stem));

    /* Special case: Final Ending Fork in F408 */
    if (strcmp(stem, "F408") == 0 && opt_count == 2) {
        return (opt_index == 0) ? ROUTE_TAG_END_A : ROUTE_TAG_END_B;
    }

    return peek_bytecode_tag(stem, target_ptr);
}

RouteTag route_guide_eval_map_option(const char *script_name, uint32_t target_ptr) {
    char stem[32];
    upper_stem(script_name, stem, sizeof(stem));
    return peek_bytecode_tag(stem, target_ptr);
}

int route_guide_option_menu_ordinal(uint32_t menu_offset) {
    int ord = 0;
    uint32_t pos = 0;
    while (pos < menu_offset && pos < sizeof(script)) {
        uint16_t op = 0;
        int next = step_insn(pos, &op, NULL, NULL, NULL, NULL, NULL, 0);
        if (next <= (int)pos) break;
        if (op == 0x06) ord++;
        pos = (uint32_t)next;
    }
    return ord;
}

void route_guide_clear_active(void) {
    g_active_kind = 0;
    g_active_count = 0;
    g_active_sel = -1;
}

void route_guide_set_active_options(int count, const SDL_Rect *rects, const RouteTag *tags, const int *chosen, int selected_idx) {
    g_active_kind = 1;
    g_active_count = (count > MAX_ACTIVE_ITEMS) ? MAX_ACTIVE_ITEMS : count;
    g_active_sel = selected_idx;
    for (int i = 0; i < g_active_count; i++) {
        g_active_rects[i] = rects[i];
        g_active_tags[i] = tags[i];
        g_active_chosen[i] = (chosen && chosen[i]) ? 1 : 0;
    }
}

void route_guide_set_active_map(int count, const SDL_Rect *rects, const RouteTag *tags, int selected_idx) {
    g_active_kind = 2;
    g_active_count = (count > MAX_ACTIVE_ITEMS) ? MAX_ACTIVE_ITEMS : count;
    g_active_sel = selected_idx;
    for (int i = 0; i < g_active_count; i++) {
        g_active_rects[i] = rects[i];
        g_active_tags[i] = tags[i];
        g_active_chosen[i] = 0;
    }
}

static const char *tag_label(RouteTag tag) {
    switch (tag) {
        case ROUTE_TAG_S1:    return "S1";
        case ROUTE_TAG_S2:    return "S2";
        case ROUTE_TAG_BOTH:  return "S1/S2";
        case ROUTE_TAG_END_A: return "End A";
        case ROUTE_TAG_END_B: return "End B";
        default:              return NULL;
    }
}

static void tag_colors(RouteTag tag, SDL_Color *bg, SDL_Color *border, SDL_Color *fg) {
    switch (tag) {
        case ROUTE_TAG_S1:
            *bg     = (SDL_Color){ 16,  38,  72, 232 };
            *border = (SDL_Color){ 90, 185, 255, 245 };
            *fg     = (SDL_Color){ 195, 235, 255, 255 };
            break;
        case ROUTE_TAG_S2:
            *bg     = (SDL_Color){ 64,  40,  12, 232 };
            *border = (SDL_Color){ 242, 188,  68, 245 };
            *fg     = (SDL_Color){ 255, 236, 178, 255 };
            break;
        case ROUTE_TAG_BOTH:
            *bg     = (SDL_Color){ 46,  24,  68, 232 };
            *border = (SDL_Color){ 204, 145, 255, 245 };
            *fg     = (SDL_Color){ 238, 214, 255, 255 };
            break;
        case ROUTE_TAG_END_A:
        case ROUTE_TAG_END_B:
            *bg     = (SDL_Color){ 22,  52,  46, 232 };
            *border = (SDL_Color){ 105, 224, 185, 245 };
            *fg     = (SDL_Color){ 205, 255, 236, 255 };
            break;
        default:
            *bg     = (SDL_Color){ 16, 16, 24, 220 };
            *border = (SDL_Color){ 180, 180, 180, 220 };
            *fg     = (SDL_Color){ 240, 240, 240, 255 };
            break;
    }
}

static void draw_badge(SDL_Renderer *ren, TTF_Font *font, int x, int y, const char *label,
                       SDL_Color bg, SDL_Color border, SDL_Color fg, int align_right) {
    if (!font || !label) return;
    SDL_Surface *surf = TTF_RenderUTF8_Blended(font, label, fg);
    if (!surf) return;
    SDL_Texture *tex = SDL_CreateTextureFromSurface(ren, surf);
    if (!tex) { SDL_FreeSurface(surf); return; }

    int pad_x = 7;
    int pad_y = 2;
    int bw = surf->w + pad_x * 2;
    int bh = surf->h + pad_y * 2;
    int bx = align_right ? (x - bw) : x;
    int by = y;

    SDL_Rect box = { bx, by, bw, bh };
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(ren, bg.r, bg.g, bg.b, bg.a);
    SDL_RenderFillRect(ren, &box);
    SDL_SetRenderDrawColor(ren, border.r, border.g, border.b, border.a);
    SDL_RenderDrawRect(ren, &box);

    SDL_Rect dst = { bx + pad_x, by + pad_y, surf->w, surf->h };
    SDL_RenderCopy(ren, tex, NULL, &dst);
    SDL_DestroyTexture(tex);
    SDL_FreeSurface(surf);
}

static SDL_Rect game_to_vp(const SDL_Rect *vp, const SDL_Rect *gr) {
    SDL_Rect out;
    out.x = vp->x + (gr->x * vp->w) / ORI_SCREEN_WIDTH;
    out.y = vp->y + (gr->y * vp->h) / ORI_SCREEN_HEIGHT;
    out.w = (gr->w * vp->w) / ORI_SCREEN_WIDTH;
    out.h = (gr->h * vp->h) / ORI_SCREEN_HEIGHT;
    return out;
}

static void draw_chosen_check(SDL_Renderer *ren, int right_x, int center_y, int size) {
    if (size < 14) size = 14;
    if (size > 26) size = 26;
    SDL_Rect box = { right_x - size, center_y - size / 2, size, size };
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(ren, 16, 52, 38, 232);
    SDL_RenderFillRect(ren, &box);
    SDL_SetRenderDrawColor(ren, 92, 224, 158, 245);
    SDL_RenderDrawRect(ren, &box);

    /* Crisp 2px-thick vector checkmark inside the pill */
    int x1 = box.x + (size * 22) / 100;
    int y1 = box.y + (size * 52) / 100;
    int x2 = box.x + (size * 44) / 100;
    int y2 = box.y + (size * 74) / 100;
    int x3 = box.x + (size * 79) / 100;
    int y3 = box.y + (size * 28) / 100;
    SDL_SetRenderDrawColor(ren, 185, 255, 218, 255);
    for (int dy = 0; dy <= 1; dy++) {
        SDL_RenderDrawLine(ren, x1, y1 + dy, x2, y2 + dy);
        SDL_RenderDrawLine(ren, x2, y2 + dy, x3, y3 + dy);
    }
}

static int badge_width_for(TTF_Font *font, const char *label) {
    if (!font || !label) return 0;
    int tw = 0, th = 0;
    TTF_SizeUTF8(font, label, &tw, &th);
    return tw + 14;
}

void route_guide_render(SDL_Renderer *renderer, const SDL_Rect *viewport) {
    if (!renderer || !viewport) return;

    int pt_badge = viewport->h / 46;
    if (pt_badge < 12) pt_badge = 12;
    if (pt_badge > 24) pt_badge = 24;
    TTF_Font *font = qol_get_font(pt_badge);

    /* 1. Render active option badges:
     *    - Previously-chosen checkmark ALWAYS renders (independent of Route Hints)
     *    - Spoiler-free S1/S2/End badges render when Route Hints != Off */
    if (g_active_kind == 1 && g_active_count > 0) {
        for (int i = 0; i < g_active_count; i++) {
            SDL_Rect r = game_to_vp(viewport, &g_active_rects[i]);
            int right_edge = r.x + r.w - 4;

            const char *lbl = (g_mode != ROUTE_HINT_OFF) ? tag_label(g_active_tags[i]) : NULL;
            if (lbl && font) {
                SDL_Color bg, border, fg;
                tag_colors(g_active_tags[i], &bg, &border, &fg);
                int tw = 0, th = 0;
                TTF_SizeUTF8(font, lbl, &tw, &th);
                int bh = th + 4;
                int by = r.y + (r.h - bh) / 2;
                draw_badge(renderer, font, right_edge, by, lbl, bg, border, fg, 1);
                right_edge -= badge_width_for(font, lbl) + 4;
            }
            if (g_active_chosen[i]) {
                int csz = (r.h * 72) / 100;
                draw_chosen_check(renderer, right_edge, r.y + r.h / 2, csz);
            }
        }
    } else if (g_active_kind == 2 && g_active_count > 0 && g_mode != ROUTE_HINT_OFF && font) {
        /* School map hotspots: draw crisp colored outline + compact tag above/beside hotspot */
        for (int i = 0; i < g_active_count; i++) {
            const char *lbl = tag_label(g_active_tags[i]);
            if (!lbl) continue;
            SDL_Rect r = game_to_vp(viewport, &g_active_rects[i]);
            SDL_Color bg, border, fg;
            tag_colors(g_active_tags[i], &bg, &border, &fg);

            SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
            /* Subtle tinted wash + crisp 2px border around hotspot */
            SDL_SetRenderDrawColor(renderer, border.r, border.g, border.b, (i == g_active_sel) ? 72 : 36);
            SDL_RenderFillRect(renderer, &r);
            SDL_SetRenderDrawColor(renderer, border.r, border.g, border.b, 245);
            SDL_RenderDrawRect(renderer, &r);
            SDL_Rect r2 = { r.x - 1, r.y - 1, r.w + 2, r.h + 2 };
            SDL_RenderDrawRect(renderer, &r2);

            int tw = 0, th = 0;
            TTF_SizeUTF8(font, lbl, &tw, &th);
            int bh = th + 4;
            int by = r.y - bh - 3;
            if (by < viewport->y + 4) by = r.y + r.h + 3;
            draw_badge(renderer, font, r.x, by, lbl, bg, border, fg, 0);
        }
    }

    /* 2. Optional spoiler-free progress pill in top-left corner while playing */
    if (g_mode == ROUTE_HINT_PROGRESS && font && game_playing && !tl_note_is_active()) {
        char buf[96];
        if (save.flags[0] >= 201) {
            const char *sc = (save.flags[810] == 1) ? "Scenario 2"
                           : (save.flags[700] > 3)  ? "Scenario 1"
                                                    : "Scenario 3";
            snprintf(buf, sizeof(buf), "Route: %s", sc);
        } else {
            int s1 = (int)save.flags[700] - (int)save.flags[708];
            int s2 = (int)save.flags[800] - (int)save.flags[808];
            if (s1 < 0) s1 = 0;
            if (s2 < 0) s2 = 0;
            snprintf(buf, sizeof(buf), "Route: S1 %d | S2 %d/7", s1, s2);
        }
        SDL_Color bg     = { 12,  13,  20, 215 };
        SDL_Color border = { 212, 175,  55, 220 };
        SDL_Color fg     = { 244, 232, 188, 255 };
        int margin = (viewport->w / 80 > 8) ? (viewport->w / 80) : 8;
        draw_badge(renderer, font, viewport->x + margin, viewport->y + margin, buf, bg, border, fg, 0);
    }
}
