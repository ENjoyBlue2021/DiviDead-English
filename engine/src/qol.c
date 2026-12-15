/*
 * qol.c — Quality-of-Life Engine Module for Divi-Dead (Linux SDL2).
 *
 * Provides:
 *   1. Crash-safe persistent Read-Text Tracker (<game_dir>/.dividead/read_history.tsv)
 *      with atomic writes and automatic 10-second background flushing.
 *   2. Skip Mode: "Read Only" (default: skips already-read lines and stops on unread text)
 *      or "All Text", activated by holding Ctrl or toggling Tab.
 *   3. Persistent QoL settings (<game_dir>/.dividead/qol.cfg).
 *   4. Native-DPI F1 Options Overlay (mouse + keyboard) matching the TL Note HUD theme.
 */

#include "qol.h"
#include "route_guide.h"
#include "tl_note.h"
#include "linux_render.h"
#include "main.h"
#include "RES/resources.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* -------------------------------------------------------------------------- */
/* Paths & Config                                                             */
/* -------------------------------------------------------------------------- */

static char g_save_dir[512]     = {0};
static char g_cfg_path[576]     = {0};
static char g_read_path[576]    = {0};
static char g_read_tmp[592]     = {0};
static char g_choice_path[576]  = {0};
static char g_choice_tmp[592]   = {0};

static QolSkipMode g_skip_mode   = QOL_SKIP_READ_ONLY;
static int         g_skip_held   = 0;
static int         g_skip_lock   = 0;
static int         g_skipping_now = 0;

/* -------------------------------------------------------------------------- */
/* Read History Hash Set (open addressing, FNV-1a)                            */
/* -------------------------------------------------------------------------- */

typedef struct {
    char     script[20]; /* Uppercase stem without .AB; script[0] == '\0' means empty slot */
    uint32_t offset;
    uint64_t hash;
} ReadSlot;

static ReadSlot *g_read_table    = NULL;
static int       g_read_cap      = 0;
static int       g_read_count    = 0;
static int       g_read_dirty    = 0;
static uint32_t  g_last_save_ms  = 0;

static void upper_stem(const char *in, char *out, size_t sz) {
    size_t i = 0;
    if (!in) { out[0] = '\0'; return; }
    while (in[i] && in[i] != '.' && i + 1 < sz) {
        out[i] = (char)toupper((unsigned char)in[i]);
        i++;
    }
    out[i] = '\0';
}

static uint64_t hash_key(const char *stem, uint32_t offset) {
    uint64_t h = 1469598103934665603ULL;
    for (const unsigned char *p = (const unsigned char *)stem; *p; p++) {
        h ^= (uint64_t)(*p);
        h *= 1099511628211ULL;
    }
    h ^= 0xFFULL;
    h *= 1099511628211ULL;
    h ^= (uint64_t)offset;
    h *= 1099511628211ULL;
    return h ? h : 1ULL;
}

static void read_table_rehash(int new_cap) {
    ReadSlot *nt = (ReadSlot *)calloc((size_t)new_cap, sizeof(ReadSlot));
    if (!nt) return;
    int mask = new_cap - 1;
    for (int i = 0; i < g_read_cap; i++) {
        if (g_read_table[i].script[0] == '\0') continue;
        int idx = (int)(g_read_table[i].hash & (uint64_t)mask);
        while (nt[idx].script[0] != '\0') idx = (idx + 1) & mask;
        nt[idx] = g_read_table[i];
    }
    free(g_read_table);
    g_read_table = nt;
    g_read_cap = new_cap;
}

static int read_table_insert(const char *stem, uint32_t offset) {
    if (!stem || !stem[0]) return 0;
    if (g_read_cap == 0) {
        read_table_rehash(2048);
    } else if ((g_read_count + 1) * 10 >= g_read_cap * 6) {
        read_table_rehash(g_read_cap * 2);
    }
    if (!g_read_table) return 0;

    uint64_t h = hash_key(stem, offset);
    int mask = g_read_cap - 1;
    int idx = (int)(h & (uint64_t)mask);
    while (g_read_table[idx].script[0] != '\0') {
        if (g_read_table[idx].hash == h &&
            g_read_table[idx].offset == offset &&
            strcmp(g_read_table[idx].script, stem) == 0) {
            return 0; /* Already present */
        }
        idx = (idx + 1) & mask;
    }
    snprintf(g_read_table[idx].script, sizeof(g_read_table[idx].script), "%s", stem);
    g_read_table[idx].offset = offset;
    g_read_table[idx].hash = h;
    g_read_count++;
    return 1;
}

int qol_is_line_read(const char *script_name, uint32_t offset) {
    if (!g_read_table || g_read_cap == 0 || !script_name || !script_name[0]) return 0;
    char stem[20];
    upper_stem(script_name, stem, sizeof(stem));
    uint64_t h = hash_key(stem, offset);
    int mask = g_read_cap - 1;
    int idx = (int)(h & (uint64_t)mask);
    while (g_read_table[idx].script[0] != '\0') {
        if (g_read_table[idx].hash == h &&
            g_read_table[idx].offset == offset &&
            strcmp(g_read_table[idx].script, stem) == 0) {
            return 1;
        }
        idx = (idx + 1) & mask;
    }
    return 0;
}

