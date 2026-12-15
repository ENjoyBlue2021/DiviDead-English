////////////////////////////////////////////////////////////
// TEXT                                                   //
////////////////////////////////////////////////////////////

#include "text.h"
#include "RES/resources.h"

#ifdef SJIS_SUPPORT
#include "sijs_table.h"
unsigned short shift_jis_buffer[0x200] = {0};
#endif

int TextSizeEncoding(TTF_Font *font, const char *text, int *w, int *h) {
	int r;
	if (!is_shift_jis) {
		r = TTF_SizeUTF8(font, text, w, h);
	} else {
		#ifdef SJIS_SUPPORT
		sjis_decode(text, shift_jis_buffer);
		r = TTF_SizeUNICODE(font, shift_jis_buffer, w, h);
		#endif
	}
	return r;
}

void GAME_TEXT_PRINT2_EX(unsigned char *text, SDL_Color color, SDL_Color bgcolor, SDL_Rect clip, int colorKey) {
	SDL_Surface *surface = NULL;
	int incy;
	
	if (is_shift_jis) {
		#ifdef SJIS_SUPPORT
		sjis_decode(text, shift_jis_buffer);
		surface = colorKey
			? TTF_RenderUNICODE_Blended(font, shift_jis_buffer, color)
			: TTF_RenderUNICODE_Shaded(font, shift_jis_buffer, color, bgcolor);
		#endif
	} else {
		surface = colorKey
			? TTF_RenderUTF8_Blended(font, (const char *)text, color)
			: TTF_RenderUTF8_Shaded(font, (const char *)text, color, bgcolor);
	}
	
	if (surface != NULL) {
		incy = font_height - surface->h + 1;
		clip.y += incy;
		clip.h -= incy;
		SDL_BlitSurface(surface, NULL, screen, &clip);
		SDL_FreeSurface(surface);
	} else {
		printf("Can't print text('%s')\n", text);
	}
}

void GAME_TEXT_PRINT2(unsigned char *text, SDL_Color color, SDL_Color bgcolor, SDL_Rect clip) {
	GAME_TEXT_PRINT2_EX(text, color, bgcolor, clip, 1);
}

SDL_Surface *text_snap = NULL;

void GAME_TEXT_SNAP() {
	SDL_PixelFormat *pf = screen->format;
	if (!text_snap) text_snap = SDL_CreateRGBSurface(SDL_SWSURFACE, clip_text.w, clip_text.h, pf->BitsPerPixel, pf->Rmask, pf->Gmask, pf->Bmask, pf->Amask);
	SDL_BlitSurface(screen, &clip_text, text_snap, NULL);
}

void GAME_TEXT_CLEAR() {
	if (text_snap) {
		SDL_BlitSurface(text_snap, NULL, screen, &clip_text);
	} else {
		printf("WARNING! No TEXT SNAP to use; clearing with black");
		//SDL_FillRect(screen, &clip_text, SDL_MapRGB(screen->format, 0x00, 0x00, 0x00));
	}
}

void GAME_TEXT_UPDATE() {
	GAME_SCREEN_UPDATE_RECT(screen, &clip_text);
}

int GAME_TEXT_LINE_Y(int n) {
	return clip_text.y + text_pos.y + (font_height + text_pos.h) * n - text_margin_top;
}

int GAME_TEXT_LINE_X() {
	return clip_text.x + text_pos.x;
}

