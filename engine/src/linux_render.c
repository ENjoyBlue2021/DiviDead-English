/*
 * linux_render.c — Hardware-accelerated SDL2 desktop presenter for Divi-Dead.
 *
 * Scales the engine's 640x480 CPU surface cleanly into any resizable or
 * fullscreen window with 4:3 letterboxing, then composites the native-DPI
 * top-of-screen TL Note overlay on top.
 */

#include "linux_render.h"
#include "tl_note.h"
#include "route_guide.h"
#include "qol.h"
#include "backlog.h"

#include <SDL2/SDL_image.h>
#include <stdio.h>
#include <stdlib.h>

static SDL_Window   *g_win = NULL;
static SDL_Renderer *g_ren = NULL;
static SDL_Texture  *g_tex = NULL;
static int           g_game_w = 640;
static int           g_game_h = 480;
static int           g_is_fullscreen = 0;
static int           g_linear_filter = 1;
static SDL_Rect      g_last_viewport = {0, 0, 640, 480};

typedef struct {
    int active;
    int x, y, item_h, count;
} MenuGeom;
static MenuGeom g_menu_geom = {0, 0, 0, 0, 0};

static int g_mouse_valid = 0;
static int g_mouse_gx = 0, g_mouse_gy = 0;
static int g_click_pending = 0;
static int g_click_gx = 0, g_click_gy = 0;
static int g_lmb_down_valid = 0;
static int g_rmb_down_valid = 0;

static void recreate_texture(void) {
    if (g_tex) {
        SDL_DestroyTexture(g_tex);
        g_tex = NULL;
    }
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, g_linear_filter ? "1" : "0");
    g_tex = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_ARGB8888,
                              SDL_TEXTUREACCESS_STREAMING, g_game_w, g_game_h);
    if (!g_tex) {
        fprintf(stderr, "LINUX_RENDER: SDL_CreateTexture failed: %s\n", SDL_GetError());
    }
}

int linux_render_init(SDL_Window *window, int game_w, int game_h) {
    g_win = window;
    g_game_w = game_w;
    g_game_h = game_h;

    g_ren = SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!g_ren) {
        g_ren = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
    }
    if (!g_ren) {
        fprintf(stderr, "LINUX_RENDER: SDL_CreateRenderer failed: %s\n", SDL_GetError());
        return 0;
    }
    recreate_texture();
    return g_tex != NULL;
}

void linux_render_shutdown(void) {
    if (g_tex) { SDL_DestroyTexture(g_tex); g_tex = NULL; }
    if (g_ren) { SDL_DestroyRenderer(g_ren); g_ren = NULL; }
    g_win = NULL;
}

static SDL_Rect compute_viewport(int out_w, int out_h) {
    double sx = (double)out_w / (double)g_game_w;
    double sy = (double)out_h / (double)g_game_h;
    double scale = (sx < sy) ? sx : sy;
    int vw = (int)(g_game_w * scale + 0.5);
    int vh = (int)(g_game_h * scale + 0.5);
    SDL_Rect r = { (out_w - vw) / 2, (out_h - vh) / 2, vw, vh };
    return r;
}

void linux_render_present(SDL_Surface *game_surface) {
    if (!g_ren || !g_tex || !game_surface) return;

    void *tex_pixels = NULL;
    int tex_pitch = 0;
    if (SDL_LockTexture(g_tex, NULL, &tex_pixels, &tex_pitch) == 0) {
        if (SDL_MUSTLOCK(game_surface)) SDL_LockSurface(game_surface);
        SDL_ConvertPixels(game_surface->w, game_surface->h,
                          game_surface->format->format, game_surface->pixels, game_surface->pitch,
                          SDL_PIXELFORMAT_ARGB8888, tex_pixels, tex_pitch);
        if (SDL_MUSTLOCK(game_surface)) SDL_UnlockSurface(game_surface);
        SDL_UnlockTexture(g_tex);
    }

    int out_w = 0, out_h = 0;
    SDL_GetRendererOutputSize(g_ren, &out_w, &out_h);
    if (out_w <= 0 || out_h <= 0) {
        SDL_GetWindowSize(g_win, &out_w, &out_h);
    }
    g_last_viewport = compute_viewport(out_w, out_h);

    SDL_SetRenderDrawColor(g_ren, 0, 0, 0, 255);
    SDL_RenderClear(g_ren);
    SDL_RenderCopy(g_ren, g_tex, NULL, &g_last_viewport);

    /* Composite native-resolution overlays (Route Guide, TL Note, Backlog, QoL HUD / F1 Menu) */
    route_guide_render(g_ren, &g_last_viewport);
    tl_note_render(g_ren, &g_last_viewport);
    backlog_render(g_ren, &g_last_viewport);
    qol_render(g_ren, &g_last_viewport);

    SDL_RenderPresent(g_ren);
}

