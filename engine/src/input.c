////////////////////////////////////////////////////////////
// INPUT                                                  //
////////////////////////////////////////////////////////////

#include "input.h"
#ifdef LINUX_DESKTOP
#include "linux_render.h"
#include "tl_note.h"
#include "qol.h"
#include "route_guide.h"
#include "backlog.h"

static int linux_option_hit_test(int gx, int gy) {
	int idx, x, y;
	int col_w = (clip_text.w - text_pos.x) / 2;
	int row_h = font_height + text_pos.h;
	for (idx = x = 0; x < 2; x++) {
		for (y = 0; y < 4; y++, idx++) {
			if (idx >= script_options_count) continue;
			int rx = GAME_TEXT_LINE_X() + col_w * x;
			int ry = GAME_TEXT_LINE_Y(y) - text_pos.h / 2;
			if (gx >= rx && gx < rx + col_w && gy >= ry && gy < ry + row_h) {
				return idx;
			}
		}
	}
	return -1;
}

/* Map original JP MAP_OPTION hitboxes to our English campus map label rects
 * (keep in sync with CLICKABLE_LABELS in scripts/build_english_maps.py).
 * This avoids modifying any MAP*.AB script bytes, preserving 100% save compatibility. */
static void map_rect_override(const MAP_OPTION *copt, int *ox1, int *oy1, int *ox2, int *oy2) {
	static const struct {
		int jx1, jy1, jx2, jy2;
		int ex1, ey1, ex2, ey2;
	} kMapOverrides[] = {
		{114,  42, 167,  78, 108,  38, 177,  92}, /* Girls' Dorm   */
		{182, 117, 237, 135, 180, 114, 249, 134}, /* Promenade     */
		{108, 147, 137, 183, 103, 149, 143, 178}, /* W.C.          */
		{ 75, 187,  98, 232,  65, 188, 108, 230}, /* Boys' Dorm    */
		{237, 136, 297, 155, 237, 136, 300, 157}, /* 2nd Ground    */
		{258, 171, 297, 187, 243, 169, 304, 188}, /* Gymnasium     */
		{144, 227, 223, 249, 134, 225, 233, 252}, /* Sports Ground */
		{275, 202, 321, 221, 274, 202, 322, 246}, /* Main Bldg.    */
		{334, 202, 363, 220, 324, 200, 378, 220}, /* Cafeteria     */
		{332, 222, 350, 269, 324, 224, 362, 264}, /* 2nd Bldg.     */
		{305, 279, 343, 315, 296, 274, 353, 324}, /* Library       */
		{503,  51, 541,  71, 491,  50, 553,  74}, /* Mansion       */
	};
	int i;
	for (i = 0; i < (int)(sizeof(kMapOverrides) / sizeof(kMapOverrides[0])); i++) {
		if (copt->x1 == kMapOverrides[i].jx1 && copt->y1 == kMapOverrides[i].jy1 &&
		    copt->x2 == kMapOverrides[i].jx2 && copt->y2 == kMapOverrides[i].jy2) {
			*ox1 = kMapOverrides[i].ex1;
			*oy1 = kMapOverrides[i].ey1;
			*ox2 = kMapOverrides[i].ex2;
			*oy2 = kMapOverrides[i].ey2;
			return;
		}
	}
	*ox1 = copt->x1;
	*oy1 = copt->y1;
	*ox2 = copt->x2;
	*oy2 = copt->y2;
}

static int linux_map_hit_test(int gx, int gy) {
	int i;
	for (i = 0; i < map_options_count; i++) {
		int x1, y1, x2, y2;
		map_rect_override(&map_options[i], &x1, &y1, &x2, &y2);
		int rx = clip_bg2.x + ACORRECT_X(x1);
		int ry = clip_bg2.y + ACORRECT_Y(y1);
		int rw = ACORRECT_X(x2 - x1);
		int rh = ACORRECT_Y(y2 - y1);
		if (gx >= rx && gx < rx + rw && gy >= ry && gy < ry + rh) {
			return i;
		}
	}
	return -1;
}
#endif