//void GAME_TEXT_PRINT_LINE_EX(unsigned char *text, SDL_Color color, SDL_Color bgcolor, SDL_Rect clip, int n) {
void GAME_TEXT_PRINT_LINE(unsigned char *text, SDL_Color color, SDL_Color bgcolor, SDL_Rect clip, int n) {
	SDL_Rect pos = clip;
	char temp[0x400];
	char *buf = temp;
	int mx = clip.x + clip.w;
	int w, h;
	int incy = (font_height + text_pos.h);
	int sx = clip.x + text_pos.x, sy = clip.y + text_pos.y + incy * n;
	int is_name_post = 0, is_name = 0;
	int count = 0, sj_first = 1;
	
	/*{
		int n;
		printf("\n TEXT (%08X) {", text);
		for (n = 0; n < strlen(text); n++) printf("%02X", (unsigned char)text[n]);
		printf("}\n");	
	}*/
	
	pos.x = sx; pos.y = sy;
	do {
		char c = *text;
		if (!is_shift_jis) {
			switch (c) {
				case '@': c = '"'; break;
				default: break;
			}
		}
		*buf++ = c; 

		#ifdef SJIS_SUPPORT
		if (is_shift_jis) {
			if (sjis_charlen(c) == 2) {
				if (sj_first) {
					sj_first = 0;
				} else {
					sj_first = 1;
					count++;
				}
			} else {
				sj_first = 1;
				count++;
			}
		}
		#endif
		
		if ((count >= 5) || (*text == ' ' || !*text)) {
			if (temp[0] == 0) break;
			if (*text == 0) *buf++ = ' ';
			*buf++ = 0;
			
			TextSizeEncoding(font, temp, &w, &h);
			
			if (pos.x + w >= mx) {
				pos.x = sx;
				pos.y += incy;
			}
			//printf("%s\n", temp);
			#ifdef SJIS_SUPPORT
			if (!is_shift_jis) {
				for (buf = temp; *buf; buf++) {
					if (*buf == '[') { is_name_post = is_name = 1; }
					if (*buf == ']') { is_name_post = 0; break; }
				}
			}
			#endif
			GAME_TEXT_PRINT2(temp, is_name ? blue : color, bgcolor, pos);
			is_name = is_name_post;
			pos.x += w;
			buf = temp;
			
			count = 0;
		}
	} while (*text++);
}

/*void GAME_TEXT_PRINT_LINE(unsigned char *text, SDL_Color color, SDL_Color bgcolor, SDL_Rect clip, int n) {
	if (is_shift_jis) {
		GAME_TEXT_PRINT_LINE_EX(text, color, bgcolor, clip, n);
	}
}*/

#ifdef LINUX_DESKTOP
typedef struct {
	int pt;
	TTF_Font *font;
} DialogueFontCache;

static DialogueFontCache dialogue_font_cache[] = {
	{ 16, NULL },
	{ 15, NULL },
	{ 14, NULL },
	{ 13, NULL },
	{ 12, NULL },
};

static TTF_Font *dialogue_get_fit_font(int pt_size) {
	size_t i;
	if (pt_size == font_height && font != NULL) {
		return font;
	}
	for (i = 0; i < sizeof(dialogue_font_cache) / sizeof(dialogue_font_cache[0]); i++) {
		if (dialogue_font_cache[i].pt == pt_size) {
			if (!dialogue_font_cache[i].font) {
				SDL_RWops *rw = SDL_RWFromMem((void *)font_ttf, size_font_ttf);
				if (rw) {
					dialogue_font_cache[i].font = TTF_OpenFontRW(rw, 1, pt_size);
				}
			}
			return dialogue_font_cache[i].font ? dialogue_font_cache[i].font : font;
		}
	}
	return font;
}

static void text_render_with_font(TTF_Font *f, int fh, const char *text, SDL_Color color, SDL_Color bgcolor, SDL_Rect dst, int colorKey) {
	SDL_Surface *surface;
	int incy;

	if (!f || !text || !text[0]) return;
	surface = colorKey
		? TTF_RenderUTF8_Blended(f, text, color)
		: TTF_RenderUTF8_Shaded(f, text, color, bgcolor);
	if (surface != NULL) {
		incy = fh - surface->h + 1;
		dst.y += incy;
		dst.h -= incy;
		SDL_BlitSurface(surface, NULL, screen, &dst);
		SDL_FreeSurface(surface);
	}
}

