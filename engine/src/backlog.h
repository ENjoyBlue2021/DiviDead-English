#ifndef BACKLOG_H
#define BACKLOG_H

#include <SDL2/SDL.h>
#include <stdint.h>

/* Clear all backlog history (call on New Game, Load Game, or Game End). */
void backlog_clear(void);

/* Remember the voice clip played immediately before the next dialogue line. */
void backlog_set_pending_voice(const char *voice_name);

/* Push a dialogue line (from 0x00 TEXT) into the backlog ring buffer.
 * Automatically parses [Speaker], converts '@' -> '"', attaches pending voice
 * and active TL note (if any). */
void backlog_push_line(const char *script_name, uint32_t offset,
                       const char *raw_text, const char *tl_note_text);

/* Push a player choice selection into the backlog for context. */
void backlog_push_choice(const char *choice_text);

/* Overlay open/close state */
int  backlog_is_open(void);
void backlog_open(void);
void backlog_close(void);
int  backlog_count(void);

/* Handle SDL events while backlog overlay is open.
 * Returns 1 if event was consumed; sets *needs_redraw = 1 if visual changed. */
int  backlog_handle_event(const SDL_Event *ev, int *needs_redraw);

/* Render native-DPI backlog overlay onto the SDL2 renderer. */
void backlog_render(SDL_Renderer *renderer, const SDL_Rect *viewport);

#endif /* BACKLOG_H */
