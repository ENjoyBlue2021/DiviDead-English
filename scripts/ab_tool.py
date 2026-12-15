#!/usr/bin/env python3
"""Bytecode-aware parser, disassembler, string extractor, and relocator for Divi-Dead .AB scripts."""

import argparse
import json
import re
import struct
from dataclasses import dataclass
from pathlib import Path
from typing import Dict, List, Optional, Tuple, Union


# Opcode table derived from divi-dead script.c (all opcodes are uint16_t LE)
# Format specifiers:
#   'B'  = uint8
#   'H'  = uint16 LE
#   'I'  = uint32 LE (non-pointer)
#   'P'  = uint32 LE absolute offset into .AB buffer (MUST be relocated on size change!)
#   'S'  = null-terminated string (asset/script name, not translatable dialogue)
#   'T'  = null-terminated translatable text (TEXT / OPTION / SAVE_TITLE)
OPCODES = {
    0x00: ('TEXT',                ('T',)),
    0x01: ('OPTION',              ('P', 'T')),
    0x02: ('JUMP',                ('P',)),
    0x03: ('FLAG_SET_RANGE',      ('H', 'H', 'H')),
    0x04: ('FLAG_SET',            ('H', 'B', 'H')),
    0x06: ('OPTION_RESET',        ()),
    0x07: ('OPTION_SHOW',         ()),
    0x0A: ('OPTION_RESHOW',       ()),
    0x10: ('JUMP_IF',             ('H', 'B', 'H', 'P')),
    0x11: ('WAIT',                ('H',)),
    0x14: ('BUFFER_REPAINT',      ('H',)),
    0x16: ('IMAGE_MASK',          ('S',)),
    0x18: ('SCRIPT_CHANGE',       ('S',)),
    0x19: ('GAME_END',            ()),
    0x1E: ('FADE_OUT',            ()),
    0x1F: ('FADE_OUT_WHITE',      ()),
    0x26: ('MUSIC_PLAY',          ('S',)),
    0x28: ('MUSIC_STOP',          ()),
    0x2B: ('VOICE_PLAY',          ('S',)),
    0x30: ('CLIP',                ('H', 'H', 'H', 'H')),
    0x35: ('SOUND',               ('S',)),
    0x36: ('SOUND_STOP',          ()),
    0x37: ('MAP_IMAGES',          ('S', 'S')),
    0x38: ('MAP_OPTION_RESET',    ()),
    0x40: ('MAP_OPTION',          ('P', 'H', 'H', 'H', 'H')),
    0x41: ('MAP_OPTION_SHOW',     ()),
    0x46: ('BACKGROUND',          ('S',)),
    0x47: ('BACKGROUND_INNER',    ('S',)),
    0x4A: ('BUFFER_REPAINT_INNER',('H',)),
    0x4B: ('CHARACTER',           ('S',)),
    0x4C: ('TWO_CHARACTERS',      ('S', 'S')),
    0x4D: ('ANIMATION',           ()),
    0x4E: ('SCROLL_DOWN',         ()),
    0x4F: ('SCROLL_UP',           ()),
    0x50: ('SAVE_TITLE',          ('T',)),
}


@dataclass
class Instruction:
    offset: int
    end_offset: int
    opcode: int
    name: str
    arg_specs: Tuple[str, ...]
    args: List[object]  # ints for B/H/I/P, raw bytes (without trailing \x00) for S/T
    raw_override: Optional[bytes] = None  # for exact preservation of compiler-quirk bytes


