#ifndef LINUX_RENDER_H
#define LINUX_RENDER_H

#include <SDL2/SDL.h>

/* Initialize hardware-accelerated SDL2 renderer + 640x480 streaming texture */
int  linux_render_init(SDL_Window *window, int game_w, int game_h);
void linux_render_shutdown(void);

/* Present the 640x480 game surface + native-DPI TL Note HUD overlay */
void linux_render_present(SDL_Surface *game_surface);

/* Display controls */
void linux_render_toggle_fullscreen(void);
void linux_render_toggle_filter(void);
int  linux_render_is_fullscreen(void);
int  linux_render_is_linear(void);
void linux_render_set_linear(int enabled);
int  linux_render_save_screenshot(const char *path);

/* Convert window pixel coords -> 640x480 game coords (returns 1 if inside viewport) */
int  linux_render_window_to_game(int wx, int wy, int *gx, int *gy);
/* Convert window pixel coords -> renderer output pixel coords (for HiDPI overlays) */
void linux_render_window_to_output(int wx, int wy, int *ox, int *oy);

/* Menu geometry helpers for desktop mouse-click support */
void TOUCH_SET_MENU_GEOMETRY(int x, int y, int item_h, int count);
void TOUCH_CLEAR_MENU_GEOMETRY(void);
int  linux_menu_is_active(void);
int  linux_menu_item_at_window(int wx, int wy);

/* Mouse state helpers in 640x480 game coordinates */
void linux_set_mouse_game_pos(int gx, int gy);
int  linux_get_mouse_game_pos(int *gx, int *gy);
void linux_set_last_click(int gx, int gy);
int  linux_consume_last_click(int *gx, int *gy);
void linux_set_mouse_down(int button);
int  linux_consume_mouse_down(int button);
void linux_clear_mouse_click_state(void);

#endif /* LINUX_RENDER_H */