void GAME_INPUT_WAIT(char *text) {
	int tick = 0;
	int tick_start = 4;
	
	int marked_as_conflictive = 0;
#ifdef LINUX_DESKTOP
	/* Drain stale clicks/keypresses queued during transitions/fades/waits
	 * and require a fresh mouse-down after this line appears so a click that
	 * started during a wipe/transition can never skip the newly shown line. */
	KEYS_UPDATE();
	KEYS_CLEAR();
	linux_clear_mouse_click_state();
#endif
	
	GAME_UPDATE_DEBUG_INFO();
	
	while (game_playing) {
		PROGRAM_DELAY(12);
		KEYS_UPDATE();
		GAME_SOUND_GC_COLLECT();
		
		if (keys & K_SPECIAL) {
			if (debug_global) {
				if (!marked_as_conflictive) {
					char path[0x100];
					FILE *f;
					sprintf(path, SAVE_ROOT "/DATA/conflictive.txt");
					message_info("MARKED AS CONFLICTIVE               ");
					marked_as_conflictive = 1;
					if ((f = fopen(path, "a+b")) != NULL) {
						fprintf(f, "%s:%s\n", save.script, text);
						fclose(f);
						printf("CONFLICTIVE:%s:%s\n", save.script, text);
					} else {
						printf("Can't open conflictive.txt for appending\n");
					}
				}
			}
			KEYS_CLEAR();
		}
		
		//if (keys & K_B) keys |= K_L;
		if (keys & K_B) keys |= K_A;

		if (CHECK_MENU_KEYS()) continue;		
		
#ifdef LINUX_DESKTOP
		if (qol_menu_is_open() || backlog_is_open()) continue;
		if (qol_should_skip_line(save.script, save.script_pos)) {
			PROGRAM_DELAY(16);
			KEYS_UPDATE();
			if (!qol_menu_is_open() && !backlog_is_open()) break;
		}
#endif
		keys &= ~(K_LEFT | K_RIGHT | K_UP | K_DOWN | K_MODE);
		
		if (keys) {
#ifdef LINUX_DESKTOP
			qol_set_skipping_now(0);
#endif
			break;
		}
		if (tick > tick_start) {
			SDL_BlitSurface(interface_next_images[((tick - tick_start) / 10) % interface_next_count], NULL, screen, &interface_next_pos);
			GAME_SCREEN_UPDATE_RECT(screen, &interface_next_pos);
		}
		tick++;
	}
	
#ifdef LINUX_DESKTOP
	tl_note_clear();
#endif
	GAME_TEXT_CLEAR();
	GAME_TEXT_UPDATE();
	
	GAME_VOICE_STOP();
}

void GAME_INPUT_OPTIONS_DRAW(int sel) {
	int n, x, y;
	GAME_TEXT_CLEAR();
	for (n = x = 0; x < 2; x++) {
		for (y = 0; y < 4; y++, n++) {
			SDL_Rect clip;
			if (n >= script_options_count) continue;
			clip = clip_text;
			clip.w /= 2;
			clip.x += clip.w * x;
			if (n == sel) {
				SDL_Rect rect;
				rect.x = GAME_TEXT_LINE_X();
				rect.y = GAME_TEXT_LINE_Y(y) - text_pos.h / 2;
				rect.w = (clip_text.w - text_pos.x) / 2;
				rect.h = font_height + text_pos.h;
				rect.x += rect.w * x;
				SDL_FillRect(screen, &rect, 0xFFFFFFFF);
			}
			SDL_Rect clip2 = clip;
			clip2.w += 80;
			GAME_TEXT_PRINT_LINE(script_options[n].text, (n == sel) ? black : white, (n == sel) ? white : black, clip2, y);
		}
	}
	GAME_TEXT_UPDATE();
}

