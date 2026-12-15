#!/usr/bin/env python3
"""Portable one-command builder for Divi-Dead English Retranslation + Native Linux SDL2 Engine.

Reads only your locally supplied original Divi-Dead files (never bundled in this repo)
together with the clean English translation data in translation/, then builds:
  - runtime/SG.DL1       (450 translated .AB scripts + 2 EN bugfixes + 4 English maps + optional 14 uncensored CGs)
  - runtime/tl_notes.tsv (exact post-relocation Translator Note byte offsets)
  - runtime/WV.DL1       (voice archive linked/copied from your game install)
  - runtime/CS_ROGO.MPG & runtime/OPEN.MPG (converted from .AVI via ffmpeg when needed)
  - runtime/OGG/*.MID.OGG (converted from MID/*.MID via timidity/fluidsynth + ffmpeg when needed)
  - build/dividead       (native Linux SDL2 engine binary)
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
from collections import defaultdict
from pathlib import Path
from typing import Dict, List, Optional, Set, Tuple

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "scripts"))
import ab_tool  # noqa: E402
import dl1_tool  # noqa: E402
import tl_engine  # noqa: E402

TRANSLATION_DIR = ROOT / "translation"
WORK_DIR = ROOT / "work"
OUT_DIR = ROOT / "out"
RUNTIME_DIR = ROOT / "runtime"

UNCENSORED_CGS = list(tl_engine.UNCENSORED_CGS)


def find_file_ci(search_dir: Path, names: List[str]) -> Optional[Path]:
    """Find the first matching filename (case-insensitive) under search_dir."""
    if not search_dir.exists():
        return None
    wanted = [n.upper() for n in names]
    by_upper: Dict[str, List[Path]] = defaultdict(list)
    for p in search_dir.rglob("*"):
        if p.is_file():
            by_upper[p.name.upper()].append(p)
    for w in wanted:
        if by_upper.get(w):
            return sorted(by_upper[w])[0]
    return None


def find_dir_ci(search_dir: Path, names: List[str]) -> Optional[Path]:
    if not search_dir.exists():
        return None
    wanted = [n.upper() for n in names]
    by_upper: Dict[str, List[Path]] = defaultdict(list)
    for p in search_dir.rglob("*"):
        if p.is_dir():
            by_upper[p.name.upper()].append(p)
    for w in wanted:
        if by_upper.get(w):
            return sorted(by_upper[w])[0]
    return None


def load_tm_file(path: Path) -> Dict[str, str]:
    tm: Dict[str, str] = {}
    if not path.exists():
        return tm
    for line in path.read_text(encoding="utf-8").splitlines():
        if not line or line.startswith("#"):
            continue
        parts = line.split("\t")
        if len(parts) >= 4:
            src, en = parts[2], parts[3].rstrip("\r\n")
        elif len(parts) == 3:
            src, en = parts[1], parts[2].rstrip("\r\n")
        else:
            continue
        if en.strip():
            tm[src] = en
    return tm


def link_or_copy(src: Path, dst: Path, copy_mode: bool) -> None:
    dst.parent.mkdir(parents=True, exist_ok=True)
    if dst.exists() or dst.is_symlink():
        if dst.resolve() == src.resolve():
            # Replace absolute symlinks with portable relative symlinks if inside ROOT
            if dst.is_symlink() and not copy_mode:
                try:
                    rel = os.path.relpath(src.resolve(), dst.parent.resolve())
                    dst.unlink()
                    dst.symlink_to(rel)
                except ValueError:
                    pass
            return
        dst.unlink()
    if copy_mode:
        shutil.copy2(src, dst)
    else:
        try:
            rel = os.path.relpath(src.resolve(), dst.parent.resolve())
            dst.symlink_to(rel)
        except ValueError:
            shutil.copy2(src, dst)


def convert_video_to_mpg(src: Path, dst: Path, is_logo: bool = False) -> bool:
    if dst.exists() and dst.stat().st_size > 0:
        return True
    if src.suffix.upper() == ".MPG":
        shutil.copy2(src, dst)
        return True
    ffmpeg = shutil.which("ffmpeg")
    if not ffmpeg:
        print(f"[WARN] ffmpeg not found — cannot convert {src.name} -> {dst.name}")
        return False
    cmd = [
        ffmpeg, "-y", "-hide_banner", "-loglevel", "error",
        "-i", str(src),
        "-c:v", "mpeg1video",
        "-b:v", "1150k" if is_logo else "1800k",
        "-r", "30",
        "-pix_fmt", "yuv420p",
        "-c:a", "mp2",
        "-ar", "44100",
        "-b:a", "192k",
        "-f", "mpeg",
        str(dst),
    ]
    print(f"[VIDEO] Converting {src.name} -> {dst.relative_to(ROOT)} ...")
    subprocess.run(cmd, check=True)
    return True


def convert_midis_to_ogg(game_dir: Path, ogg_out_dir: Path) -> None:
    ogg_out_dir.mkdir(parents=True, exist_ok=True)

    # 1. Copy pre-converted OGG/*.MID.OGG if already supplied
    src_ogg_dir = find_dir_ci(game_dir, ["OGG"])
    if src_ogg_dir:
        for p in sorted(src_ogg_dir.iterdir()):
            if p.is_file() and p.name.upper().endswith(".OGG"):
                dst = ogg_out_dir / p.name.upper()
                if not dst.exists():
                    shutil.copy2(p, dst)

    # 2. Convert any remaining MID/*.MID files
    mid_dir = find_dir_ci(game_dir, ["MID", "MIDI"])
    if not mid_dir:
        return
    mids = sorted(p for p in mid_dir.iterdir() if p.is_file() and p.suffix.upper() == ".MID")
    missing = [m for m in mids if not (ogg_out_dir / f"{m.name.upper()}.OGG").exists()]
    if not missing:
        print(f"[AUDIO] All {len(mids)} BGM tracks already present in {ogg_out_dir.relative_to(ROOT)}/")
        return

    timidity = shutil.which("timidity")
    ffmpeg = shutil.which("ffmpeg")
    if not (timidity and ffmpeg):
        print(
            f"[WARN] {len(missing)} MIDI tracks need conversion to OGG, but timidity and/or ffmpeg is missing.\n"
            f"       Install them (e.g. `sudo apt install timidity ffmpeg`) and re-run build_release.py."
        )
        return

    print(f"[AUDIO] Converting {len(missing)} MIDI track(s) -> {ogg_out_dir.relative_to(ROOT)}/ ...")
    for mid in missing:
        out_ogg = ogg_out_dir / f"{mid.name.upper()}.OGG"
        wav_tmp = ogg_out_dir / f".tmp_{mid.stem}.wav"
        try:
            subprocess.run(
                [timidity, "-Ow", "-o", str(wav_tmp), str(mid)],
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
                check=True,
            )
            subprocess.run(
                [
                    ffmpeg, "-y", "-hide_banner", "-loglevel", "error",
                    "-i", str(wav_tmp),
                    "-ar", "44100", "-ac", "2",
                    "-c:a", "libvorbis", "-q:a", "5",
                    str(out_ogg),
                ],
                check=True,
            )
        finally:
            if wav_tmp.exists():
                wav_tmp.unlink()
    print(f"[AUDIO] Converted {len(missing)} BGM track(s).")


def compile_sg_dl1(
    jp_sg_path: Path,
    en_sg_path: Optional[Path],
    jp_unpack_dir: Path,
    en_unpack_dir: Path,
    map_en_dir: Path,
    skip_maps: bool,
    force_unpack: bool,
) -> None:
    # 1. Unpack JP SG.DL1
    if force_unpack or not (jp_unpack_dir / "AASTART.AB").exists():
        print(f"[UNPACK] Extracting JP archive: {jp_sg_path} -> {jp_unpack_dir.relative_to(ROOT)}/")
        dl1_tool.extract_dl1(jp_sg_path, jp_unpack_dir)
    else:
        print(f"[UNPACK] Using existing unpacked JP assets in {jp_unpack_dir.relative_to(ROOT)}/")

    # 2. Unpack optional EN SG_EN.DL1 for 14 uncensored CGs
    has_en_cgs = False
    if en_sg_path and en_sg_path.exists():
        if force_unpack or not all((en_unpack_dir / cg).exists() for cg in UNCENSORED_CGS):
            print(f"[UNPACK] Extracting EN archive (for 14 uncensored CGs): {en_sg_path}")
            dl1_tool.extract_dl1(en_sg_path, en_unpack_dir)
        has_en_cgs = all((en_unpack_dir / cg).exists() for cg in UNCENSORED_CGS)
    elif all((en_unpack_dir / cg).exists() for cg in UNCENSORED_CGS):
        has_en_cgs = True

    if not has_en_cgs:
        print("[INFO] SG_EN.DL1 not found — skipping optional 14 uncensored CG swap (JP CGs will be kept).")

    # 3. Generate localized English campus maps (M_A1..M_B2) from JP originals
    english_maps = 0
    if not skip_maps:
        try:
            subprocess.run(
                [
                    sys.executable,
                    str(ROOT / "scripts" / "build_english_maps.py"),
                    "--jp-dir", str(jp_unpack_dir),
                    "--out-dir", str(map_en_dir),
                ],
                check=True,
            )
        except Exception as exc:
            print(
                f"[WARN] Could not generate English campus maps ({exc}).\n"
                f"       Install Pillow + OpenCV (`pip install pillow opencv-python`) or re-run with --skip-maps."
            )

    # 4. Load clean translation data from translation/
    block_map = json.loads((TRANSLATION_DIR / "block_map.json").read_text(encoding="utf-8"))
    glossary = json.loads((TRANSLATION_DIR / "glossary.json").read_text(encoding="utf-8"))
    speaker_map = glossary.get("speakers", {})
    tm = load_tm_file(TRANSLATION_DIR / "tm.tsv")

    script_tl: Dict[str, Dict[int, str]] = defaultdict(dict)
    script_notes: Dict[str, Dict[int, str]] = defaultdict(dict)

    blocks_dir = TRANSLATION_DIR / "blocks"
    for bid, items in sorted(block_map["blocks"].items()):
        tsv_path = blocks_dir / f"{bid}.tsv"
        if not tsv_path.exists():
            raise FileNotFoundError(f"Missing translation block file: {tsv_path}")
        tls, notes = tl_engine.parse_block_output(tsv_path)
        for gid, stem, ti in items:
            if gid not in tls:
                raise RuntimeError(f"Missing translation for {bid}#{gid} ({stem}[{ti}])")
            script_tl[stem][ti] = tls[gid]
            if gid in notes:
                script_notes[stem][ti] = notes[gid]

    # 5. Patch all 450 text .AB scripts + EN bugfixes (F888_2.AB & F28_41.AB)
    overrides: Dict[str, bytes] = {}
    all_tl_note_rows: List[Tuple[str, int, str]] = []
    compiled_scripts = 0
    total_replaced = 0
    total_split_boxes = 0
    total_ptrs_verified = 0

    def compile_one(stem: str, source_stem: str) -> None:
        nonlocal compiled_scripts, total_replaced, total_split_boxes, total_ptrs_verified
        jp_ab = jp_unpack_dir / f"{stem}.AB"
        raw = jp_ab.read_bytes()
        insns, bad = ab_tool.parse_ab(raw)
        if bad:
            raise RuntimeError(f"Bad pointers in source {jp_ab}: {bad}")

        tl_map = script_tl.get(source_stem, {})
        note_map = script_notes.get(source_stem, {})

        replacements = {}
        replaced_here = 0
        splits_here = 0
        t_idx = 0
        text_insn_indices: List[int] = []

        for idx, ins in enumerate(insns):
            if "T" not in ins.arg_specs:
                continue
            text_insn_indices.append(idx)
            src = ins.args[-1].decode("cp932", errors="replace")

            if not src.strip():
                en = ""
            elif tl_engine.is_pure_punctuation(src):
                en = tl_engine.render_pure_punctuation(src, speaker_map)
            elif t_idx in tl_map:
                en = tl_map[t_idx]
            elif src in tm:
                en = tm[src]
            else:
                raise RuntimeError(f"Untranslated string in {stem}.AB text_index={t_idx}: {src!r}")

            if en == "":
                replacements[idx] = b""
            else:
                norm = ab_tool.normalize_english_ascii(en)
                if ins.opcode == 0x00 and ab_tool.measure_text_lines(norm) > ab_tool.TEXT_BOX_MAX_LINES:
                    chunks = ab_tool.split_text_for_box(norm)
                    replacements[idx] = [ab_tool.encode_english_text(c, quotes_as_at=True) for c in chunks]
                    splits_here += len(chunks) - 1
                else:
                    replacements[idx] = ab_tool.encode_english_text(norm, quotes_as_at=True)
            replaced_here += 1
            t_idx += 1

        insertions = ab_tool.get_known_en_bugfix_insertions(f"{stem}.AB", insns)
        rebuilt, new_offsets, orig_idx_to_new_off = ab_tool.reassemble_ab_with_map(
            insns, replacements, len(raw), insertions=insertions
        )
        ptrs = ab_tool.verify_rebuilt_ab(insns, len(raw), rebuilt, new_offsets)
        overrides[f"{stem}.AB"] = rebuilt

        for ti, note_txt in sorted(note_map.items()):
            insn_idx = text_insn_indices[ti]
            new_off = orig_idx_to_new_off[insn_idx]
            all_tl_note_rows.append((stem, new_off, note_txt))

        compiled_scripts += 1
        total_replaced += replaced_here
        total_split_boxes += splits_here
        total_ptrs_verified += ptrs

    for stem in block_map["canonical_scripts"]:
        compile_one(stem, stem)
    for dup_stem, canon_stem in block_map["duplicate_scripts"].items():
        compile_one(dup_stem, canon_stem)

    if has_en_cgs:
        for cg in UNCENSORED_CGS:
            overrides[cg] = (en_unpack_dir / cg).read_bytes()

    for map_name in ("M_A1.BMP", "M_A2.BMP", "M_B1.BMP", "M_B2.BMP"):
        mp = map_en_dir / map_name
        if mp.exists():
            overrides[map_name] = mp.read_bytes()
            english_maps += 1

    OUT_DIR.mkdir(parents=True, exist_ok=True)
    RUNTIME_DIR.mkdir(parents=True, exist_ok=True)
    out_dl1 = OUT_DIR / "SG.DL1"
    dl1_tool.repack_dl1(jp_sg_path, overrides, out_dl1)
    shutil.copy2(out_dl1, RUNTIME_DIR / "SG.DL1")

    # Emit runtime/tl_notes.tsv
    tl_lines = [
        "# Divi-Dead Translator Notes (auto-generated with exact post-relocation byte offsets)",
        "# Format: SCRIPT_NAME<TAB>OFFSET<TAB>NOTE_TEXT",
    ]
    for stem, off, txt in sorted(all_tl_note_rows, key=lambda r: (r[0], r[1])):
        tl_lines.append(f"{stem}\t0x{off:04x}\t{txt}")
    (RUNTIME_DIR / "tl_notes.tsv").write_text("\n".join(tl_lines) + "\n", encoding="utf-8")

    # Verify packed archive
    entries = dl1_tool.read_dl1_index(out_dl1)
    assert len(entries) == 966, f"Expected 966 entries in SG.DL1, got {len(entries)}"
    by_name = {e["name"].upper(): e for e in entries}
    with open(out_dl1, "rb") as f:
        for name, expected_bytes in overrides.items():
            ent = by_name[name.upper()]
            f.seek(ent["offset"])
            blob = f.read(ent["size"])
            assert blob == expected_bytes, f"Byte mismatch in SG.DL1 for {name}"
            if name.upper().endswith(".AB"):
                _, bad = ab_tool.parse_ab(blob)
                assert not bad, f"Bad pointers in packed {name}: {bad}"

    print(
        f"[OK] Compiled & verified {out_dl1.relative_to(ROOT)} + runtime/SG.DL1\n"
        f"     Scripts patched:  {compiled_scripts}\n"
        f"     Strings replaced: {total_replaced:,} (+{total_split_boxes} multi-box splits)\n"
        f"     Pointers checked: {total_ptrs_verified:,} (0 bad)\n"
        f"     Uncensored CGs:   {len(UNCENSORED_CGS) if has_en_cgs else 0}\n"
        f"     English maps:     {english_maps}\n"
        f"     TL Notes emitted: {len(all_tl_note_rows)}"
    )


def main() -> None:
    parser = argparse.ArgumentParser(
        description="Build the playable Divi-Dead English Retranslation runtime from your own game files."
    )
    parser.add_argument(
        "--game-dir",
        type=Path,
        default=ROOT / "raw",
        help="Directory containing your original Divi-Dead files (default: ./raw)",
    )
    parser.add_argument("--jp-sg", type=Path, default=None, help="Explicit path to Japanese SG.DL1")
    parser.add_argument("--en-sg", type=Path, default=None, help="Explicit path to English SG_EN.DL1 (optional, for 14 uncensored CGs)")
    parser.add_argument("--copy", action="store_true", help="Copy WV.DL1 instead of creating a relative symlink")
    parser.add_argument("--force-unpack", action="store_true", help="Force re-unpacking SG.DL1 / SG_EN.DL1")
    parser.add_argument("--skip-maps", action="store_true", help="Skip English campus map generation")
    parser.add_argument("--skip-media", action="store_true", help="Skip video (.AVI->.MPG) and music (.MID->.OGG) setup")
    parser.add_argument("--skip-engine", action="store_true", help="Skip compiling the native Linux SDL2 engine")
    args = parser.parse_args()

    game_dir = args.game_dir.resolve()
    jp_sg = args.jp_sg.resolve() if args.jp_sg else find_file_ci(game_dir, ["SG.DL1"])
    if not jp_sg or not jp_sg.exists():
        print(
            f"[ERROR] Could not find Japanese SG.DL1 under {game_dir}.\n"
            f"        Place your legally owned Divi-Dead files in ./raw/ or pass --game-dir /path/to/DiviDead",
            file=sys.stderr,
        )
        sys.exit(1)

    en_sg = args.en_sg.resolve() if args.en_sg else find_file_ci(game_dir, ["SG_EN.DL1"])

    compile_sg_dl1(
        jp_sg_path=jp_sg,
        en_sg_path=en_sg,
        jp_unpack_dir=WORK_DIR / "jp_sg",
        en_unpack_dir=WORK_DIR / "en_sg",
        map_en_dir=WORK_DIR / "map_en",
        skip_maps=args.skip_maps,
        force_unpack=args.force_unpack,
    )

    # Link/copy WV.DL1 (voice archive)
    wv_dl1 = find_file_ci(game_dir, ["WV.DL1"])
    if wv_dl1:
        link_or_copy(wv_dl1, RUNTIME_DIR / "WV.DL1", copy_mode=args.copy)
        print(f"[OK] Voice archive ready: runtime/WV.DL1")
    else:
        print("[WARN] WV.DL1 not found — game will run without voice acting.")

    # Videos and BGM
    if not args.skip_media:
        logo_src = find_file_ci(game_dir, ["CS_ROGO.MPG", "CS_ROGO.AVI"])
        if logo_src:
            convert_video_to_mpg(logo_src, RUNTIME_DIR / "CS_ROGO.MPG", is_logo=True)
        open_src = find_file_ci(game_dir, ["OPEN_EN.MPG", "OPEN_EN.AVI", "OPEN.MPG", "OPEN.AVI"])
        if open_src:
            convert_video_to_mpg(open_src, RUNTIME_DIR / "OPEN.MPG", is_logo=False)
        convert_midis_to_ogg(game_dir, RUNTIME_DIR / "OGG")

    # Build native Linux SDL2 engine
    if not args.skip_engine:
        print("[BUILD] Compiling native Linux SDL2 engine (make -C engine)...")
        subprocess.run(["make", "-C", str(ROOT / "engine")], check=True)

    print("\nAll set! Launch the game with:\n  ./play.sh")


if __name__ == "__main__":
    main()
