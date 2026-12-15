# Divi-Dead (1998, C's Ware) — Complete faithful English Retranslation & Native Linux SDL2 Engine

A complete, from-scratch English retranslation of **Divi-Dead** (*ディヴァイデッド*, C's Ware, 1998) paired with a modernized **native Linux SDL2 desktop engine**, localized handwritten-style campus maps, optional uncensored CG restoration, and modern visual novel quality-of-life features.

> **Legal notice:** This repository contains **no copyrighted game files, archives, images, music, videos, or Japanese script binaries**. You must supply your own legally owned copy of Divi-Dead (Japanese Download Edition; optionally also the English Himeya Soft `SG_EN.DL1` to restore the 14 uncensored CGs) and run the included builder script to assemble your playable runtime locally.

---

## Screenshots

| Dialogue & Top-of-Screen Translator Notes | F1 Options & QoL Menu |
| :---: | :---: |
| ![Dialogue with Translator Note](docs/screenshots/01_tl_note_dialogue.png) | ![F1 Options & QoL Menu](docs/screenshots/02_qol_menu.png) |

| Native-DPI Dialogue Backlog | Localized English Campus Map + Spoiler-Free Route Markers |
| :---: | :---: |
| ![Dialogue Backlog](docs/screenshots/03_backlog.png) | ![Localized English Campus Map](docs/screenshots/04_english_map.png) |

| Dialogue Choices & Previously-Chosen History Markers |
| :---: |
| ![Choices with Previously-Chosen Badge](docs/screenshots/05_choices.png) |

---

## Highlights & Features

### 1. Complete, Faithful English Retranslation
- **100% translated from the Japanese script:** All **450** text `.AB` scripts (**21,040** dialogue, choice, and save-title strings across **14,134** unique lines + Translation Memory), compiled with full 32-bit bytecode pointer relocation and strict automated pointer verification (**3,372 / 3,372** pointers verified across all 469 `.AB` files).
- **Literal, early-2000s anime fansub style:** Preserves Japanese honorifics (`-kun`, `-san`, `-chan`, `-sensei`, `-senpai`), surname/given-name nuances, cadence, and the original unbowdlerized 1990s C's Ware dark horror/mature tone — zero text trimming or sanitization.
- **Zero truncation:** Long lines automatically split across multiple text boxes at compile time (+49 auto-splits) and dynamically auto-fit in the SDL2 renderer.
- **65 selective Translator Notes (`tl_notes.tsv`):** Rendered in a crisp native-DPI gold-bordered banner at the top of the screen with full CJK kanji support, covering genuine kanji nuances, wordplay, architectural/1990s cultural context, and lore subtleties (no patronizing explanations of basic honorifics).

### 2. Localized Campus Maps & Optional Uncensored CGs
- **Localized English Campus Maps (`M_A1`–`M_B2`):** Programmatically generated directly from your own JP `SG.DL1` map bitmaps (`scripts/build_english_maps.py`) using color-diff + local-median inpainting and multiply-blended handwritten-style blue/red/graphite ink, with pixel-accurate hover hitboxes matched in `engine/src/input.c`.
- **Optional 14 Uncensored CG Restoration:** If you also supply the Himeya Soft English `SG_EN.DL1`, the builder automatically swaps in all 14 uncensored CGs (`I_12`, `I_42`, `I_48`, `I_50`, `I_53`, `I_59`, `I_60`, `I_61`, `I_64`, `I_67`, `I_70`, `I_71`, `I_72`, `OMAKE_7`).

### 3. Native Linux SDL2 Engine & Modern VN QoL
Built from soywiz's / gameblabla's / VienDesu!'s open-source C/SDL2 Divi-Dead engine, heavily upgraded for native Linux desktop play:
- **Hardware-accelerated resizable 4:3 window & fullscreen (`F11` / `Alt+Enter`)** with live Smooth (Linear) vs. Crisp (Nearest) scaling toggle (`F9`).
- **F1 Options & QoL Modal:** Configure Skip Mode, Spoiler-Free Route Hints, Translator Notes, Scaling Filter, Voice/BGM toggles, Fullscreen, and manual/auto Read Progress saving.
- **Crash-safe Read-Text Tracker & Smart Skip:** Tracks every read line (`runtime/.dividead/read_history.tsv`) and auto-saves every 10 seconds + on menu/save/exit. Supports **Skip Read Only** (stops immediately on unread text) and **Skip All** via `Ctrl` (hold) or `Tab` (toggle lock).
- **Spoiler-Free Route Hints (`Off` / `Markers Only` / `Markers + Progress`):** Inspects runtime bytecode targets directly (100% immune to offset shifts) to display spoiler-free `S1` / `S2` / `S1/S2` / `End A` / `End B` tags and raw progress counters — zero character names, ending titles, or plot spoilers.
- **Previously-Chosen Choice Markers:** Persists picked choices in `runtime/.dividead/choice_history.tsv` and draws an emerald checkmark (`✓`) next to options you have already selected on prior runs.
- **Native-DPI Dialogue Backlog (`Mouse Wheel Up` / `B` / `PageUp`):** Smoothly scrollable history with speaker names, narration, and inline Translator Notes; close by scrolling down past the bottom, right-clicking, or pressing `Esc`.
- **Built-in `F12` Screenshots:** Saves crisp native-resolution 4:3 PNGs directly to `runtime/.dividead/screenshots/`.
- **Self-contained MPEG-1 Video Player (`pl_mpeg`):** Plays the C's Ware logo (`CS_ROGO.MPG`) and English opening movie (`OPEN.MPG`) with synchronized audio.

---

## Engine & Original Script Bugfixes

A substantial number of bugs in the legacy SDL engine port and original 1998 JP scripts were identified and fixed:

### Engine Fixes (`engine/src/`)
1. **Native Desktop SDL2 Presenter (`linux_render.c`):** Replaced legacy SDL 1.2 / Android GLES blitting with a hardware-accelerated SDL2 streaming texture presenter (`SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC`) supporting HiDPI/resizable letterboxing and native-resolution overlays (TL Notes, Route Hints, Backlog, QoL Modal).
2. **Automatic Dialogue Font-Fitting (`text.c`):** Keeps standard 1–3 line dialogue at 18pt, while automatically stepping 4+ line text boxes down (`16 → 15 → 14 → 13 → 12pt`) with cached `TTF_Font` handles so text never overflows the bottom border or collides with the bottom-right page-turn book icon.
3. **Real Venetian-Blind / Scanline Wipe Transitions (`main.c`, `images.c`):** Fixed broken screen transition effects so strip/scanline fades render smoothly on SDL2.
4. **Menu Instant 1-Click Activation (`main.c`, `menus.c`, `linux_render.c`):** Fixed title/pause/save/load menus requiring 2–3 clicks by separating fresh mouse-down/up tracking, clearing stale click state on menu entry, and eliminating ghost-click bleed-through.
5. **Key-Repeat & Ghost-Click Line Skipping (`main.c`, `input.c`):** Filtered `event.key.repeat` on advance/confirm keys and gated mouse clicks on genuine `MOUSEBUTTONDOWN → MOUSEBUTTONUP` pairs inside the viewport so short `"..."` lines are never accidentally skipped.
6. **Save/Load Slot Name Buffer Overflow & Truncation (`structures.h`, `script.c`, `menus.c`, `system.c`):** Fixed `save_s.names[10][25]` string truncation/overflow crashes, added null-termination guards on `SYS.DAT` load, restored `save_title` properly on load, and auto-scaled long save slot labels with `font2` so they never spill outside the ornate menu frame.
7. **Backlog Font-Cache Use-After-Free (`backlog.c`):** Fixed a SIGSEGV crash caused by stale font cache / surface lifetimes when opening the backlog mid-scene.
8. **Input Loop VSync Stutter (`main.c`, `qol.c`):** Batched `KEYS_UPDATE` event polling cleanly with dirty-flag presentation so opening `F1` or holding skip no longer causes input lag or flicker.
9. **Pixel-Accurate English Campus Map Hitboxes (`input.c`):** Remapped the 12 clickable `MAP_OPTION` rects in-engine to match the localized English map labels without altering any `MAP*.AB` script bytecode (preserving 100% save compatibility).
10. **LZ Decompression Guard (`vfs.c`):** Added explicit `"LZ"` header checks before decompressing archive entries so uncompressed localized BMPs load seamlessly alongside LZ-compressed originals.

### Original 1998 JP Script Bugfixes (`scripts/ab_tool.py`)
1. **`F888_2.AB` Missing Text-Box Frame Redraw:** Ported the official English release fix that restores the missing `BACKGROUND('WAKU_C1')` + `BUFFER_REPAINT(4)` before instruction 610.
2. **`F28_41.AB` Missing Post-Event Continuity Guard:** Ported the official English release's 8-instruction `flag[0] == 406` guard at offset `0` (with negative-sentinel pointer relocation in `ab_tool.py` and consistent glossary naming) so revisiting the Annex after event 406 displays the proper follow-up dialogue instead of replaying earlier pre-event text.

---

## Controls & Hotkeys

| Input | Action |
| --- | --- |
| `Left Click` / `Space` / `Z` / `Enter` | Advance dialogue / confirm choice |
| `Right Click` / `Esc` / `M` | Open in-game menu / cancel |
| `F1` | Open / close **Options & QoL Menu** |
| `Ctrl` (hold) | Fast-skip text (Read Only or All, per F1 setting) |
| `Tab` | Toggle continuous skip lock |
| `Mouse Wheel Up` / `B` / `PageUp` | Open **Dialogue Backlog** |
| `T` | Toggle top-of-screen **Translator Notes** |
| `F9` | Toggle Smooth (Linear) / Crisp (Nearest) scaling filter |
| `F11` / `Alt+Enter` | Toggle fullscreen |
| `F12` | Save PNG screenshot to `runtime/.dividead/screenshots/` |

---

## Building From Your Own Game Files

### 1. Prerequisites (Linux)

Install the build toolchain, SDL2 development libraries, Python packages (for English campus map generation), and optional media converters (`ffmpeg` + `timidity` to convert `.AVI` videos and `.MID` BGM):

```bash
# Debian / Ubuntu
sudo apt install -y build-essential pkg-config \
    libsdl2-dev libsdl2-ttf-dev libsdl2-mixer-dev libsdl2-image-dev \
    python3 python3-pil python3-opencv \
    ffmpeg timidity

# Recommended for crisp CJK kanji in Translator Notes:
sudo apt install -y fonts-noto-cjk
```

### 2. Place Your Original Game Files

Copy your legally owned Divi-Dead PC files into `./raw/` (or keep them anywhere on disk and pass `--game-dir /path/to/DiviDead`):

- **Required:**
  - `SG.DL1` — Japanese Download Edition script & graphics archive
- **Recommended / Optional:**
  - `WV.DL1` — Voice acting archive
  - `SG_EN.DL1` — Himeya Soft English archive *(optional: enables the 14 uncensored CGs)*
  - `MID/*.MID` *(or pre-converted `OGG/*.MID.OGG`)* — Background music
  - `CS_ROGO.AVI` & `OPEN_EN.AVI` *(or `OPEN.AVI` / `.MPG`)* — Logo & opening movie

### 3. Build Everything (One Command)

```bash
python3 scripts/build_release.py
```

Or point directly at your game directory anywhere on disk:

```bash
python3 scripts/build_release.py --game-dir /path/to/your/DiviDead
```

The builder uses strictly relative paths and automatically:
1. Unpacks your JP `SG.DL1` (and optional `SG_EN.DL1`) into `work/`
2. Generates the 4 localized English campus maps (`M_A1.BMP`–`M_B2.BMP`)
3. Compiles all 450 translated `.AB` scripts + bugfixes + pointer verification into `out/SG.DL1` and `runtime/SG.DL1`
4. Emits exact post-relocation `runtime/tl_notes.tsv`
5. Links/copies `WV.DL1`, converts `.AVI` movies to MPEG-1, and converts `.MID` BGM to `.MID.OGG`
6. Compiles the native Linux SDL2 binary `./build/dividead`

*(Useful flags: `--copy` to copy `WV.DL1` instead of relative-symlinking, `--skip-maps`, `--skip-media`, `--skip-engine`, `--jp-sg PATH`, `--en-sg PATH`.)*

### 4. Play!

```bash
./play.sh
```

Saves, read history, picked-choice history, QoL config, and screenshots are stored cleanly inside `runtime/.dividead/`.

---

## Repository Structure

| Path | Description |
| --- | --- |
| `engine/` | Native Linux SDL2 engine source (`src/`, `include/`, `Makefile`) |
| `translation/` | Clean English translation blocks (`blocks/B001.tsv`–`B160.tsv`), `block_map.json`, `glossary.json`, and `tm.tsv` |
| `scripts/build_release.py` | Portable one-command user builder (unpack, maps, patch, media, engine) |
| `scripts/ab_tool.py` | `.AB` script disassembler, pointer-relocating reassembler, verifier, and EN bugfix injector |
| `scripts/dl1_tool.py` | C's Ware `.DL1` archive unpacker, repacker, and LZSS decompressor |
| `scripts/build_english_maps.py` | Localized English campus map generator (`M_A1`–`M_B2`) with automatic font fallback & hitbox assertions |
| `scripts/tl_engine.py` | Full translation pipeline & strict automated QA validator |
| `scripts/diff_assets.py` | Asset & bytecode comparison utility between JP and EN `SG.DL1` |
| `play.sh` | Portable launcher script |
| `docs/screenshots/` | Spoiler-free screenshots of the running Linux SDL2 build |

---

## Credits & Acknowledgments

- **C's Ware (1998)** — Original *Divi-Dead* visual novel.
- **soywiz**, **gameblabla** (`divi-dead`), and **VienDesu! Porting Team** (`Divi-Dead_Android`) — Open-source C/SDL Divi-Dead engine foundation.
- **Dominic Szablewski (`phoboslab/pl_mpeg`)** — Single-header MPEG-1 + MP2 decoder.
- **vn-tools** — C's Ware `.DL1` archive format reference.