def parse_ab(data: bytes) -> Tuple[List[Instruction], List[tuple]]:
    """Parse an entire .AB binary into Instructions.

    Returns (instructions, bad_pointer_targets).
    Raises ValueError if an unknown opcode or truncated operand is hit.
    """
    pos = 0
    n = len(data)
    insns: List[Instruction] = []

    while pos < n:
        if pos + 2 > n:
            raise ValueError(f'Truncated opcode at 0x{pos:x} (remaining {n - pos} bytes: {data[pos:].hex()})')
        start = pos
        op = struct.unpack_from('<H', data, pos)[0]
        pos += 2
        if op not in OPCODES:
            raise ValueError(f'Unknown opcode 0x{op:04x} at 0x{start:x} (context: {data[max(0,start-8):min(n,start+24)].hex()})')
        name, specs = OPCODES[op]
        # Known 1998 C's Ware script compiler quirk in F27_41.AB and F28_41.AB:
        # BACKGROUND_INNER (0x47) emits e.g. b'H_S4,0' or b'H_T3,0' WITHOUT a trailing NUL,
        # immediately followed by BUFFER_REPAINT_INNER (0x4A 0x00).
        if op == 0x47:
            comma_zero = data.find(b',0\x4a\x00', pos, min(n, pos + 16))
            nul = data.find(b'\x00', pos)
            if comma_zero != -1 and (nul == -1 or comma_zero < nul):
                raw_str = data[pos:comma_zero + 2]
                pos = comma_zero + 2
                insns.append(Instruction(start, pos, op, name, specs, [raw_str], raw_override=data[start:pos]))
                continue
        args = []
        for sp in specs:
            if sp == 'B':
                args.append(data[pos])
                pos += 1
            elif sp == 'H':
                args.append(struct.unpack_from('<H', data, pos)[0])
                pos += 2
            elif sp in ('I', 'P'):
                args.append(struct.unpack_from('<I', data, pos)[0])
                pos += 4
            elif sp in ('S', 'T'):
                nul = data.find(b'\x00', pos)
                if nul == -1:
                    raise ValueError(f'Unterminated string at 0x{pos:x} in op {name} (0x{start:x})')
                args.append(data[pos:nul])
                pos = nul + 1
            else:
                raise ValueError(f'Invalid spec {sp}')
        insns.append(Instruction(start, pos, op, name, specs, args))

    valid_targets = {ins.offset for ins in insns}
    valid_targets.add(n)
    bad_targets = []
    for ins in insns:
        for sp, val in zip(ins.arg_specs, ins.args):
            if sp == 'P' and val not in valid_targets:
                bad_targets.append((ins.offset, ins.name, val))
    return insns, bad_targets


# Exact layout constants from engine/src/rects.c + engine/src/platform.h + engine/src/text.c:
# clip_text = {96, 392, 448, 80}, text_pos = {10, 6, 0, 2}, FONT_DEFAULT_SIZE = 16
# LiberationMono.ttf @ 16pt integer-hinted advance is 10px/char; available width = 448 - 10 = 438px.
# Vertical: sy=398, incy=18 -> 4 lines fit cleanly (y=398, 416, 434, 452; line 5 at 470 clips).
TEXT_BOX_MAX_WIDTH_PX = 438
TEXT_CHAR_WIDTH_PX = 10
TEXT_BOX_MAX_LINES = 4
OPTION_SAFE_MAX_CHARS = 22


def measure_text_lines(text: str, char_w: int = TEXT_CHAR_WIDTH_PX, max_w: int = TEXT_BOX_MAX_WIDTH_PX) -> int:
    """Simulate engine/src/text.c GAME_TEXT_PRINT_LINE word-wrap and return line count."""
    if not text:
        return 1
    # Engine replaces '@' with '"' before measuring; same width in LiberationMono.
    s = text.replace('@', '"')
    x = 0
    lines = 1
    # Tokenize exactly like text.c: break on spaces; final word gets an extra trailing space.
    n = len(s)
    i = 0
    while i < n:
        j = s.find(' ', i)
        if j == -1:
            token = s[i:] + ' '  # text.c line 134: if (*text == 0) *buf++ = ' '
            i = n
        else:
            token = s[i:j + 1]
            i = j + 1
        w = len(token) * char_w
        if x + w >= max_w and x > 0:
            x = 0
            lines += 1
        x += w
    return lines


_SPEAKER_RE = re.compile(r'^(\[[^\]]+\])\s*(.*)$')


