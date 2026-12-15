#!/usr/bin/env python3
"""Generate clean English campus map BMPs (M_A1, M_A2, M_B1, M_B2) from JP originals.

Erases Japanese text cleanly using JP M_*1 vs M_*2 color-diff masks + tight pencil masks,
then multiply-blends crisp handwritten-style English labels onto the notebook paper.
Asserts zero overlap between clickable hitboxes and 100% containment of every blue/red
clickable label inside its corresponding hitbox.
"""

from __future__ import annotations

import argparse
import io
import os
import sys
from pathlib import Path

import cv2
import numpy as np
from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "scripts"))
import dl1_tool  # noqa: E402

JP_DIR = ROOT / "work" / "jp_sg"
OUT_DIR = ROOT / "work" / "map_en"

CLICK_FONT_CANDIDATES = [
    "/usr/share/fonts/truetype/msttcorefonts/Comic_Sans_MS_Bold.ttf",
    "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
    "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
    "/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf",
    "/usr/share/fonts/truetype/freefont/FreeSansBold.ttf",
    str(ROOT / "engine" / "src" / "RES" / "LiberationMono.ttf"),
]

PENCIL_FONT_CANDIDATES = [
    "/usr/share/fonts/truetype/msttcorefonts/Comic_Sans_MS.ttf",
    "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
    "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
    "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
    "/usr/share/fonts/truetype/freefont/FreeSans.ttf",
    str(ROOT / "engine" / "src" / "RES" / "LiberationMono.ttf"),
]


def find_font(candidates: list[str]) -> str:
    for p in candidates:
        if os.path.isfile(p):
            return p
    raise FileNotFoundError(f"No suitable TTF font found. Checked: {candidates}")


FONT_CLICK = find_font(CLICK_FONT_CANDIDATES)
FONT_PENCIL = find_font(PENCIL_FONT_CANDIDATES)

# Original JP MAP_OPTION rects -> English hitbox overrides (x1, y1, x2, y2).
# Keep in sync with map_rect_override() in engine/src/input.c.
CLICKABLE_LABELS = [
    # (name, jp_rect, en_rect, lines, font_size, center_xy, angle_deg)
    ("Girls' Dorm",   (114, 42, 167, 78),  (108, 38, 177, 92),  ["Girls'", "Dorm"],    12, (143, 64),  30),
    ("Promenade",     (182, 117, 237, 135),(180, 114, 249, 134),["Promenade"],         12, (214, 124),  0),
    ("W.C.",          (108, 147, 137, 183),(103, 149, 143, 178),["W.C."],              14, (122, 163), 12),
    ("Boys' Dorm",    (75, 187, 98, 232),  (65, 188, 108, 230), ["Boys'", "Dorm"],     12, (86, 208),   0),
    ("2nd Ground",    (237, 136, 297, 155),(237, 136, 300, 157),["2nd Ground"],        10, (268, 147),  0),
    ("Gymnasium",     (258, 171, 297, 187),(243, 169, 304, 188),["Gymnasium"],         10, (273, 178),  0),
    ("Sports Ground", (144, 227, 223, 249),(134, 225, 233, 252),["Sports Ground"],     13, (184, 238),  0),
    ("Main Bldg.",    (275, 202, 321, 221),(274, 202, 322, 246),["Main", "Bldg."],     11, (298, 220),  0),
    ("Cafeteria",     (334, 202, 363, 220),(324, 200, 378, 220),["Cafeteria"],         11, (351, 210),  0),
    ("2nd Bldg.",     (332, 222, 350, 269),(324, 224, 362, 264),["2nd", "Bldg."],      12, (343, 244),  0),
    ("Library",       (305, 279, 343, 315),(296, 274, 353, 324),["Library"],           13, (325, 299), 42),
    ("Mansion",       (503, 51, 541, 71),  (491, 50, 553, 74),  ["Mansion"],           13, (522, 62),   0),
]