static int dialogue_layout_run(
	const unsigned char *text,
	SDL_Color color,
	SDL_Color bgcolor,
	SDL_Rect clip,
	TTF_Font *f,
	int fh,
	int top_pad,
	int line_step,
	int draw
) {
	const unsigned char *p = text;
	int sx = clip.x + text_pos.x;
	int sy = clip.y + top_pad;
	int mx_full = clip.x + clip.w - 4;
	int avoid_book = (clip.x == clip_text.x && clip.y == clip_text.y && clip.w == clip_text.w && clip.h == clip_text.h);
	int mx_book = interface_next_pos.x - 6;
	int x = sx;
	int y = sy;
	int is_name = 0, is_name_post = 0;
	SDL_Rect prev_clip;

	if (draw) {
		SDL_GetClipRect(screen, &prev_clip);
		SDL_SetClipRect(screen, &clip);
	}

	while (*p) {
		char word[0x400];
		char tok[0x402];
		int wlen = 0;
		int has_space = 0;
		int word_w = 0, word_h = 0;
		int full_w = 0, full_h = 0;
		int lim;
		int i;

		while (*p && *p != ' ' && wlen < (int)sizeof(word) - 2) {
			char c = (char)*p++;
			if (c == '@') c = '"';
			word[wlen++] = c;
		}
		word[wlen] = '\0';

		if (*p == ' ') {
			has_space = 1;
			p++;
		}

		memcpy(tok, word, (size_t)wlen);
		if (has_space) {
			tok[wlen] = ' ';
			tok[wlen + 1] = '\0';
		} else {
			tok[wlen] = '\0';
		}

		if (wlen > 0) {
			TTF_SizeUTF8(f, word, &word_w, &word_h);
		}
		if (tok[0]) {
			TTF_SizeUTF8(f, tok, &full_w, &full_h);
		}

		lim = (avoid_book && (y + fh + 1 > interface_next_pos.y - 2)) ? mx_book : mx_full;
		if (x > sx && x + word_w > lim) {
			x = sx;
			y += line_step;
		}

		for (i = 0; i < wlen; i++) {
			if (word[i] == '[') { is_name_post = is_name = 1; }
			if (word[i] == ']') { is_name_post = 0; break; }
		}

		if (draw && tok[0]) {
			SDL_Rect dst = clip;
			dst.x = x;
			dst.y = y;
			text_render_with_font(f, fh, tok, is_name ? blue : color, bgcolor, dst, 1);
		}

		is_name = is_name_post;
		x += full_w;
	}

	if (draw) {
		SDL_SetClipRect(screen, &prev_clip);
	}

	return (y + fh + 1) <= (clip.y + clip.h - 3);
}
#endif

void GAME_TEXT_PRINT(char *text, SDL_Color color, SDL_Rect clip) {
#ifdef LINUX_DESKTOP
	if (!is_shift_jis && text && text[0]) {
		const struct { int pt; int top_pad; int step; } cands[] = {
			{ font_height, text_pos.y, font_height + text_pos.h },
			{ 16, 4, 18 },
			{ 15, 4, 17 },
			{ 14, 4, 16 },
			{ 13, 3, 14 },
			{ 12, 3, 13 },
		};
		size_t n_cands = sizeof(cands) / sizeof(cands[0]);
		size_t chosen = n_cands - 1;
		size_t i;

		for (i = 0; i < n_cands; i++) {
			TTF_Font *f = dialogue_get_fit_font(cands[i].pt);
			if (!f) continue;
			if (dialogue_layout_run((const unsigned char *)text, color, black, clip, f, cands[i].pt, cands[i].top_pad, cands[i].step, 0)) {
				chosen = i;
				break;
			}
		}
		{
			TTF_Font *f = dialogue_get_fit_font(cands[chosen].pt);
			dialogue_layout_run((const unsigned char *)text, color, black, clip, f, cands[chosen].pt, cands[chosen].top_pad, cands[chosen].step, 1);
		}
		return;
	}
#endif
	GAME_TEXT_PRINT_LINE((unsigned char *)text, color, black, clip, 0);
}
