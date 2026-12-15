/*
 * tl_note.c — Fansub-style top-of-screen Translator's Note HUD overlay.
 *
 * Loads <game_dir>/tl_notes.tsv with lines of the form:
 *     AASTART.AB\t0x00cd\tTL Note: ...
 * (Lines starting with '#' or blank lines are ignored. Script name may omit '.AB'.)
 *
 * Renders at native window resolution over the scaled 4:3 game viewport:
 *   - Semi-transparent dark box
 *   - Thin warm gold border
 *   - Crisp blended UTF-8 pale-gold text, word-wrapped and centered
 */

#include "tl_note.h"
#include "RES/resources.h"

#include <SDL2/SDL_ttf.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char     script[32];  /* Uppercase script stem without .AB */
    uint32_t offset;      /* Byte offset of the 0x00 TEXT instruction */
    char    *text;        /* UTF-8 note text */
} TLNoteEntry;

static TLNoteEntry *g_notes = NULL;
static int          g_notes_count = 0;
static int          g_notes_cap = 0;

static const char  *g_active_text = NULL;
static int          g_enabled = 1;

#define TL_NOTE_FONT_PT_MIN 13
#define TL_NOTE_FONT_PT_MAX 34

static TTF_Font    *g_note_fonts[TL_NOTE_FONT_PT_MAX + 1];
static char         g_note_font_path[512] = {0};

static void normalize_script_stem(const char *in, char *out, size_t out_sz) {
    size_t i = 0;
    while (in[i] && in[i] != '.' && i + 1 < out_sz) {
        out[i] = (char)toupper((unsigned char)in[i]);
        i++;
    }
    out[i] = '\0';
}

static void find_best_font_path(void) {
    static const char *candidates[] = {
        "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/truetype/ubuntu/Ubuntu-R.ttf",
        "/usr/share/fonts/truetype/freefont/FreeSans.ttf",
        NULL
    };
    for (int i = 0; candidates[i]; i++) {
        FILE *f = fopen(candidates[i], "rb");
        if (f) {
            fclose(f);
            snprintf(g_note_font_path, sizeof(g_note_font_path), "%s", candidates[i]);
            return;
        }
    }
    g_note_font_path[0] = '\0';
}

static TTF_Font *get_note_font(int pt_size) {
    if (pt_size < TL_NOTE_FONT_PT_MIN) pt_size = TL_NOTE_FONT_PT_MIN;
    if (pt_size > TL_NOTE_FONT_PT_MAX) pt_size = TL_NOTE_FONT_PT_MAX;
    if (g_note_fonts[pt_size]) return g_note_fonts[pt_size];

    TTF_Font *f = NULL;
    if (g_note_font_path[0]) {
        f = TTF_OpenFont(g_note_font_path, pt_size);
    }
    if (!f) {
        /* Fallback to compiled-in TTF resource */
        SDL_RWops *rw = SDL_RWFromConstMem((const void *)font_ttf, size_font_ttf);
        if (rw) f = TTF_OpenFontRW(rw, 1, pt_size);
    }
    g_note_fonts[pt_size] = f;
    return f;
}

static void add_note(const char *script, uint32_t offset, const char *text) {
    if (g_notes_count >= g_notes_cap) {
        int new_cap = g_notes_cap ? g_notes_cap * 2 : 64;
        TLNoteEntry *n = (TLNoteEntry *)realloc(g_notes, (size_t)new_cap * sizeof(TLNoteEntry));
        if (!n) return;
        g_notes = n;
        g_notes_cap = new_cap;
    }
    TLNoteEntry *e = &g_notes[g_notes_count++];
    normalize_script_stem(script, e->script, sizeof(e->script));
    e->offset = offset;
    e->text = strdup(text);
}

void tl_note_init(const char *game_dir) {
    tl_note_shutdown();
    find_best_font_path();

    char path[1024];
    snprintf(path, sizeof(path), "%s/tl_notes.tsv", game_dir ? game_dir : ".");
    FILE *f = fopen(path, "r");
    if (!f) {
        printf("TL_NOTE: no '%s' found (overlay idle)\n", path);
        return;
    }

    char line[2048];
    while (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) {
            line[--len] = '\0';
        }
        if (len == 0 || line[0] == '#') continue;

        char *t1 = strchr(line, '\t');
        if (!t1) continue;
        *t1 = '\0';
        char *t2 = strchr(t1 + 1, '\t');
        if (!t2) continue;
        *t2 = '\0';

        const char *script_col = line;
        const char *off_col = t1 + 1;
        const char *note_col = t2 + 1;
        if (!*note_col) continue;

        uint32_t off = (uint32_t)strtoul(off_col, NULL, 0);
        add_note(script_col, off, note_col);
    }
    fclose(f);
    printf("TL_NOTE: loaded %d notes from '%s'\n", g_notes_count, path);
}

void tl_note_shutdown(void) {
    for (int i = 0; i < g_notes_count; i++) {
        free(g_notes[i].text);
    }
    free(g_notes);
    g_notes = NULL;
    g_notes_count = 0;
    g_notes_cap = 0;
    g_active_text = NULL;
    for (int i = 0; i <= TL_NOTE_FONT_PT_MAX; i++) {
        if (g_note_fonts[i]) {
            TTF_CloseFont(g_note_fonts[i]);
            g_note_fonts[i] = NULL;
        }
    }
}

void tl_note_set(const char *script_name, uint32_t offset) {
    g_active_text = NULL;
    if (!script_name || !*script_name) return;

    char stem[32];
    normalize_script_stem(script_name, stem, sizeof(stem));
    for (int i = 0; i < g_notes_count; i++) {
        if (g_notes[i].offset == offset && strcmp(g_notes[i].script, stem) == 0) {
            g_active_text = g_notes[i].text;
            return;
        }
    }
}