void qol_mark_line_read(const char *script_name, uint32_t offset) {
    if (!script_name || !script_name[0]) return;
    char stem[20];
    upper_stem(script_name, stem, sizeof(stem));
    if (read_table_insert(stem, offset)) {
        g_read_dirty = 1;
    }
}

int qol_read_line_count(void) {
    return g_read_count;
}

static void ensure_save_dir(void) {
    if (g_save_dir[0]) {
        mkdir(g_save_dir, 0755);
    }
}

void qol_save_read_history(int force) {
    if (!g_read_path[0]) return;
    if (!force && !g_read_dirty) return;
    ensure_save_dir();

    FILE *f = fopen(g_read_tmp, "wb");
    if (!f) {
        fprintf(stderr, "QOL: failed to write '%s'\n", g_read_tmp);
        return;
    }
    fprintf(f, "# Divi-Dead read line history (SCRIPT\\tOFFSET)\n");
    for (int i = 0; i < g_read_cap; i++) {
        if (g_read_table[i].script[0] != '\0') {
            fprintf(f, "%s\t0x%x\n", g_read_table[i].script, g_read_table[i].offset);
        }
    }
    fflush(f);
    fclose(f);
    if (rename(g_read_tmp, g_read_path) == 0) {
        g_read_dirty = 0;
        g_last_save_ms = SDL_GetTicks();
    }
}

static void load_read_history(void) {
    if (!g_read_path[0]) return;
    FILE *f = fopen(g_read_path, "rb");
    if (!f) return;

    char line[256];
    while (fgets(line, sizeof(line), f)) {
        if (line[0] == '#' || line[0] == '\n' || line[0] == '\r') continue;
        char *tab = strchr(line, '\t');
        if (!tab) continue;
        *tab = '\0';
        char stem[20];
        upper_stem(line, stem, sizeof(stem));
        uint32_t off = (uint32_t)strtoul(tab + 1, NULL, 0);
        read_table_insert(stem, off);
    }
    fclose(f);
    g_read_dirty = 0;
    g_last_save_ms = SDL_GetTicks();
    printf("QOL: loaded %d read lines from '%s'\n", g_read_count, g_read_path);
}

/* -------------------------------------------------------------------------- */
/* Persistent Choice History (open addressing, FNV-1a)                        */
/* -------------------------------------------------------------------------- */

typedef struct {
    char     script[20];
    int      menu_ord;
    char     text[80];
    uint64_t hash;
} ChoiceSlot;

static ChoiceSlot *g_choice_table = NULL;
static int         g_choice_cap   = 0;
static int         g_choice_count = 0;

static void normalize_choice_text(const char *in, char *out, size_t sz) {
    if (!out || sz == 0) return;
    if (!in) { out[0] = '\0'; return; }
    while (*in == ' ' || *in == '\t') in++;
    size_t n = 0;
    while (*in && n + 1 < sz) {
        char c = *in++;
        if (c == '\t' || c == '\r' || c == '\n') c = ' ';
        out[n++] = c;
    }
    while (n > 0 && out[n - 1] == ' ') n--;
    out[n] = '\0';
}

static uint64_t hash_choice_key(const char *stem, int menu_ord, const char *norm_text) {
    uint64_t h = 1469598103934665603ULL;
    for (const unsigned char *p = (const unsigned char *)stem; *p; p++) {
        h ^= (uint64_t)(*p);
        h *= 1099511628211ULL;
    }
    h ^= 0xFEULL;
    h *= 1099511628211ULL;
    h ^= (uint64_t)(uint32_t)menu_ord;
    h *= 1099511628211ULL;
    h ^= 0xFDULL;
    h *= 1099511628211ULL;
    for (const unsigned char *p = (const unsigned char *)norm_text; *p; p++) {
        h ^= (uint64_t)(*p);
        h *= 1099511628211ULL;
    }
    return h ? h : 1ULL;
}

static void choice_table_rehash(int new_cap) {
    ChoiceSlot *nt = (ChoiceSlot *)calloc((size_t)new_cap, sizeof(ChoiceSlot));
    if (!nt) return;
    int mask = new_cap - 1;
    for (int i = 0; i < g_choice_cap; i++) {
        if (g_choice_table[i].script[0] == '\0') continue;
        int idx = (int)(g_choice_table[i].hash & (uint64_t)mask);
        while (nt[idx].script[0] != '\0') idx = (idx + 1) & mask;
        nt[idx] = g_choice_table[i];
    }
    free(g_choice_table);
    g_choice_table = nt;
    g_choice_cap = new_cap;
}