def split_text_for_box(text: str, max_lines: int = TEXT_BOX_MAX_LINES) -> List[str]:
    """Split an English TEXT string into 1+ box-safe chunks (each <= max_lines) without trimming."""
    if measure_text_lines(text) <= max_lines:
        return [text]

    m = _SPEAKER_RE.match(text)
    speaker = m.group(1) if m else ''
    body = m.group(2) if m else text

    # Check if body is wrapped in dialogue quotes "..." or parenthetical thought (...)
    quote_open = quote_close = ''
    if len(body) >= 2 and body[0] == '"' and body[-1] == '"':
        quote_open, quote_close = '"', '"'
        inner = body[1:-1]
    elif len(body) >= 2 and body[0] == '(' and body[-1] == ')':
        quote_open, quote_close = '(', ')'
        inner = body[1:-1]
    else:
        inner = body

    prefix = f'{speaker} {quote_open}' if speaker else quote_open

    def fmt_chunk(chunk_text: str, is_first: bool, is_last: bool) -> str:
        c = chunk_text.strip()
        if is_first:
            lead = f'{speaker} {quote_open}' if speaker else quote_open
        else:
            lead = f'{speaker} {quote_open}' if speaker else quote_open
        tail = quote_close if is_last else quote_close
        return f'{lead}{c}{tail}'.strip()

    # Recursive balanced split preferring sentence boundaries (. ! ?), then --, then ; , then space.
    def split_body(seg: str) -> List[str]:
        cand = f'{prefix}{seg.strip()}{quote_close}'.strip()
        if measure_text_lines(cand) <= max_lines:
            return [seg.strip()]

        # Find candidate split points (index right after punctuation + space)
        n = len(seg)
        target = n // 2
        best_pos = None

        # Tier 1: sentence end (. ! ? followed by space, not inside '...')
        tier_patterns = [
            re.compile(r'(?<!\.)[.!?]["\']?\s+'),
            re.compile(r'--\s*'),
            re.compile(r'[;:,]\s+'),
            re.compile(r'\s+'),
        ]
        for pat in tier_patterns:
            matches = [mm.end() for mm in pat.finditer(seg) if 12 < mm.end() < n - 8]
            if not matches:
                continue
            # Prefer a split point where left half fits in <= max_lines and is closest to balanced (or max fit)
            fitting = [
                pos for pos in matches
                if measure_text_lines(f'{prefix}{seg[:pos].strip()}{quote_close}'.strip()) <= max_lines
            ]
            if fitting:
                # Pick closest to target among fitting splits, biasing slightly toward filling box 1 cleanly
                best_pos = min(fitting, key=lambda pos: abs(pos - target))
                break

        if best_pos is None:
            # Hard fallback: split on last space that fits
            for pos in range(n - 1, 0, -1):
                if seg[pos] == ' ':
                    if measure_text_lines(f'{prefix}{seg[:pos].strip()}{quote_close}'.strip()) <= max_lines:
                        best_pos = pos + 1
                        break
        if best_pos is None:
            best_pos = max(1, n // 2)

        left = seg[:best_pos].strip()
        right = seg[best_pos:].strip()
        return [left] + split_body(right)

    parts = split_body(inner)
    out = []
    for idx, p in enumerate(parts):
        out.append(fmt_chunk(p, idx == 0, idx == len(parts) - 1))
    return out


def encode_instruction(ins: Instruction, text_override: Optional[bytes] = None) -> bytearray:
    """Encode a single Instruction to raw bytes."""
    if ins.raw_override is not None and text_override is None:
        return bytearray(ins.raw_override)
    chunk = bytearray()
    chunk.extend(struct.pack('<H', ins.opcode))
    for sp, val in zip(ins.arg_specs, ins.args):
        if sp == 'B':
            chunk.append(val)
        elif sp == 'H':
            chunk.extend(struct.pack('<H', val))
        elif sp == 'I':
            chunk.extend(struct.pack('<I', val))
        elif sp == 'P':
            chunk.extend(struct.pack('<I', val if val >= 0 else 0))
        elif sp == 'S':
            chunk.extend(val)
            chunk.append(0)
        elif sp == 'T':
            bval = text_override if text_override is not None else val
            chunk.extend(bval)
            chunk.append(0)
    return chunk


def reassemble_ab_with_map(
    insns: List[Instruction],
    replacements: Dict[int, Union[bytes, List[bytes]]],
    orig_size: int,
    insertions: Optional[Dict[int, List[Instruction]]] = None,
) -> Tuple[bytes, Dict[int, int], Dict[int, int]]:
    """Reassemble instructions with text replacements (incl. multi-box splits) & optional insertions.

    replacements maps instruction index -> new raw bytes OR list[bytes] (for multi-box 0x00 TEXT splits).
    insertions maps instruction index -> list[Instruction] inserted immediately BEFORE that instruction.
    Returns (rebuilt_bytes, orig_offset_to_new_offset, orig_insn_idx_to_new_offset).
    """
    insertions = insertions or {}
    new_offsets: Dict[int, int] = {}
    orig_idx_to_new_off: Dict[int, int] = {}
    # Each emitted entry: (Instruction, bytearray, orig_idx_or_None, text_bytes_override_or_None)
    emitted: List[Tuple[Instruction, bytearray]] = []
    cur = 0

    for idx, ins in enumerate(insns):
        # Record target offset BEFORE any insertions at idx so jumps to ins.offset land on the
        # inserted bugfix (e.g., WAKU_C1 redraw before a block) or on box 1 of a split TEXT.
        new_offsets[ins.offset] = cur

        for extra_ins in insertions.get(idx, []):
            chunk = encode_instruction(extra_ins)
            emitted.append((extra_ins, chunk))
            cur += len(chunk)

        orig_idx_to_new_off[idx] = cur

        rep = replacements.get(idx)
        if isinstance(rep, list):
            if ins.opcode != 0x00:
                raise ValueError(f'Multi-box split only supported on 0x00 TEXT, got {ins.name} at insn {idx}')
            if not rep:
                raise ValueError(f'Empty replacement list at insn {idx}')
            for b in rep:
                sub_ins = Instruction(ins.offset, ins.end_offset, 0x00, 'TEXT', ('T',), [b])
                chunk = encode_instruction(sub_ins, text_override=b)
                emitted.append((sub_ins, chunk))
                cur += len(chunk)
        else:
            chunk = encode_instruction(ins, text_override=rep)
            emitted.append((ins, chunk))
            cur += len(chunk)

    new_offsets[orig_size] = cur

    # Patch every 'P' pointer across all emitted instructions
    for ins, chunk in emitted:
        if 'P' not in ins.arg_specs:
            continue
        p_off = 2
        for sp, val in zip(ins.arg_specs, ins.args):
            if sp == 'B':
                p_off += 1
            elif sp == 'H':
                p_off += 2
            elif sp == 'I':
                p_off += 4
            elif sp == 'P':
                if val < 0:
                    target_idx = -(val + 1)
                    if target_idx not in orig_idx_to_new_off:
                        raise ValueError(
                            f'Cannot relocate sentinel pointer {val} in {ins.name} at orig 0x{ins.offset:x}'
                        )
                    struct.pack_into('<I', chunk, p_off, orig_idx_to_new_off[target_idx])
                else:
                    if val not in new_offsets:
                        raise ValueError(
                            f'Cannot relocate pointer 0x{val:x} in {ins.name} at orig 0x{ins.offset:x}'
                        )
                    struct.pack_into('<I', chunk, p_off, new_offsets[val])
                p_off += 4
            elif sp in ('S', 'T'):
                nul = chunk.find(b'\x00', p_off)
                p_off = nul + 1

    rebuilt = b''.join(ch for _, ch in emitted)
    return rebuilt, new_offsets, orig_idx_to_new_off


def reassemble_ab(
    insns: List[Instruction],
    replacements: Dict[int, Union[bytes, List[bytes]]],
    orig_size: int,
    insertions: Optional[Dict[int, List[Instruction]]] = None,
) -> bytes:
    """Backward-compatible wrapper returning rebuilt .AB bytes."""
    rebuilt, _, _ = reassemble_ab_with_map(insns, replacements, orig_size, insertions=insertions)
    return rebuilt


def get_known_en_bugfix_insertions(script_name: str, insns: List[Instruction]) -> Dict[int, List[Instruction]]:
    """Return known EN engine bugfix insertions for specific JP scripts.

    - F888_2.AB: EN edition adds BACKGROUND('WAKU_C1') + BUFFER_REPAINT(4) before insn 610
      to prevent a missing text-box frame redraw bug.
    - F28_41.AB: EN edition adds a flag[0] == 406 guard at script start so re-entering the Annex
      after event 406 displays the proper post-event lines instead of falling back to earlier
      pre-event dialogue.
    """
    upper = script_name.upper()
    if upper == 'F888_2.AB' and len(insns) == 741:
        return {
            610: [
                Instruction(0, 0, 0x46, 'BACKGROUND', ('S',), [b'WAKU_C1']),
                Instruction(0, 0, 0x14, 'BUFFER_REPAINT', ('H',), [4]),
            ]
        }
    if upper == 'F28_41.AB' and len(insns) == 235:
        return {
            0: [
                Instruction(-1, -1, 0x10, 'JUMP_IF', ('H', 'B', 'H', 'P'), [0, 61, 406, -1]),
                Instruction(-1, -1, 0x47, 'BACKGROUND_INNER', ('S',), [b'H_T3']),
                Instruction(-1, -1, 0x4a, 'BUFFER_REPAINT_INNER', ('H',), [2]),
                Instruction(-1, -1, 0x00, 'TEXT', ('T',), [b'...']),
                Instruction(-1, -1, 0x00, 'TEXT', ('T',), [b"The Annex--Yuta isn't here, either."]),
                Instruction(-1, -1, 0x00, 'TEXT', ('T',), [b'[Ranmaru] @...@']),
                Instruction(-1, -1, 0x00, 'TEXT', ('T',), [b'[Ranmaru] (I asked him to do it... I trusted him.)']),
                Instruction(-1, -1, 0x02, 'JUMP', ('P',), [492]),
            ]
        }
    return {}


def verify_rebuilt_ab(
    orig_insns: List[Instruction],
    orig_size: int,
    rebuilt: bytes,
    new_offsets: Dict[int, int],
) -> int:
    """Strictly verify a rebuilt .AB binary; returns count of relocated pointers."""
    new_insns, new_bad = parse_ab(rebuilt)
    if new_bad:
        raise RuntimeError(f'Relocation verification failed: bad pointers {new_bad}')

    new_off_set = {ins.offset for ins in new_insns}
    new_off_set.add(len(rebuilt))

    # Every original instruction offset must map to a valid instruction boundary in the rebuilt binary
    for orig_off, mapped_off in new_offsets.items():
        if mapped_off not in new_off_set:
            raise RuntimeError(f'Mapped offset 0x{mapped_off:x} (from 0x{orig_off:x}) is not an instruction boundary')

    relocated_ptrs = 0
    for ins in new_insns:
        for sp, nval in zip(ins.arg_specs, ins.args):
            if sp == 'P':
                if nval not in new_off_set:
                    raise RuntimeError(f'Pointer 0x{nval:x} in {ins.name} at 0x{ins.offset:x} invalid')
                relocated_ptrs += 1
    return relocated_ptrs


def normalize_english_ascii(text: str) -> str:
    """Normalize typographic punctuation to clean ASCII (keeps any non-ASCII letters untouched so QA catches leaks)."""
    return (
        text.replace('\u201c', '"')
            .replace('\u201d', '"')
            .replace('\u2018', "'")
            .replace('\u2019', "'")
            .replace('\u2014', '--')
            .replace('\u2013', '-')
            .replace('\u2015', '--')
            .replace('\u2500', '--')
            .replace('\u2026', '...')
            .replace('\u00a0', ' ')
            .replace('\u3000', ' ')
            .replace('\uff5e', '~')
            .replace('\u301c', '~')
    )


def encode_english_text(text: str, quotes_as_at: bool = True) -> bytes:
    """Encode an English translation string for Divi-Dead EN/SDL engines.

    Converts curly quotes/dashes/ellipses to safe ASCII, and replaces '"' with '@'
    (Divi-Dead EN/SDL convention: '@' renders as '"').
    """
    s = normalize_english_ascii(text)
    if quotes_as_at:
        s = s.replace('"', '@')
    return s.encode('ascii')


def extract_to_json(ab_path: Path, out_json: Path, encoding: str = 'cp932', en_ref_path: Optional[Path] = None):
    raw = ab_path.read_bytes()
    insns, bad = parse_ab(raw)
    if bad:
        raise ValueError(f'Bad pointers in {ab_path}: {bad}')

    en_texts = None
    if en_ref_path and en_ref_path.exists():
        en_ins, _ = parse_ab(en_ref_path.read_bytes())
        en_texts = [i.args[-1].decode('cp1252', errors='replace') for i in en_ins if 'T' in i.arg_specs]

    entries = []
    t_idx = 0
    for idx, ins in enumerate(insns):
        if 'T' not in ins.arg_specs:
            continue
        raw_t = ins.args[-1]
        text = raw_t.decode(encoding, errors='replace')
        rec = {
            'insn_index': idx,
            'text_index': t_idx,
            'offset': f'0x{ins.offset:04x}',
            'op': ins.name,
            'source': text,
            'translation': '',
        }
        if en_texts is not None and t_idx < len(en_texts):
            rec['en_ref'] = en_texts[t_idx]
        entries.append(rec)
        t_idx += 1

    payload = {
        'script': ab_path.name,
        'source_encoding': encoding,
        'orig_size': len(raw),
        'total_instructions': len(insns),
        'total_text_entries': len(entries),
        'entries': entries,
    }
    out_json.parent.mkdir(parents=True, exist_ok=True)
    out_json.write_text(json.dumps(payload, indent=2, ensure_ascii=False), encoding='utf-8')
    print(f'Extracted {len(entries)} text entries from {ab_path} -> {out_json}')


def patch_from_json(
    ab_path: Path,
    patch_json: Path,
    out_ab: Path,
    quotes_as_at: bool = True,
    auto_split: bool = True,
    apply_bugfixes: bool = True,
) -> Dict[int, int]:
    raw = ab_path.read_bytes()
    insns, bad = parse_ab(raw)
    if bad:
        raise ValueError(f'Bad pointers in input {ab_path}: {bad}')

    doc = json.loads(patch_json.read_text(encoding='utf-8'))
    replacements: Dict[int, Union[bytes, List[bytes]]] = {}
    patched_count = 0
    split_count = 0
    for entry in doc['entries']:
        tl = entry.get('translation', '')
        if not tl:
            continue
        idx = entry['insn_index']
        ins = insns[idx]
        norm = normalize_english_ascii(tl)
        if auto_split and ins.opcode == 0x00 and measure_text_lines(norm) > TEXT_BOX_MAX_LINES:
            chunks = split_text_for_box(norm)
            replacements[idx] = [encode_english_text(c, quotes_as_at=quotes_as_at) for c in chunks]
            split_count += len(chunks) - 1
        else:
            replacements[idx] = encode_english_text(norm, quotes_as_at=quotes_as_at)
        patched_count += 1

    insertions = get_known_en_bugfix_insertions(ab_path.name, insns) if apply_bugfixes else {}
    rebuilt, new_offsets, orig_idx_to_new_off = reassemble_ab_with_map(
        insns, replacements, len(raw), insertions=insertions
    )
    relocated_ptrs = verify_rebuilt_ab(insns, len(raw), rebuilt, new_offsets)

    out_ab.parent.mkdir(parents=True, exist_ok=True)
    out_ab.write_bytes(rebuilt)
    print(
        f'Patched {ab_path.name}: {patched_count} strings replaced (+{split_count} split boxes), '
        f'{len(raw)} -> {len(rebuilt)} bytes, {relocated_ptrs} pointers verified -> {out_ab}'
    )
    return orig_idx_to_new_off


def main():
    p = argparse.ArgumentParser(description='Divi-Dead .AB bytecode tool')
    sub = p.add_subparsers(dest='cmd', required=True)

    pe = sub.add_parser('extract')
    pe.add_argument('ab', type=Path)
    pe.add_argument('-o', '--output', type=Path, required=True)
    pe.add_argument('--encoding', default='cp932')
    pe.add_argument('--en-ref', type=Path, default=None)

    pp = sub.add_parser('patch')
    pp.add_argument('ab', type=Path)
    pp.add_argument('patch_json', type=Path)
    pp.add_argument('-o', '--output', type=Path, required=True)
    pp.add_argument('--raw-quotes', action='store_true', help='Keep ASCII " instead of converting to @')

    args = p.parse_args()
    if args.cmd == 'extract':
        extract_to_json(args.ab, args.output, encoding=args.encoding, en_ref_path=args.en_ref)
    elif args.cmd == 'patch':
        patch_from_json(args.ab, args.patch_json, args.output, quotes_as_at=not args.raw_quotes)


if __name__ == '__main__':
    main()