void tl_note_clear(void) {
    g_active_text = NULL;
}

void tl_note_toggle(void) {
    g_enabled = !g_enabled;
    printf("TL_NOTE: %s\n", g_enabled ? "ON" : "OFF");
}

int tl_note_is_enabled(void) {
    return g_enabled;
}

int tl_note_is_active(void) {
    return g_enabled && g_active_text != NULL;
}

const char *tl_note_get_active_text(void) {
    return g_active_text;
}

TTF_Font *tl_note_get_cjk_font(int pt_size) {
    return get_note_font(pt_size);
}

/* Word-wrap UTF-8 text into lines fitting within max_w pixels */
static int wrap_lines(TTF_Font *font, const char *text, int max_w, char lines[][512], int max_lines) {
    int count = 0;
    const char *p = text;

    while (*p && count < max_lines) {
        /* Handle explicit '\n' or "\\n" line breaks */
        char cur[512] = {0};
        int cur_len = 0;

        while (*p) {
            if (*p == '\n') { p++; break; }
            if (p[0] == '\\' && p[1] == 'n') { p += 2; break; }

            /* Extract next word (plus leading space if cur non-empty) */
            while (*p == ' ') p++;
            if (!*p || *p == '\n' || (p[0] == '\\' && p[1] == 'n')) continue;

            const char *wstart = p;
            while (*p && *p != ' ' && *p != '\n' && !(p[0] == '\\' && p[1] == 'n')) p++;
            int wlen = (int)(p - wstart);
            if (wlen <= 0) continue;

            char trial[512];
            int need_space = (cur_len > 0);
            if (cur_len + need_space + wlen >= (int)sizeof(trial) - 1) {
                /* Line buffer full -> flush current line and retry word */
                p = wstart;
                break;
            }
            if (need_space) {
                memcpy(trial, cur, (size_t)cur_len);
                trial[cur_len] = ' ';
                memcpy(trial + cur_len + 1, wstart, (size_t)wlen);
                trial[cur_len + 1 + wlen] = '\0';
            } else {
                memcpy(trial, wstart, (size_t)wlen);
                trial[wlen] = '\0';
            }

            int tw = 0, th = 0;
            TTF_SizeUTF8(font, trial, &tw, &th);
            if (tw > max_w && cur_len > 0) {
                /* Exceeds width -> put word back for next line */
                p = wstart;
                break;
            }
            strcpy(cur, trial);
            cur_len = (int)strlen(cur);
        }

        if (cur_len > 0) {
            strcpy(lines[count++], cur);
        }
    }
    return count;
}

void tl_note_render(SDL_Renderer *renderer, const SDL_Rect *viewport) {
    if (!renderer || !viewport || !g_enabled || !g_active_text) return;

    int pt = viewport->h / 40;
    TTF_Font *font = get_note_font(pt);
    if (!font) return;

    int pad_x = (viewport->w / 48) > 14 ? (viewport->w / 48) : 14;
    int pad_y = (viewport->h / 80) > 8 ? (viewport->h / 80) : 8;
    int margin_top = (viewport->h / 55) > 10 ? (viewport->h / 55) : 10;
    int max_box_w = (viewport->w * 88) / 100;
    int max_text_w = max_box_w - pad_x * 2;
    if (max_text_w < 120) return;

    char lines[6][512];
    int nlines = wrap_lines(font, g_active_text, max_text_w, lines, 6);
    if (nlines <= 0) return;

    int line_h = TTF_FontLineSkip(font);
    int widest = 0;
    for (int i = 0; i < nlines; i++) {
        int tw = 0, th = 0;
        TTF_SizeUTF8(font, lines[i], &tw, &th);
        if (tw > widest) widest = tw;
    }

    int box_w = widest + pad_x * 2;
    int min_w = (viewport->w * 60) / 100;
    if (box_w < min_w) box_w = min_w;
    if (box_w > max_box_w) box_w = max_box_w;

    int box_h = nlines * line_h + pad_y * 2;
    SDL_Rect box = {
        viewport->x + (viewport->w - box_w) / 2,
        viewport->y + margin_top,
        box_w,
        box_h
    };

    /* Translucent dark charcoal background */
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(renderer, 12, 13, 20, 224);
    SDL_RenderFillRect(renderer, &box);

    /* Crisp thin gold border (1px, or 2px on tall windows) */
    SDL_SetRenderDrawColor(renderer, 212, 175, 55, 235);
    SDL_RenderDrawRect(renderer, &box);
    if (viewport->h >= 900) {
        SDL_Rect inner = { box.x + 1, box.y + 1, box.w - 2, box.h - 2 };
        SDL_SetRenderDrawColor(renderer, 212, 175, 55, 110);
        SDL_RenderDrawRect(renderer, &inner);
    }

    /* Render centered pale-gold blended UTF-8 text lines */
    SDL_Color gold = { 246, 227, 158, 255 };
    for (int i = 0; i < nlines; i++) {
        SDL_Surface *ts = TTF_RenderUTF8_Blended(font, lines[i], gold);
        if (!ts) continue;
        SDL_Texture *tt = SDL_CreateTextureFromSurface(renderer, ts);
        if (tt) {
            SDL_Rect dst = {
                box.x + (box.w - ts->w) / 2,
                box.y + pad_y + i * line_h,
                ts->w,
                ts->h
            };
            SDL_RenderCopy(renderer, tt, NULL, &dst);
            SDL_DestroyTexture(tt);
        }
        SDL_FreeSurface(ts);
    }
}