static int choice_table_insert(const char *stem, int menu_ord, const char *norm_text) {
    if (!stem || !stem[0] || !norm_text || !norm_text[0]) return 0;
    if (g_choice_cap == 0) {
        choice_table_rehash(256);
    } else if ((g_choice_count + 1) * 10 >= g_choice_cap * 6) {
        choice_table_rehash(g_choice_cap * 2);
    }
    if (!g_choice_table) return 0;

    uint64_t h = hash_choice_key(stem, menu_ord, norm_text);
    int mask = g_choice_cap - 1;
    int idx = (int)(h & (uint64_t)mask);
    while (g_choice_table[idx].script[0] != '\0') {
        if (g_choice_table[idx].hash == h &&
            g_choice_table[idx].menu_ord == menu_ord &&
            strcmp(g_choice_table[idx].script, stem) == 0 &&
            strcmp(g_choice_table[idx].text, norm_text) == 0) {
            return 0;
        }
        idx = (idx + 1) & mask;
    }
    snprintf(g_choice_table[idx].script, sizeof(g_choice_table[idx].script), "%s", stem);
    g_choice_table[idx].menu_ord = menu_ord;
    snprintf(g_choice_table[idx].text, sizeof(g_choice_table[idx].text), "%s", norm_text);
    g_choice_table[idx].hash = h;
    g_choice_count++;
    return 1;
}

static void save_choice_history(void) {
    if (!g_choice_path[0]) return;
    ensure_save_dir();
    FILE *f = fopen(g_choice_tmp, "wb");
    if (!f) return;
    fprintf(f, "# Divi-Dead picked choices history (SCRIPT\\tMENU_ORD\\tOPTION_TEXT)\n");
    for (int i = 0; i < g_choice_cap; i++) {
        if (g_choice_table[i].script[0] != '\0') {
            fprintf(f, "%s\t%d\t%s\n",
                    g_choice_table[i].script,
                    g_choice_table[i].menu_ord,
                    g_choice_table[i].text);
        }
    }
    fflush(f);
    fclose(f);
    rename(g_choice_tmp, g_choice_path);
}

static void load_choice_history(void) {
    if (!g_choice_path[0]) return;
    FILE *f = fopen(g_choice_path, "rb");
    if (!f) return;

    char line[256];
    while (fgets(line, sizeof(line), f)) {
        if (line[0] == '#' || line[0] == '\n' || line[0] == '\r') continue;
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        char *t1 = strchr(line, '\t');
        if (!t1) continue;
        *t1 = '\0';
        char *t2 = strchr(t1 + 1, '\t');
        if (!t2) continue;
        *t2 = '\0';

        char stem[20];
        char norm[80];
        upper_stem(line, stem, sizeof(stem));
        int ord = atoi(t1 + 1);
        normalize_choice_text(t2 + 1, norm, sizeof(norm));
        choice_table_insert(stem, ord, norm);
    }
    fclose(f);
    printf("QOL: loaded %d picked choices from '%s'\n", g_choice_count, g_choice_path);
}

int qol_is_choice_picked(const char *script_name, int menu_ord, const char *opt_text) {
    if (!g_choice_table || g_choice_cap == 0 || !script_name || !opt_text) return 0;
    char stem[20];
    char norm[80];
    upper_stem(script_name, stem, sizeof(stem));
    normalize_choice_text(opt_text, norm, sizeof(norm));
    if (!stem[0] || !norm[0]) return 0;

    uint64_t h = hash_choice_key(stem, menu_ord, norm);
    int mask = g_choice_cap - 1;
    int idx = (int)(h & (uint64_t)mask);
    while (g_choice_table[idx].script[0] != '\0') {
        if (g_choice_table[idx].hash == h &&
            g_choice_table[idx].menu_ord == menu_ord &&
            strcmp(g_choice_table[idx].script, stem) == 0 &&
            strcmp(g_choice_table[idx].text, norm) == 0) {
            return 1;
        }
        idx = (idx + 1) & mask;
    }
    return 0;
}

void qol_mark_choice_picked(const char *script_name, int menu_ord, const char *opt_text) {
    if (!script_name || !opt_text) return;
    char stem[20];
    char norm[80];
    upper_stem(script_name, stem, sizeof(stem));
    normalize_choice_text(opt_text, norm, sizeof(norm));
    if (choice_table_insert(stem, menu_ord, norm)) {
        save_choice_history();
    }
}

int qol_choice_count(void) {
    return g_choice_count;
}

/* -------------------------------------------------------------------------- */
/* Persistent QoL Config                                                      */
/* -------------------------------------------------------------------------- */

