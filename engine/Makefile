CC ?= gcc
PKG_DEPS = sdl2 SDL2_ttf SDL2_mixer SDL2_image

CFLAGS = -O2 -std=gnu11 -Wall -Wno-unused-variable -Wno-unused-function -Wno-pointer-sign \
         -Wno-format-overflow -Wno-format-truncation -Wno-cpp \
         -DLINUX_DESKTOP -DENABLE_VIDEO_ROQ \
         -Iinclude -Isrc -Isrc/RES $(shell pkg-config --cflags $(PKG_DEPS))
LDFLAGS = $(shell pkg-config --libs $(PKG_DEPS)) -lm

SRCS = \
	src/main.c \
	src/text.c \
	src/menus.c \
	src/script.c \
	src/vfs.c \
	src/images.c \
	src/audio.c \
	src/rects.c \
	src/ringread.c \
	src/system.c \
	src/system_unix.c \
	src/credit.c \
	src/input.c \
	src/zoom.c \
	src/sjis_table.c \
	src/lz_decompress_arm.c \
	src/movie.c \
	src/android_plmpeg.c \
	src/linux_render.c \
	src/tl_note.c \
	src/route_guide.c \
	src/qol.c \
	src/backlog.c \
	src/RES/FONT_TTF.c \
	src/RES/FONT2_TTF.c \
	src/RES/CLICK_WAV.c \
	src/RES/ICMP_DAT.c \
	src/RES/SPLASH_JPG.c \
	src/RES/END0_PNG.c \
	src/RES/END1_PNG.c \
	src/RES/ROLL0_PNG.c \
	src/RES/ROLL1_PNG.c \
	src/RES/ROLL2_PNG.c \
	src/RES/ROLL_TXT.c

OBJS = $(SRCS:.c=.o)
TARGET = ../build/dividead

.PHONY: all clean check-deps

all: check-deps $(TARGET)

check-deps:
	@pkg-config --exists $(PKG_DEPS) || ( \
		echo "Missing SDL2 dev packages. Install with:"; \
		echo "  sudo apt install -y libsdl2-ttf-dev libsdl2-mixer-dev libsdl2-image-dev"; \
		exit 1 )

$(TARGET): $(OBJS)
	@mkdir -p $(dir $@)
	$(CC) -o $@ $(OBJS) $(LDFLAGS)
	@echo "Built native Linux binary: $(TARGET)"

%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(OBJS) $(TARGET)