void linux_render_toggle_fullscreen(void) {
    if (!g_win) return;
    g_is_fullscreen = !g_is_fullscreen;
    SDL_SetWindowFullscreen(g_win, g_is_fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
}

void linux_render_toggle_filter(void) {
    g_linear_filter = !g_linear_filter;
    recreate_texture();
    printf("LINUX_RENDER: scaling filter = %s\n", g_linear_filter ? "linear" : "nearest");
}

int linux_render_is_fullscreen(void) {
    return g_is_fullscreen;
}

int linux_render_is_linear(void) {
    return g_linear_filter;
}

void linux_render_set_linear(int enabled) {
    int want = enabled ? 1 : 0;
    if (want == g_linear_filter) return;
    g_linear_filter = want;
    if (g_ren) recreate_texture();
}

int linux_render_save_screenshot(const char *path) {
    if (!g_ren || !path) return 0;
    SDL_Rect vp = g_last_viewport;
    if (vp.w <= 0 || vp.h <= 0) {
        SDL_GetRendererOutputSize(g_ren, &vp.w, &vp.h);
        vp.x = 0;
        vp.y = 0;
    }
    if (vp.w <= 0 || vp.h <= 0) return 0;
    SDL_Surface *surf = SDL_CreateRGBSurfaceWithFormat(0, vp.w, vp.h, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!surf) return 0;
    if (SDL_RenderReadPixels(g_ren, &vp, SDL_PIXELFORMAT_ARGB8888, surf->pixels, surf->pitch) != 0) {
        SDL_FreeSurface(surf);
        return 0;
    }
    int ok = (IMG_SavePNG(surf, path) == 0);
    SDL_FreeSurface(surf);
    if (ok) {
        printf("SCREENSHOT: saved '%s' (%dx%d)\n", path, vp.w, vp.h);
    }
    return ok;
}

void linux_render_window_to_output(int wx, int wy, int *ox, int *oy) {
    int win_w = 0, win_h = 0, out_w = 0, out_h = 0;
    if (g_win) SDL_GetWindowSize(g_win, &win_w, &win_h);
    if (g_ren) SDL_GetRendererOutputSize(g_ren, &out_w, &out_h);
    if (win_w > 0 && win_h > 0 && out_w > 0 && out_h > 0) {
        if (ox) *ox = (wx * out_w) / win_w;
        if (oy) *oy = (wy * out_h) / win_h;
    } else {
        if (ox) *ox = wx;
        if (oy) *oy = wy;
    }
}

int linux_render_window_to_game(int wx, int wy, int *gx, int *gy) {
    int win_w = 0, win_h = 0;
    if (!g_win) return 0;
    SDL_GetWindowSize(g_win, &win_w, &win_h);
    SDL_Rect vp = compute_viewport(win_w, win_h);
    if (vp.w <= 0 || vp.h <= 0) return 0;
    if (wx < vp.x || wx >= vp.x + vp.w || wy < vp.y || wy >= vp.y + vp.h) return 0;
    if (gx) *gx = (wx - vp.x) * g_game_w / vp.w;
    if (gy) *gy = (wy - vp.y) * g_game_h / vp.h;
    return 1;
}

void TOUCH_SET_MENU_GEOMETRY(int x, int y, int item_h, int count) {
    g_menu_geom.active = (count > 0 && item_h > 0);
    g_menu_geom.x = x;
    g_menu_geom.y = y;
    g_menu_geom.item_h = item_h;
    g_menu_geom.count = count;
}

void TOUCH_CLEAR_MENU_GEOMETRY(void) {
    g_menu_geom.active = 0;
}

int linux_menu_is_active(void) {
    return g_menu_geom.active;
}

int linux_menu_item_at_window(int wx, int wy) {
    if (!g_menu_geom.active) return -1;
    int gx = 0, gy = 0;
    if (!linux_render_window_to_game(wx, wy, &gx, &gy)) return -1;
    if (gx < g_menu_geom.x || gx >= g_menu_geom.x + 240) return -1;
    /* Menu frame includes ornate top bar (48px above first item) and bottom frame (28px below last item) */
    int frame_top = g_menu_geom.y - 48;
    int frame_bot = g_menu_geom.y + g_menu_geom.count * g_menu_geom.item_h + 28;
    if (gy < frame_top || gy >= frame_bot) return -1;
    if (gy < g_menu_geom.y) return -2;
    int idx = (gy - g_menu_geom.y) / g_menu_geom.item_h;
    if (idx < 0 || idx >= g_menu_geom.count) return -2;
    return idx;
}

void linux_set_mouse_game_pos(int gx, int gy) {
    g_mouse_valid = 1;
    g_mouse_gx = gx;
    g_mouse_gy = gy;
}

int linux_get_mouse_game_pos(int *gx, int *gy) {
    if (!g_mouse_valid) return 0;
    if (gx) *gx = g_mouse_gx;
    if (gy) *gy = g_mouse_gy;
    return 1;
}

void linux_set_last_click(int gx, int gy) {
    g_click_pending = 1;
    g_click_gx = gx;
    g_click_gy = gy;
}

int linux_consume_last_click(int *gx, int *gy) {
    if (!g_click_pending) return 0;
    g_click_pending = 0;
    if (gx) *gx = g_click_gx;
    if (gy) *gy = g_click_gy;
    return 1;
}

void linux_set_mouse_down(int button) {
    if (button == SDL_BUTTON_LEFT) g_lmb_down_valid = 1;
    else if (button == SDL_BUTTON_RIGHT) g_rmb_down_valid = 1;
}

int linux_consume_mouse_down(int button) {
    if (button == SDL_BUTTON_LEFT) {
        if (!g_lmb_down_valid) return 0;
        g_lmb_down_valid = 0;
        return 1;
    }
    if (button == SDL_BUTTON_RIGHT) {
        if (!g_rmb_down_valid) return 0;
        g_rmb_down_valid = 0;
        return 1;
    }
    return 0;
}

void linux_clear_mouse_click_state(void) {
    g_click_pending = 0;
    g_lmb_down_valid = 0;
    g_rmb_down_valid = 0;
}