void qol_save_config(void) {
    if (!g_cfg_path[0]) return;
    ensure_save_dir();
    FILE *f = fopen(g_cfg_path, "wb");
    if (!f) return;
    fprintf(f, "skip_mode=%s\n", g_skip_mode == QOL_SKIP_ALL ? "all" : "read");
    const char *rh = "off";
    if (route_guide_get_mode() == ROUTE_HINT_MARKERS) rh = "markers";
    else if (route_guide_get_mode() == ROUTE_HINT_PROGRESS) rh = "progress";
    fprintf(f, "route_hints=%s\n", rh);
    fprintf(f, "tl_notes=%d\n", tl_note_is_enabled() ? 1 : 0);
    fprintf(f, "linear_filter=%d\n", linux_render_is_linear() ? 1 : 0);
    fprintf(f, "voice=%d\n", audio_voice_enabled ? 1 : 0);
    fprintf(f, "music=%d\n", audio_music_enabled ? 1 : 0);
    fclose(f);
}

static void load_config(void) {
    if (!g_cfg_path[0]) return;
    FILE *f = fopen(g_cfg_path, "rb");
    if (!f) return;

    char line[256];
    while (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        const char *k = line;
        const char *v = eq + 1;

        if (strcmp(k, "skip_mode") == 0) {
            g_skip_mode = (strcmp(v, "all") == 0) ? QOL_SKIP_ALL : QOL_SKIP_READ_ONLY;
        } else if (strcmp(k, "route_hints") == 0) {
            if (strcmp(v, "off") == 0) route_guide_set_mode(ROUTE_HINT_OFF);
            else if (strcmp(v, "progress") == 0) route_guide_set_mode(ROUTE_HINT_PROGRESS);
            else route_guide_set_mode(ROUTE_HINT_MARKERS);
        } else if (strcmp(k, "tl_notes") == 0) {
            int want = atoi(v) ? 1 : 0;
            if (tl_note_is_enabled() != want) tl_note_toggle();
        } else if (strcmp(k, "linear_filter") == 0) {
            linux_render_set_linear(atoi(v) ? 1 : 0);
        } else if (strcmp(k, "voice") == 0) {
            audio_voice_enabled = atoi(v) ? 1 : 0;
        } else if (strcmp(k, "music") == 0) {
            audio_music_enabled = atoi(v) ? 1 : 0;
        }
    }
    fclose(f);
    printf("QOL: loaded config from '%s' (skip=%s, route_hints=%s)\n",
           g_cfg_path,
           g_skip_mode == QOL_SKIP_ALL ? "all" : "read",
           route_guide_mode_name(route_guide_get_mode()));
}

/* -------------------------------------------------------------------------- */
/* Shared Font Cache (size-indexed, never evicted during runtime)             */
/* -------------------------------------------------------------------------- */

#define QOL_FONT_PT_MIN 11
#define QOL_FONT_PT_MAX 36

static TTF_Font *g_fonts[QOL_FONT_PT_MAX + 1];
static char      g_font_path[512] = {0};

static void find_font_path(void) {
    /* QoL HUD / F1 menu / route badges are pure ASCII/English; prefer fast ~500KB Latin TTF
     * over the 19MB CJK collection so opening the F1 menu has zero first-frame hitch. */
    static const char *candidates[] = {
        "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/truetype/ubuntu/Ubuntu-R.ttf",
        "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
        NULL
    };
    for (int i = 0; candidates[i]; i++) {
        FILE *f = fopen(candidates[i], "rb");
        if (f) {
            fclose(f);
            snprintf(g_font_path, sizeof(g_font_path), "%s", candidates[i]);
            return;
        }
    }
    g_font_path[0] = '\0';
}

TTF_Font *qol_get_font(int pt_size) {
    if (pt_size < QOL_FONT_PT_MIN) pt_size = QOL_FONT_PT_MIN;
    if (pt_size > QOL_FONT_PT_MAX) pt_size = QOL_FONT_PT_MAX;
    if (g_fonts[pt_size]) {
        return g_fonts[pt_size];
    }
    TTF_Font *f = NULL;
    if (g_font_path[0]) {
        f = TTF_OpenFont(g_font_path, pt_size);
    }
    if (!f) {
        SDL_RWops *rw = SDL_RWFromConstMem((const void *)font_ttf, size_font_ttf);
        if (rw) f = TTF_OpenFontRW(rw, 1, pt_size);
    }
    if (!f) return NULL;

    g_fonts[pt_size] = f;
    return f;
}

static void close_fonts(void) {
    for (int i = 0; i <= QOL_FONT_PT_MAX; i++) {
        if (g_fonts[i]) {
            TTF_CloseFont(g_fonts[i]);
            g_fonts[i] = NULL;
        }
    }
}

/* -------------------------------------------------------------------------- */
/* Toast Notifications                                                        */
/* -------------------------------------------------------------------------- */

static char     g_toast_text[160] = {0};
static uint32_t g_toast_until_ms  = 0;

void qol_toast(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_toast_text, sizeof(g_toast_text), fmt, ap);
    va_end(ap);
    g_toast_until_ms = SDL_GetTicks() + 2200;
}

/* -------------------------------------------------------------------------- */
/* Skip Controls                                                              */
/* -------------------------------------------------------------------------- */

void qol_set_skip_mode(QolSkipMode mode) {
    g_skip_mode = (mode == QOL_SKIP_ALL) ? QOL_SKIP_ALL : QOL_SKIP_READ_ONLY;
    qol_save_config();
}