# Non-clickable graphite pencil annotations on M_A (and shared on M_B except top-center Forest)
PENCIL_LABELS_COMMON = [
    # (lines, font_size, center_xy, angle_deg)
    (["Forest"],                  10, (93, 114),   0),
    (["Forest"],                  10, (32, 183),   0),
    (["Forest"],                  10, (79, 265),   0),
    (["Forest"],                  10, (386, 316),  0),
    (["Fence"],                    9, (46, 222),   0),
    (["Benches", "& stuff"],       8, (169, 169),  0),
    (["Indoor", "Pool"],           9, (318, 143),  0),
    (["Janitor"],                  8, (323, 180),  0),
    (["Drop-off"],                 9, (439, 181),  0),
    (["Track"],                    9, (253, 232), 90),
    (["Pond"],                     9, (377, 231),  0),
    (["Rotary"],                   8, (294, 261),  0),
    (["Tree-lined Road"],          8, (197, 287),  0),
    (["Baseball", "Field"],       10, (171, 326),  0),
    (["Parking", "Lot"],           9, (283, 325),  0),
    (["Main", "Gate"],             8, (117, 333),  0),
    (["Highway"],                  8, (75, 335), -44),
]

PENCIL_LABELS_A_ONLY = [
    (["Forest"],                  10, (265, 74),   0),
]

PENCIL_LABELS_B_ONLY = [
    (["Forest"],                   9, (263, 72),   0),
    (["Gap in fence", "around here"], 8, (314, 80), 8),
    (["Storage"],                 10, (488, 128),  0),
]

# Tight erase boxes for Japanese pencil text (x1, y1, x2, y2, local_thresh)
ERASE_PENCIL_COMMON = [
    (84, 102, 104, 127, 22),   # upper-left 森
    (22, 171, 42, 195, 22),    # far-left 森
    (68, 254, 90, 277, 22),    # lower-left 森
    (376, 304, 396, 328, 22),  # bottom-right 森
    (37, 212, 57, 232, 20),    # さく
    (147, 155, 188, 182, 18),  # ベンチとか、ある
    (304, 134, 332, 152, 18),  # 室内プール
    (303, 173, 337, 187, 16),  # 用務員室
    (409, 173, 471, 192, 18),  # 高さあり。
    (247, 213, 259, 251, 18),  # トラック
    (368, 222, 386, 239, 18),  # 池
    (281, 256, 307, 269, 18),  # ロータリー (above inner arc)
    (171, 283, 222, 293, 16),  # 並木道 (inside road lines)
    (144, 314, 197, 338, 18),  # 野球場
    (273, 303, 293, 349, 18),  # 駐車場
    (103, 323, 128, 340, 18),  # 正門
    (67, 321, 88, 343, 24),    # 国道
]

ERASE_PENCIL_A_ONLY = [
    (255, 62, 275, 86, 22),    # top-center 森
]

ERASE_PENCIL_B_ONLY = [
    (254, 65, 274, 83, 20),    # top-center 森
    (269, 68, 355, 92, 18),    # この辺に抜け穴
    (468, 118, 505, 138, 22),  # 倉庫
]


def load_jp_bmp(stem: str) -> np.ndarray:
    raw = (JP_DIR / f"{stem}.BMP").read_bytes()
    dec = dl1_tool.lz_decompress(raw) if raw[:2] == b"LZ" else raw
    pil = Image.open(io.BytesIO(dec)).convert("RGB")
    return cv2.cvtColor(np.array(pil), cv2.COLOR_RGB2BGR)


