#ifndef TL_NOTE_H
#define TL_NOTE_H

#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>
#include <stdint.h>

/* Load TL notes from <dir>/tl_notes.tsv (tab-separated: SCRIPT\tOFFSET\tNOTE) */
void tl_note_init(const char *game_dir);
void tl_note_shutdown(void);

/* Activate note for (script_name, byte_offset) if one exists; otherwise clears */
void tl_note_set(const char *script_name, uint32_t offset);
void tl_note_clear(void);

/* Toggle visibility on/off (bound to T key) */
void tl_note_toggle(void);
int  tl_note_is_enabled(void);
int  tl_note_is_active(void);
const char *tl_note_get_active_text(void);
TTF_Font   *tl_note_get_cjk_font(int pt_size);

/* Render native-DPI top-of-screen TL Note banner onto the SDL2 renderer */
void tl_note_render(SDL_Renderer *renderer, const SDL_Rect *viewport);

#endif /* TL_NOTE_H */