QolSkipMode qol_get_skip_mode(void) {
    return g_skip_mode;
}

void qol_set_skip_held(int held) {
    g_skip_held = held ? 1 : 0;
}

void qol_toggle_skip_lock(void) {
    g_skip_lock = !g_skip_lock;
    if (g_skip_lock) {
        qol_toast("Auto-Skip ON (%s)", g_skip_mode == QOL_SKIP_ALL ? "All Text" : "Read Only");
    } else {
        qol_toast("Auto-Skip OFF");
    }
}

void qol_stop_skip_lock(void) {
    g_skip_lock = 0;
    g_skipping_now = 0;
}

int qol_is_skip_active(void) {
    return g_skip_held || g_skip_lock;
}

int qol_should_skip_line(const char *script_name, uint32_t offset) {
    if (!qol_is_skip_active()) {
        g_skipping_now = 0;
        return 0;
    }
    if (g_skip_mode == QOL_SKIP_ALL) {
        g_skipping_now = 1;
        return 1;
    }
    if (qol_is_line_read(script_name, offset)) {
        g_skipping_now = 1;
        return 1;
    }
    /* Unread line encountered in Read Only mode -> stop skip lock cleanly */
    if (g_skip_lock) {
        g_skip_lock = 0;
        qol_toast("Unread text reached (Skip paused)");
    }
    g_skipping_now = 0;
    return 0;
}

void qol_set_skipping_now(int skipping) {
    g_skipping_now = skipping ? 1 : 0;
}

int qol_is_skipping_now(void) {
    return g_skipping_now && qol_is_skip_active();
}

/* -------------------------------------------------------------------------- */
/* Lifecycle & Periodic 10s Tick                                              */
/* -------------------------------------------------------------------------- */

void qol_init(const char *game_dir) {
    find_font_path();
    const char *base = (game_dir && *game_dir) ? game_dir : ".";
    snprintf(g_save_dir,    sizeof(g_save_dir),    "%s/%s", base, SAVE_DIRECTORY_NAME);
    snprintf(g_cfg_path,    sizeof(g_cfg_path),    "%s/qol.cfg", g_save_dir);
    snprintf(g_read_path,   sizeof(g_read_path),   "%s/read_history.tsv", g_save_dir);
    snprintf(g_read_tmp,    sizeof(g_read_tmp),    "%s/read_history.tsv.tmp", g_save_dir);
    snprintf(g_choice_path, sizeof(g_choice_path), "%s/choice_history.tsv", g_save_dir);
    snprintf(g_choice_tmp,  sizeof(g_choice_tmp),  "%s/choice_history.tsv.tmp", g_save_dir);

    g_last_save_ms = SDL_GetTicks();
    load_config();
    load_read_history();
    load_choice_history();
}

void qol_shutdown(void) {
    qol_save_read_history(0);
    save_choice_history();
    qol_save_config();
    free(g_read_table);
    g_read_table = NULL;
    g_read_cap = 0;
    g_read_count = 0;
    free(g_choice_table);
    g_choice_table = NULL;
    g_choice_cap = 0;
    g_choice_count = 0;
    close_fonts();
}

int qol_tick(void) {
    int need_redraw = 0;
    uint32_t now = SDL_GetTicks();
    if (g_read_dirty) {
        if (now - g_last_save_ms >= 10000) {
            qol_save_read_history(0);
        }
    }
    if (g_toast_text[0] && now >= g_toast_until_ms) {
        g_toast_text[0] = '\0';
        need_redraw = 1;
    }
    return need_redraw;
}

/* -------------------------------------------------------------------------- */
/* Modal F1 QoL Options Overlay                                               */
/* -------------------------------------------------------------------------- */

#define QOL_MENU_ROWS 9

static int      g_menu_open = 0;
static int      g_menu_sel  = 0;
static SDL_Rect g_menu_box  = {0, 0, 0, 0};
static SDL_Rect g_menu_row_rects[QOL_MENU_ROWS];

int qol_menu_is_open(void) {
    return g_menu_open;
}

void qol_menu_open(void) {
    g_menu_open = 1;
    g_skip_lock = 0;
    g_skip_held = 0;
    g_skipping_now = 0;
}

void qol_menu_close(void) {
    g_menu_open = 0;
    qol_save_config();
}

void qol_menu_toggle(void) {
    if (g_menu_open) qol_menu_close();
    else qol_menu_open();
}

