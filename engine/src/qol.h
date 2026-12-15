#ifndef QOL_H
#define QOL_H

#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>
#include <stdint.h>

typedef enum {
    QOL_SKIP_READ_ONLY = 0,  /* Skip already-read lines only; stop on unread text */
    QOL_SKIP_ALL       = 1   /* Skip all text (read and unread) */
} QolSkipMode;

/* Lifecycle: loads <game_dir>/.dividead/qol.cfg and read_history.tsv */
void qol_init(const char *game_dir);
void qol_shutdown(void);

/* Periodic tick (call in event/wait loops): flushes dirty read history every 10s.
 * Returns 1 if an overlay visual changed (e.g. toast expired) and needs repaint. */
int  qol_tick(void);

/* Force-save config and/or read history immediately (atomic write) */
void qol_save_config(void);
void qol_save_read_history(int force);

/* Read-text tracking keyed by (SCRIPT_STEM, byte_offset) */
int  qol_is_line_read(const char *script_name, uint32_t offset);
void qol_mark_line_read(const char *script_name, uint32_t offset);
int  qol_read_line_count(void);

/* Persistent choice-history tracking keyed by (SCRIPT_STEM, menu_ordinal, option_text) */
int  qol_is_choice_picked(const char *script_name, int menu_ord, const char *opt_text);
void qol_mark_choice_picked(const char *script_name, int menu_ord, const char *opt_text);
int  qol_choice_count(void);

/* Skip control */
void        qol_set_skip_mode(QolSkipMode mode);
QolSkipMode qol_get_skip_mode(void);
void        qol_set_skip_held(int held);
void        qol_toggle_skip_lock(void);
void        qol_stop_skip_lock(void);
int         qol_is_skip_active(void);

/* Returns 1 if the current line should be skipped right now; auto-stops skip lock on unread in Read Only mode */
int  qol_should_skip_line(const char *script_name, uint32_t offset);
void qol_set_skipping_now(int skipping);
int  qol_is_skipping_now(void);

/* Toast message (brief native-DPI status pill in top-right) */
void qol_toast(const char *fmt, ...);

/* Modal F1 QoL Options menu */
int  qol_menu_is_open(void);
void qol_menu_open(void);
void qol_menu_close(void);
void qol_menu_toggle(void);
/* Handle an SDL_Event while F1 menu is open (returns 1 if consumed; sets *needs_redraw if visual changed) */
int  qol_menu_handle_event(const SDL_Event *ev, int *needs_redraw);

/* Native-DPI overlay rendering (SKIP pill, toast, and F1 options modal) */
void qol_render(SDL_Renderer *renderer, const SDL_Rect *viewport);

/* Shared font cache helper used by route_guide.c */
TTF_Font *qol_get_font(int pt_size);

#endif /* QOL_H */