def build_clean_base(stem1: str, stem2: str, pencil_boxes: list[tuple[int, int, int, int, int]]) -> np.ndarray:
    im1 = load_jp_bmp(stem1)
    im2 = load_jp_bmp(stem2)

    # Exact blue/red clickable text mask
    diff = np.abs(im1.astype(np.int16) - im2.astype(np.int16)).max(axis=2)
    mask_click = (diff > 28).astype(np.uint8) * 255
    mask_click = cv2.dilate(mask_click, cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (3, 3)), iterations=1)

    # Local-median pencil ink mask
    gray = cv2.cvtColor(im1, cv2.COLOR_BGR2GRAY)
    mask_pencil = np.zeros_like(gray)
    for x1, y1, x2, y2, thresh in pencil_boxes:
        roi = gray[y1:y2, x1:x2]
        med = float(np.median(roi))
        ink = (roi < (med - thresh)).astype(np.uint8) * 255
        mask_pencil[y1:y2, x1:x2] = np.maximum(mask_pencil[y1:y2, x1:x2], ink)
    mask_pencil = cv2.dilate(mask_pencil, cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (3, 3)), iterations=1)

    full_mask = np.maximum(mask_click, mask_pencil)
    clean_bgr = cv2.inpaint(im1, full_mask, 3, cv2.INPAINT_TELEA)
    return cv2.cvtColor(clean_bgr, cv2.COLOR_BGR2RGB)