static void menu_activate_row(int row, int dir) {
    switch (row) {
        case 0: /* Skip Mode */
            g_skip_mode = (g_skip_mode == QOL_SKIP_READ_ONLY) ? QOL_SKIP_ALL : QOL_SKIP_READ_ONLY;
            qol_save_config();
            break;
        case 1: { /* Route Hints */
            int m = (int)route_guide_get_mode();
            m = (m + (dir < 0 ? 2 : 1)) % 3;
            route_guide_set_mode((RouteHintMode)m);
            qol_save_config();
            break;
        }
        case 2: /* Translator Notes */
            tl_note_toggle();
            qol_save_config();
            break;
        case 3: /* Scaling Filter */
            linux_render_toggle_filter();
            qol_save_config();
            break;
        case 4: /* Voice */
            audio_voice_enabled = !audio_voice_enabled;
            qol_save_config();
            break;
        case 5: /* Music */
            audio_music_enabled = !audio_music_enabled;
            if (audio_music_enabled) GAME_MUSIC_PLAY(NULL);
            else GAME_MUSIC_STOP();
            qol_save_config();
            break;
        case 6: /* Fullscreen */
            linux_render_toggle_fullscreen();
            break;
        case 7: /* Save Read History Now */
            qol_save_read_history(1);
            qol_toast("Saved %d read lines", g_read_count);
            break;
        case 8: /* Close */
            qol_menu_close();
            break;
        default:
            break;
    }
}

static int menu_row_at(int wx, int wy) {
    int ox = wx, oy = wy;
    linux_render_window_to_output(wx, wy, &ox, &oy);
    for (int i = 0; i < QOL_MENU_ROWS; i++) {
        SDL_Rect r = g_menu_row_rects[i];
        if (r.w > 0 && r.h > 0 &&
            ox >= r.x && ox < r.x + r.w &&
            oy >= r.y && oy < r.y + r.h) {
            return i;
        }
    }
    return -1;
}