void GAME_INPUT_OPTIONS() {
	int n = 0, update = 1;
	
	printf("%08X\n", save.cursor1);
	
	printf("map_options_count:%d\n", script_options_count);
	
	n = (save.cursor1 & 0x7fff) % script_options_count;
	if (n < 0) n = 0;
	
	GAME_UPDATE_DEBUG_INFO();
#ifdef LINUX_DESKTOP
	qol_stop_skip_lock();
	KEYS_UPDATE();
	KEYS_CLEAR();
	linux_clear_mouse_click_state();
	SDL_Rect opt_rects[32];
	RouteTag opt_tags[32];
	int      opt_chosen[32];
	int      menu_ord = route_guide_option_menu_ordinal(save.script_menu_return);
	int opt_n_clamped = (script_options_count < 32) ? script_options_count : 32;
	{
		int col_w = (clip_text.w - text_pos.x) / 2;
		int row_h = font_height + text_pos.h;
		for (int i = 0; i < opt_n_clamped; i++) {
			int col = i / 4;
			int row = i % 4;
			opt_rects[i].x = GAME_TEXT_LINE_X() + col_w * col;
			opt_rects[i].y = GAME_TEXT_LINE_Y(row) - text_pos.h / 2;
			opt_rects[i].w = col_w;
			opt_rects[i].h = row_h;
			opt_tags[i] = route_guide_eval_option(save.script, script_options[i].ptr, i, script_options_count);
			opt_chosen[i] = qol_is_choice_picked(save.script, menu_ord, script_options[i].text);
		}
		route_guide_set_active_options(opt_n_clamped, opt_rects, opt_tags, opt_chosen, n);
	}
#endif
	
	while (game_playing) {
		KEYS_UPDATE();
		GAME_SOUND_GC_COLLECT();
		
		//if (keys & K_B) keys |= K_L;
		if (CHECK_MENU_KEYS()) continue;

#ifdef LINUX_DESKTOP
		if (qol_menu_is_open() || backlog_is_open()) {
			PROGRAM_DELAY(10);
			continue;
		}
		{
			int mx = 0, my = 0;
			if (linux_get_mouse_game_pos(&mx, &my)) {
				int hit = linux_option_hit_test(mx, my);
				if (hit >= 0 && hit != n) {
					n = hit;
					update = 1;
				}
			}
			if (linux_consume_last_click(&mx, &my)) {
				int hit = linux_option_hit_test(mx, my);
				if (hit >= 0) {
					n = hit;
					printf("OPTION|JUMP: 0x%04X\n", script_options[n].ptr);
					qol_mark_choice_picked(save.script, menu_ord, script_options[n].text);
					backlog_push_choice(script_options[n].text);
					GAME_SCRIPT_JUMP(script_options[n].ptr);
					break;
				}
				/* Click outside option boxes: don't accidentally confirm */
				keys &= ~K_A;
			}
		}
#endif
		
		// up
		if ((keys & K_UP)) {
			n--; if (n < 0) n = script_options_count - 1;
			update = 1;
		}
		// down
		else if ((keys & K_DOWN)) {
			n++;
			if (n >= script_options_count) n = 0;
			update = 1;
		}
		// horizontal
		else if ((keys & K_LEFT) || (keys & K_RIGHT)) {
			if (n - 4 >= 0) {
				n -= 4;
				update = 1;
			} else if (n + 4 < script_options_count) {
				n += 4;
				update = 1;
			}
		}
		// accept
		else if (keys & K_A) {
			printf("OPTION|JUMP: 0x%04X\n", script_options[n].ptr);
#ifdef LINUX_DESKTOP
			qol_mark_choice_picked(save.script, menu_ord, script_options[n].text);
			backlog_push_choice(script_options[n].text);
#endif
			GAME_SCRIPT_JUMP(script_options[n].ptr);
			break;
		}
		
		// we should update?
		if (update) {
			//printf("OPTION: %d\n", n);
			update = 0;
			save.cursor1 = n | 0x8000;
#ifdef LINUX_DESKTOP
			route_guide_set_active_options(opt_n_clamped, opt_rects, opt_tags, opt_chosen, n);
#endif
			GAME_INPUT_OPTIONS_DRAW(n);
		}
		
		PROGRAM_DELAY(5);
	}
	
#ifdef LINUX_DESKTOP
	route_guide_clear_active();
#endif
	if (game_playing) save.cursor1 &= 0x7fff;
	
	printf("%08X\n", save.cursor1);
	
#ifdef LINUX_DESKTOP
	tl_note_clear();
#endif
	GAME_TEXT_CLEAR();
	GAME_TEXT_UPDATE();
	
	GAME_VOICE_STOP();
}