def render_text_layer(
    size: tuple[int, int],
    lines: list[str],
    font_path: str,
    font_size: int,
    center_xy: tuple[int, int],
    angle_deg: float,
) -> np.ndarray:
    """Render anti-aliased alpha mask (0..255 float32) at 2x supersampling then downsample."""
    w, h = size
    scale = 2
    font = ImageFont.truetype(font_path, font_size * scale)

    # Measure multiline block
    dummy = ImageDraw.Draw(Image.new("L", (1, 1), 0))
    line_boxes = [dummy.textbbox((0, 0), ln, font=font) for ln in lines]
    line_ws = [b[2] - b[0] for b in line_boxes]
    line_hs = [b[3] - b[1] for b in line_boxes]
    spacing = int(round(font_size * scale * 0.16))
    blk_w = max(line_ws) + 20
    blk_h = sum(line_hs) + spacing * (len(lines) - 1) + 20

    patch = Image.new("L", (blk_w, blk_h), 0)
    dr = ImageDraw.Draw(patch)
    y = 10
    for ln, box, lw, lh in zip(lines, line_boxes, line_ws, line_hs):
        x = (blk_w - lw) // 2 - box[0]
        dr.text((x, y - box[1]), ln, fill=255, font=font)
        y += lh + spacing

    if angle_deg != 0:
        patch = patch.rotate(angle_deg, resample=Image.Resampling.BICUBIC, expand=True)

    # Downsample 2x for crisp anti-aliasing
    dw = max(1, (patch.width + 1) // scale)
    dh = max(1, (patch.height + 1) // scale)
    patch = patch.resize((dw, dh), Image.Resampling.LANCZOS)

    canvas = Image.new("L", (w, h), 0)
    cx, cy = center_xy
    canvas.paste(patch, (cx - dw // 2, cy - dh // 2))
    return np.array(canvas, dtype=np.float32) / 255.0


def apply_ink_multiply(img_rgb: np.ndarray, alpha: np.ndarray, color_rgb: tuple[int, int, int], strength: float = 0.94, halo_alpha: float = 0.0) -> np.ndarray:
    """Multiply-blend ink onto paper so paper texture and creases remain visible.
    Optionally adds a subtle paper-lightening halo right behind ink for readability over dark walls.
    """
    out = img_rgb.astype(np.float32) / 255.0
    if halo_alpha > 0.0:
        dil = cv2.dilate((alpha * 255).astype(np.uint8), cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (3, 3)), iterations=1)
        halo = (dil.astype(np.float32) / 255.0)[..., None] * halo_alpha
        # Gently lift dark background lines right behind the letter strokes toward paper tone
        paper_tint = np.array([0.82, 0.82, 0.83], dtype=np.float32)
        out = out * (1.0 - halo) + np.maximum(out, paper_tint) * halo

    a = np.clip(alpha * strength, 0.0, 1.0)[..., None]
    ink = np.array(color_rgb, dtype=np.float32) / 255.0
    # Blend between multiply (preserves creases) and direct pigment (keeps blue/red vibrant over dark lines)
    multiplied = out * ink
    blended_ink = 0.45 * multiplied + 0.55 * ink
    res = out * (1.0 - a) + blended_ink * a
    return np.clip(res * 255.0, 0, 255).astype(np.uint8)


def check_hitboxes_disjoint(items) -> None:
    for i in range(len(items)):
        n1, _, (ax1, ay1, ax2, ay2), *_ = items[i]
        for j in range(i + 1, len(items)):
            n2, _, (bx1, by1, bx2, by2), *_ = items[j]
            if ax1 < bx2 and ax2 > bx1 and ay1 < by2 and ay2 > by1:
                raise AssertionError(f"Hitbox overlap between {n1} {(ax1,ay1,ax2,ay2)} and {n2} {(bx1,by1,bx2,by2)}")


def build_map_pair(is_map_b: bool) -> None:
    stem1 = "M_B1" if is_map_b else "M_A1"
    stem2 = "M_B2" if is_map_b else "M_A2"

    erase_boxes = ERASE_PENCIL_COMMON + (ERASE_PENCIL_B_ONLY if is_map_b else ERASE_PENCIL_A_ONLY)
    base = build_clean_base(stem1, stem2, erase_boxes)
    h, w = base.shape[:2]

    # Draw non-clickable graphite pencil annotations onto shared base
    pencil_labels = PENCIL_LABELS_COMMON + (PENCIL_LABELS_B_ONLY if is_map_b else PENCIL_LABELS_A_ONLY)
    for lines, fsize, center, ang in pencil_labels:
        alpha = render_text_layer((w, h), lines, FONT_PENCIL, fsize, center, ang)
        base = apply_ink_multiply(base, alpha, (56, 56, 60), strength=0.86, halo_alpha=0.22)

    img_off = base.copy()
    img_on = base.copy()

    active_clickables = CLICKABLE_LABELS if is_map_b else CLICKABLE_LABELS[:11]
    check_hitboxes_disjoint(active_clickables)

    BLUE_INK = (20, 38, 178)
    RED_INK = (220, 22, 22)

    for name, jp_rect, en_rect, lines, fsize, center, ang in active_clickables:
        x1, y1, x2, y2 = en_rect
        alpha = None
        for try_size in range(fsize, 6, -1):
            cand = render_text_layer((w, h), lines, FONT_CLICK, try_size, center, ang)
            ys, xs = np.where(cand > 0.08)
            if len(xs) == 0:
                continue
            min_x, max_x, min_y, max_y = int(xs.min()), int(xs.max()), int(ys.min()), int(ys.max())
            if min_x >= x1 and max_x < x2 and min_y >= y1 and max_y < y2:
                alpha = cand
                break
        if alpha is None:
            raise AssertionError(
                f"Label '{name}' could not fit inside hitbox {en_rect} using font {FONT_CLICK}"
            )
        img_off = apply_ink_multiply(img_off, alpha, BLUE_INK, strength=0.96, halo_alpha=0.45)
        img_on = apply_ink_multiply(img_on, alpha, RED_INK, strength=0.98, halo_alpha=0.45)

    OUT_DIR.mkdir(parents=True, exist_ok=True)
    # Save uncompressed 24-bit BMPs (natively loaded by SDL_image IMG_LoadBMP_RW via VFS_LOAD)
    Image.fromarray(img_off).save(OUT_DIR / f"{stem1}.BMP", format="BMP")
    Image.fromarray(img_on).save(OUT_DIR / f"{stem2}.BMP", format="BMP")
    print(f"[OK] Built {stem1}.BMP & {stem2}.BMP ({len(active_clickables)} clickable labels, 0 overlaps, 100% contained)")


def main() -> None:
    global JP_DIR, OUT_DIR
    parser = argparse.ArgumentParser(description="Build localized English campus map BMPs from JP SG.DL1 assets.")
    parser.add_argument("--jp-dir", type=Path, default=JP_DIR, help="Directory with unpacked JP M_*.BMP files")
    parser.add_argument("--out-dir", type=Path, default=OUT_DIR, help="Output directory for localized M_*.BMP files")
    args = parser.parse_args()
    JP_DIR = args.jp_dir
    OUT_DIR = args.out_dir
    build_map_pair(is_map_b=False)
    build_map_pair(is_map_b=True)


if __name__ == "__main__":
    main()