int qol_menu_handle_event(const SDL_Event *ev, int *needs_redraw) {
    if (needs_redraw) *needs_redraw = 0;
    if (!g_menu_open || !ev) return 0;

    switch (ev->type) {
        case SDL_KEYDOWN: {
            SDL_Keycode sym = ev->key.keysym.sym;
            if (sym == SDLK_F1 || sym == SDLK_ESCAPE) {
                if (!ev->key.repeat) {
                    qol_menu_close();
                    if (needs_redraw) *needs_redraw = 1;
                }
                return 1;
            }
            if (sym == SDLK_UP || sym == SDLK_w) {
                g_menu_sel = (g_menu_sel + QOL_MENU_ROWS - 1) % QOL_MENU_ROWS;
                if (needs_redraw) *needs_redraw = 1;
                return 1;
            }
            if (sym == SDLK_DOWN || sym == SDLK_s) {
                g_menu_sel = (g_menu_sel + 1) % QOL_MENU_ROWS;
                if (needs_redraw) *needs_redraw = 1;
                return 1;
            }
            if (sym == SDLK_LEFT || sym == SDLK_a) {
                menu_activate_row(g_menu_sel, -1);
                if (needs_redraw) *needs_redraw = 1;
                return 1;
            }
            if (sym == SDLK_RIGHT || sym == SDLK_d || sym == SDLK_RETURN || sym == SDLK_SPACE || sym == SDLK_z) {
                if (!ev->key.repeat || sym == SDLK_RIGHT || sym == SDLK_d) {
                    menu_activate_row(g_menu_sel, +1);
                    if (needs_redraw) *needs_redraw = 1;
                }
                return 1;
            }
            return 1;
        }
        case SDL_KEYUP:
            return 1;
        case SDL_MOUSEMOTION: {
            int r = menu_row_at(ev->motion.x, ev->motion.y);
            if (r >= 0 && r != g_menu_sel) {
                g_menu_sel = r;
                if (needs_redraw) *needs_redraw = 1;
            }
            return 1;
        }
        case SDL_MOUSEBUTTONUP: {
            if (ev->button.button == SDL_BUTTON_RIGHT) {
                qol_menu_close();
                if (needs_redraw) *needs_redraw = 1;
                return 1;
            }
            if (ev->button.button == SDL_BUTTON_LEFT) {
                int r = menu_row_at(ev->button.x, ev->button.y);
                if (r >= 0) {
                    g_menu_sel = r;
                    menu_activate_row(r, +1);
                    if (needs_redraw) *needs_redraw = 1;
                } else {
                    /* Click outside modal closes it */
                    int ox = ev->button.x, oy = ev->button.y;
                    linux_render_window_to_output(ev->button.x, ev->button.y, &ox, &oy);
                    SDL_Rect b = g_menu_box;
                    if (ox < b.x || ox >= b.x + b.w ||
                        oy < b.y || oy >= b.y + b.h) {
                        qol_menu_close();
                        if (needs_redraw) *needs_redraw = 1;
                    }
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
/* Rendering Helpers                                                          */
/* -------------------------------------------------------------------------- */

static void draw_text_line(SDL_Renderer *ren, TTF_Font *font, const char *text,
                           int x, int y, SDL_Color color, int align) {
    /* align: 0 = left, 1 = center, 2 = right */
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

static void draw_pill_topright(SDL_Renderer *ren, TTF_Font *font, const SDL_Rect *vp,
                               int y_offset, const char *text,
                               SDL_Color bg, SDL_Color border, SDL_Color fg, int *out_h) {
    if (!font || !text || !text[0]) return;
    SDL_Surface *surf = TTF_RenderUTF8_Blended(font, text, fg);
    if (!surf) return;
    SDL_Texture *tex = SDL_CreateTextureFromSurface(ren, surf);
    if (!tex) { SDL_FreeSurface(surf); return; }

    int pad_x = 10, pad_y = 4;
    int margin = (vp->w / 80 > 8) ? (vp->w / 80) : 8;
    int bw = surf->w + pad_x * 2;
    int bh = surf->h + pad_y * 2;
    SDL_Rect box = { vp->x + vp->w - margin - bw, vp->y + y_offset, bw, bh };

    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(ren, bg.r, bg.g, bg.b, bg.a);
    SDL_RenderFillRect(ren, &box);
    SDL_SetRenderDrawColor(ren, border.r, border.g, border.b, border.a);
    SDL_RenderDrawRect(ren, &box);

    SDL_Rect dst = { box.x + pad_x, box.y + pad_y, surf->w, surf->h };
    SDL_RenderCopy(ren, tex, NULL, &dst);
    SDL_DestroyTexture(tex);
    SDL_FreeSurface(surf);
    if (out_h) *out_h = bh;
}

static const char *row_description(int row) {
    switch (row) {
        case 0: return (g_skip_mode == QOL_SKIP_READ_ONLY)
                     ? "Hold Ctrl or press Tab to skip already-read lines and stop on new text."
                     : "Hold Ctrl or press Tab to skip all dialogue (including unread lines).";
        case 1: return "Spoiler-free S1 / S2 / End markers on branching choices and map locations.";
        case 2: return "Show fansub-style Translator's Notes at the top of the screen (Hotkey: T).";
        case 3: return "Smooth (Linear) softens pixels; Crisp (Nearest) keeps sharp retro pixels (F9).";
        case 4: return "Enable or mute character voice acting.";
        case 5: return "Enable or mute background music.";
        case 6: return "Toggle 4:3 letterboxed fullscreen display (Hotkey: F11 / Alt+Enter).";
        case 7: return "Read progress auto-saves every 10 seconds to survive crashes. Click to save now.";
        case 8: return "Close this menu and return to the game (Hotkey: F1 or Esc).";
        default: return "";
    }
}

void qol_render(SDL_Renderer *renderer, const SDL_Rect *viewport) {
    if (!renderer || !viewport) return;

    int pt_hud = viewport->h / 46;
    if (pt_hud < 12) pt_hud = 12;
    if (pt_hud > 22) pt_hud = 22;
    TTF_Font *hud_font = qol_get_font(pt_hud);

    int margin = (viewport->w / 80 > 8) ? (viewport->w / 80) : 8;
    int top_y = margin;

    /* 1. Active Skip Status Pill (top-right, below TL note if TL note is shown? top-right corner is clear unless very wide note) */
    if (!g_menu_open && hud_font) {
        if (qol_is_skip_active()) {
            const char *lbl = (g_skip_mode == QOL_SKIP_ALL) ? ">> SKIP (ALL)" : ">> SKIP (READ)";
            SDL_Color bg     = { 58,  36,  10, 228 };
            SDL_Color border = { 242, 188,  68, 245 };
            SDL_Color fg     = { 255, 236, 178, 255 };
            int bh = 0;
            draw_pill_topright(renderer, hud_font, viewport, top_y, lbl, bg, border, fg, &bh);
            top_y += bh + 6;
        }
        if (g_toast_text[0] && SDL_GetTicks() < g_toast_until_ms) {
            SDL_Color bg     = { 14,  16,  24, 230 };
            SDL_Color border = { 212, 175,  55, 235 };
            SDL_Color fg     = { 244, 232, 188, 255 };
            draw_pill_topright(renderer, hud_font, viewport, top_y, g_toast_text, bg, border, fg, NULL);
        }
    }

    /* 2. Modal F1 QoL Options Overlay */
    if (!g_menu_open) return;

    int pt_title = viewport->h / 30;
    int pt_row   = viewport->h / 38;
    int pt_small = viewport->h / 52;
    TTF_Font *f_title = qol_get_font(pt_title);
    TTF_Font *f_row   = qol_get_font(pt_row);
    TTF_Font *f_small = qol_get_font(pt_small);
    if (!f_title || !f_row || !f_small) return;

    /* Dim backdrop over game viewport */
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(renderer, 6, 7, 12, 175);
    SDL_RenderFillRect(renderer, viewport);

    int panel_w = (viewport->w * 80) / 100;
    if (panel_w < 520) panel_w = 520;
    if (panel_w > viewport->w - 24) panel_w = viewport->w - 24;

    int row_h   = TTF_FontLineSkip(f_row) + (viewport->h / 64 > 8 ? viewport->h / 64 : 8);
    int title_h = TTF_FontLineSkip(f_title) + 18;
    int desc_h  = TTF_FontLineSkip(f_small) + 16;
    int foot_h  = TTF_FontLineSkip(f_small) + 14;
    int pad_x   = 24;
    int pad_y   = 16;

    int panel_h = pad_y + title_h + 10 + QOL_MENU_ROWS * row_h + 12 + desc_h + foot_h + pad_y;
    if (panel_h > viewport->h - 24) panel_h = viewport->h - 24;

    SDL_Rect box = {
        viewport->x + (viewport->w - panel_w) / 2,
        viewport->y + (viewport->h - panel_h) / 2,
        panel_w,
        panel_h
    };
    g_menu_box = box;

    /* Charcoal panel + double gold border */
    SDL_SetRenderDrawColor(renderer, 12, 13, 21, 244);
    SDL_RenderFillRect(renderer, &box);
    SDL_SetRenderDrawColor(renderer, 212, 175, 55, 245);
    SDL_RenderDrawRect(renderer, &box);
    SDL_Rect inner = { box.x + 2, box.y + 2, box.w - 4, box.h - 4 };
    SDL_SetRenderDrawColor(renderer, 212, 175, 55, 90);
    SDL_RenderDrawRect(renderer, &inner);

    SDL_Color c_gold  = { 246, 224, 152, 255 };
    SDL_Color c_white = { 238, 240, 246, 255 };
    SDL_Color c_dim   = { 172, 178, 196, 255 };
    SDL_Color c_sel_fg = { 16,  18,  26, 255 };

    int cy = box.y + pad_y;
    draw_text_line(renderer, f_title, "Divi-Dead — Options & QoL (F1)",
                   box.x + box.w / 2, cy, c_gold, 1);
    cy += title_h;

    /* Divider */
    SDL_SetRenderDrawColor(renderer, 212, 175, 55, 110);
    SDL_RenderDrawLine(renderer, box.x + pad_x, cy, box.x + box.w - pad_x, cy);
    cy += 10;

    char read_val[64];
    snprintf(read_val, sizeof(read_val), "%d lines, %d choices [Save]", g_read_count, g_choice_count);

    const char *labels[QOL_MENU_ROWS] = {
        "Skip Mode",
        "Route Hints (Spoiler-Free)",
        "Translator Notes",
        "Scaling Filter",
        "Voice Audio",
        "Background Music",
        "Display Mode",
        "Read Progress (Auto-saves 10s)",
        "Return to Game"
    };
    const char *values[QOL_MENU_ROWS] = {
        (g_skip_mode == QOL_SKIP_READ_ONLY) ? "< Read Only >" : "< All Text >",
        route_guide_mode_name(route_guide_get_mode()),
        tl_note_is_enabled() ? "< On >" : "< Off >",
        linux_render_is_linear() ? "< Smooth (Linear) >" : "< Crisp (Nearest) >",
        audio_voice_enabled ? "< On >" : "< Off >",
        audio_music_enabled ? "< On >" : "< Off >",
        linux_render_is_fullscreen() ? "< Fullscreen >" : "< Windowed >",
        read_val,
        "[ Esc / F1 ]"
    };

    char route_val[64];
    snprintf(route_val, sizeof(route_val), "< %s >", values[1]);
    values[1] = route_val;

    for (int i = 0; i < QOL_MENU_ROWS; i++) {
        SDL_Rect rr = { box.x + pad_x, cy, box.w - pad_x * 2, row_h - 2 };
        g_menu_row_rects[i] = rr;

        int is_sel = (i == g_menu_sel);
        if (is_sel) {
            SDL_SetRenderDrawColor(renderer, 224, 190, 88, 235);
            SDL_RenderFillRect(renderer, &rr);
        } else if (i % 2 == 1) {
            SDL_SetRenderDrawColor(renderer, 255, 255, 255, 10);
            SDL_RenderFillRect(renderer, &rr);
        }

        int ty = rr.y + (rr.h - TTF_FontHeight(f_row)) / 2;
        draw_text_line(renderer, f_row, labels[i], rr.x + 12, ty, is_sel ? c_sel_fg : c_white, 0);
        draw_text_line(renderer, f_row, values[i], rr.x + rr.w - 12, ty, is_sel ? c_sel_fg : c_gold, 2);
        cy += row_h;
    }

    cy += 8;
    SDL_SetRenderDrawColor(renderer, 212, 175, 55, 80);
    SDL_RenderDrawLine(renderer, box.x + pad_x, cy, box.x + box.w - pad_x, cy);
    cy += 8;

    /* Selected item description */
    draw_text_line(renderer, f_small, row_description(g_menu_sel),
                   box.x + box.w / 2, cy, c_gold, 1);
    cy += desc_h;

    /* Controls footer */
    draw_text_line(renderer, f_small,
                   "Ctrl/Tab: Skip  |  WheelUp/B: Backlog  |  T: TL Notes  |  F1: Options  |  F9: Filter  |  F11: Fullscreen  |  Esc: Menu",
                   box.x + box.w / 2, cy, c_dim, 1);
}
