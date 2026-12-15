#ifndef ROUTE_GUIDE_H
#define ROUTE_GUIDE_H

#include <SDL2/SDL.h>
#include <stdint.h>

typedef enum {
    ROUTE_HINT_OFF = 0,
    ROUTE_HINT_MARKERS = 1,
    ROUTE_HINT_PROGRESS = 2
} RouteHintMode;

typedef enum {
    ROUTE_TAG_NONE = 0,
    ROUTE_TAG_S1,      /* Leads to Scenario 1 point */
    ROUTE_TAG_S2,      /* Leads to Scenario 2 point */
    ROUTE_TAG_BOTH,    /* Building/room containing both S1 & S2 */
    ROUTE_TAG_END_A,   /* Final fork: Ending A */
    ROUTE_TAG_END_B    /* Final fork: Ending B */
} RouteTag;

void          route_guide_set_mode(RouteHintMode mode);
RouteHintMode route_guide_get_mode(void);
void          route_guide_cycle_mode(void);
const char   *route_guide_mode_name(RouteHintMode mode);

/* Compute the spoiler-free tag for a dialogue/floor OPTION or MAP_OPTION target ptr */
RouteTag route_guide_eval_option(const char *script_name, uint32_t target_ptr, int opt_index, int opt_count);
RouteTag route_guide_eval_map_option(const char *script_name, uint32_t target_ptr);

/* Offset-independent ordinal of the OPTION_RESET menu at menu_offset in the current script */
int route_guide_option_menu_ordinal(uint32_t menu_offset);

/* Register/clear active on-screen choice or map rects (in 640x480 game coords) */
void route_guide_clear_active(void);
void route_guide_set_active_options(int count, const SDL_Rect *rects, const RouteTag *tags, const int *chosen, int selected_idx);
void route_guide_set_active_map(int count, const SDL_Rect *rects, const RouteTag *tags, int selected_idx);

/* Render native-DPI badges (choices, map hotspots) and optional progress pill */
void route_guide_render(SDL_Renderer *renderer, const SDL_Rect *viewport);

#endif /* ROUTE_GUIDE_H */