void GAME_INPUT_MAP_OPTIONS() {
	int n, update = 1;
	int refresh_images = 1;
	
	GAME_UPDATE_DEBUG_INFO();
	
	n = save.cursor2 % map_options_count;
	
	SDL_Surface *off = NULL;
	SDL_Surface *on = NULL;
#ifdef LINUX_DESKTOP
	qol_stop_skip_lock();
	KEYS_UPDATE();
	KEYS_CLEAR();
	linux_clear_mouse_click_state();
	SDL_Rect m_rects[32];
	RouteTag m_tags[32];
	int m_n_clamped = (map_options_count < 32) ? map_options_count : 32;
	for (int i = 0; i < m_n_clamped; i++) {
		MAP_OPTION *copt = &map_options[i];
		int x1, y1, x2, y2;
		map_rect_override(copt, &x1, &y1, &x2, &y2);
		m_rects[i].x = clip_bg2.x + ACORRECT_X(x1);
		m_rects[i].y = clip_bg2.y + ACORRECT_Y(y1);
		m_rects[i].w = ACORRECT_X(x2 - x1);
		m_rects[i].h = ACORRECT_Y(y2 - y1);
		m_tags[i] = route_guide_eval_map_option(save.script, copt->ptr);
	}
	route_guide_set_active_map(m_n_clamped, m_rects, m_tags, n);
#endif
	
	while (game_playing) {
		KEYS_UPDATE();
		GAME_SOUND_GC_COLLECT();
		
		if (refresh_images) {
			off = GAME_IMAGE_GET(map_images[0]);
			on  = GAME_IMAGE_GET(map_images[1]);
			refresh_images = 0;
		}
		
		//if (keys & K_B) keys |= K_L;
		if (CHECK_MENU_KEYS()) {
			refresh_images = 1;
			continue;
		}

#ifdef LINUX_DESKTOP
		if (qol_menu_is_open() || backlog_is_open()) {
			PROGRAM_DELAY(10);
			continue;
		}
		{
			int mx = 0, my = 0;
			if (linux_get_mouse_game_pos(&mx, &my)) {
				int hit = linux_map_hit_test(mx, my);
				if (hit >= 0 && hit != n) {
					n = hit;
					update = 1;
				}
			}
			if (linux_consume_last_click(&mx, &my)) {
				int hit = linux_map_hit_test(mx, my);
				if (hit >= 0) {
					n = hit;
					printf("MAP_OPTION|JUMP: 0x%04X\n", map_options[n].ptr);
					GAME_SCRIPT_JUMP(map_options[n].ptr);
					break;
				}
				keys &= ~K_A;
			}
		}
#endif
		
		if ((keys & K_UP)) {
			n--;
			if (n < 0) n += map_options_count;
			update = 1;
		}
		if ((keys & K_DOWN)) {
			n++;
			if (n >= map_options_count) n -= map_options_count;
			update = 1;
		}
		
		if (keys & K_A) {
			printf("MAP_OPTION|JUMP: 0x%04X\n", map_options[n].ptr);
			GAME_SCRIPT_JUMP(map_options[n].ptr);
			break;
		}		
		
		if (update) {
			MAP_OPTION *copt = &map_options[n];
			SDL_Rect from;
			SDL_Rect to;
			int ox1 = copt->x1, oy1 = copt->y1, ox2 = copt->x2, oy2 = copt->y2;
#ifdef LINUX_DESKTOP
			map_rect_override(copt, &ox1, &oy1, &ox2, &oy2);
#endif

			save.cursor2 = n;

			from.x = ACORRECT_X(ox1);
			from.y = ACORRECT_Y(oy1);
			from.w = ACORRECT_X(ox2 - ox1);
			from.h = ACORRECT_Y(oy2 - oy1);
			
			to = from;
			to.x += clip_bg2.x;
			to.y += clip_bg2.y;
			
			update = 0;
			SDL_BlitSurface(off, NULL, screen, &clip_bg2);
			SDL_BlitSurface(on, &from, screen, &to);
#ifdef LINUX_DESKTOP
			route_guide_set_active_map(m_n_clamped, m_rects, m_tags, n);
#endif
			
			GAME_BUFFER_REPAINT(0);
		}
		
		PROGRAM_DELAY(5);
	}
	
#ifdef LINUX_DESKTOP
	route_guide_clear_active();
#endif
	GAME_TEXT_CLEAR();
	GAME_TEXT_UPDATE();
	
	GAME_VOICE_STOP();
	//if (on) SDL_FreeSurface(on);
	//if (off) SDL_FreeSurface(off);
}
