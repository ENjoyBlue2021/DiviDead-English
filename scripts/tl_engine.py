#!/usr/bin/env python3
"""Divi-Dead Translation Engine: extraction, deduplication, TM/glossary, block packing, QA, and compilation."""

import argparse
import hashlib
import json
import os
import re
import shutil
import sys
from collections import Counter, defaultdict, deque
from pathlib import Path
from typing import Dict, List, Optional, Set, Tuple

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ab_tool
import dl1_tool

JP_DIR = Path('work/jp_sg')
EN_DIR = Path('work/en_sg')
TL_DIR = Path('work/tl')
SCRIPTS_DIR = TL_DIR / 'scripts'
BLOCKS_IN_DIR = TL_DIR / 'blocks_in'
BLOCKS_OUT_DIR = TL_DIR / 'blocks_out'
PATCHED_AB_DIR = TL_DIR / 'patched_ab'

MANIFEST_PATH = TL_DIR / 'manifest.json'
GLOSSARY_PATH = TL_DIR / 'glossary.json'
TM_PATH = TL_DIR / 'tm.tsv'
TM_CANDIDATES_PATH = TL_DIR / 'tm_candidates.tsv'
SPEAKERS_RAW_PATH = TL_DIR / 'speakers_raw.json'

UNCENSORED_CGS = [
    'I_12.BMP', 'I_42.BMP', 'I_48.BMP', 'I_50.BMP', 'I_53.BMP',
    'I_59.BMP', 'I_60.BMP', 'I_61.BMP', 'I_64.BMP', 'I_67.BMP',
    'I_70.BMP', 'I_71.BMP', 'I_72.BMP', 'OMAKE_7.BMP',
]

# Pure ellipsis / silence / punctuation-only line (after optional \W and optional 【Speaker】)
PURE_PUNC_RE = re.compile(
    r'^(?P<wait>\\W\d*)?'
    r'[\s　]*'
    r'(?:【(?P<speaker>[^】]+)】)?'
    r'[\s　]*'
    r'(?P<open>[「『（(]?)'
    r'(?P<body>[…・。．.！!？?―─－\-\s　]+)'
    r'(?P<close>[」』）)]?)'
    r'[\s　]*'
    r'(?:\\W\d*)?$'
)
SPEAKER_PREFIX_RE = re.compile(r'^(?:\\W\d*)?[\s　]*【([^】]+)】[\s　]*(.*)$')
CJK_RE = re.compile(r'[\u3040-\u30ff\u3400-\u9fff\uf900-\ufaff\uff66-\uff9f]')
PATRONIZING_TL_NOTE_RE = re.compile(
    r'\b(-kun|-san|-chan|-sama|-sensei|honorifics?\s+used\s+for|suffix\s+used\s+for)\b',
    re.IGNORECASE,
)


def strip_wait_code(s: str) -> str:
    return re.sub(r'\\W\d*', '', s)


def is_pure_punctuation(s: str) -> bool:
    if not s.strip():
        return False
    m = PURE_PUNC_RE.match(s)
    if not m:
        return False
    body = m.group('body').strip(' \t\u3000')
    return bool(body)


def render_pure_punctuation(s: str, speaker_map: Dict[str, str]) -> str:
    """Deterministically convert a pure-ellipsis/punctuation JP line into clean ASCII."""
    m = PURE_PUNC_RE.match(s)
    if not m:
        raise ValueError(f'Not a pure punctuation line: {s!r}')
    sp_jp = m.group('speaker')
    op = m.group('open') or ''
    body = m.group('body').strip(' \t\u3000')
    cl = m.group('close') or ''

    # Convert JP ellipsis/punctuation rhythm faithfully
    out_chars = []
    for ch in body:
        if ch == '…':
            out_chars.append('...')
        elif ch in ('・', '。', '．'):
            if not out_chars or not out_chars[-1].endswith('.'):
                out_chars.append('.')
        elif ch in ('！', '!'):
            out_chars.append('!')
        elif ch in ('？', '?'):
            out_chars.append('?')
        elif ch in ('―', '─', '－', '-'):
            out_chars.append('--')
        elif ch in (' ', '\u3000'):
            pass
        else:
            out_chars.append(ch)

    txt = ''.join(out_chars)
    # Collapse excessive dots cleanly while preserving short vs long silence distinction
    # 2x '…' (6 dots) -> '......', 4x '…' (12 dots) -> '............', >=8x -> '........................'
    if re.fullmatch(r'\.+', txt):
        n = len(txt)
        if n <= 4:
            txt = '...'
        elif n <= 8:
            txt = '......'
        elif n <= 15:
            txt = '............'
        else:
            txt = '........................'
    elif txt.endswith('....') and not txt.endswith('......'):
        txt = txt[:-1]

    if op in ('「', '『') or cl in ('」', '』'):
        txt = f'"{txt}"'
    elif op in ('（', '(') or cl in ('）', ')'):
        txt = f'({txt})'

    if sp_jp:
        sp_en = speaker_map.get(sp_jp, sp_jp)
        return f'[{sp_en}] {txt}'
    return txt


def load_glossary() -> dict:
    if not GLOSSARY_PATH.exists():
        return {'speakers': {}, 'terms': {}, 'locations': {}, 'style_rules': []}
    return json.loads(GLOSSARY_PATH.read_text(encoding='utf-8'))


def load_tm() -> Dict[str, str]:
    """Load locked Translation Memory (source JP -> English) from work/tl/tm.tsv."""
    tm: Dict[str, str] = {}
    if not TM_PATH.exists():
        return tm
    for lineno, line in enumerate(TM_PATH.read_text(encoding='utf-8').splitlines(), 1):
        if not line or line.startswith('#'):
            continue
        parts = line.split('\t')
        if len(parts) < 3:
            continue
        # Format: KIND \t COUNT \t JP_SOURCE \t EN_TRANSLATION
        if len(parts) >= 4:
            src = parts[2]
            en = parts[3].rstrip('\r\n')
        else:
            src = parts[1]
            en = parts[2].rstrip('\r\n')
        if en.strip():
            tm[src] = en
    return tm


def build_bfs_order(ab_paths: List[Path]) -> List[str]:
    """Order scripts chronologically via BFS from AASTART over SCRIPT_CHANGE (0x18)."""
    graph: Dict[str, List[str]] = defaultdict(list)
    all_stems: List[str] = []
    for p in ab_paths:
        stem = p.stem.upper()
        all_stems.append(stem)
        insns, _ = ab_tool.parse_ab(p.read_bytes())
        seen: Set[str] = set()
        for ins in insns:
            if ins.name == 'SCRIPT_CHANGE':
                tgt = ins.args[0].decode('ascii', errors='replace').upper()
                if tgt.endswith('.AB'):
                    tgt = tgt[:-3]
                if tgt not in seen:
                    seen.add(tgt)
                    graph[stem].append(tgt)

    valid_set = set(all_stems)
    order: List[str] = []
    visited: Set[str] = set()
    if 'AASTART' in valid_set:
        q = deque(['AASTART'])
        visited.add('AASTART')
        while q:
            u = q.popleft()
            order.append(u)
            for v in graph.get(u, []):
                if v in valid_set and v not in visited:
                    visited.add(v)
                    q.append(v)

    for s in sorted(all_stems):
        if s not in visited:
            order.append(s)
    return order


def cmd_init(_args) -> None:
    """Extract all 469 JP .AB scripts, deduplicate, export speakers & TM candidates."""
    TL_DIR.mkdir(parents=True, exist_ok=True)
    SCRIPTS_DIR.mkdir(parents=True, exist_ok=True)

    ab_paths = sorted(JP_DIR.glob('*.AB'))
    bfs_order = build_bfs_order(ab_paths)

    seen_text_sigs: Dict[Tuple[str, ...], str] = {}
    duplicates: Dict[str, str] = {}  # dup_stem -> canonical_stem
    zero_text: List[str] = []
    canonical_scripts: List[str] = []

    speaker_counts: Counter = Counter()
    speaker_samples: Dict[str, List[str]] = defaultdict(list)
    option_counts: Counter = Counter()
    save_title_counts: Counter = Counter()
    text_freq: Counter = Counter()

    total_entries = 0
    empty_entries = 0
    punc_entries = 0

    for stem in bfs_order:
        jp_path = JP_DIR / f'{stem}.AB'
        en_path = EN_DIR / f'{stem}.AB'
        raw = jp_path.read_bytes()
        insns, bad = ab_tool.parse_ab(raw)
        if bad:
            raise RuntimeError(f'Bad pointers in {jp_path}: {bad}')

        en_texts: Optional[List[str]] = None
        if en_path.exists():
            en_insns, _ = ab_tool.parse_ab(en_path.read_bytes())
            en_texts = [
                i.args[-1].decode('cp1252', errors='replace')
                for i in en_insns if 'T' in i.arg_specs
            ]

        entries = []
        t_idx = 0
        cur_bg = ''
        cur_chars = ''
        pending_voice = ''

        for idx, ins in enumerate(insns):
            if ins.name in ('BACKGROUND', 'BACKGROUND_INNER'):
                cur_bg = ins.args[0].decode('ascii', errors='replace')
            elif ins.name == 'CHARACTER':
                cur_chars = ins.args[0].decode('ascii', errors='replace')
            elif ins.name == 'TWO_CHARACTERS':
                c1 = ins.args[0].decode('ascii', errors='replace')
                c2 = ins.args[1].decode('ascii', errors='replace')
                cur_chars = f'{c1},{c2}'
            elif ins.name == 'VOICE_PLAY':
                pending_voice = ins.args[0].decode('ascii', errors='replace')

            if 'T' not in ins.arg_specs:
                continue

            src = ins.args[-1].decode('cp932', errors='replace')
            kind = 'llm'
            if not src.strip():
                kind = 'empty'
                empty_entries += 1
            elif is_pure_punctuation(src):
                kind = 'ellipsis'
                punc_entries += 1

            msp = SPEAKER_PREFIX_RE.match(src)
            if msp:
                sp = msp.group(1)
                speaker_counts[sp] += 1
                if len(speaker_samples[sp]) < 3 and kind == 'llm':
                    speaker_samples[sp].append(src[:60])

            if ins.name == 'OPTION':
                option_counts[src] += 1
            elif ins.name == 'SAVE_TITLE':
                save_title_counts[src] += 1
            elif kind == 'llm':
                text_freq[src] += 1

            rec = {
                'insn_index': idx,
                'text_index': t_idx,
                'offset': f'0x{ins.offset:04x}',
                'op': ins.name,
                'kind': kind,
                'source': src,
                'bg': cur_bg,
                'chars': cur_chars,
                'voice': pending_voice if ins.name == 'TEXT' else '',
            }
            if en_texts is not None and t_idx < len(en_texts):
                rec['en_ref'] = en_texts[t_idx]
            if ins.name == 'TEXT':
                pending_voice = ''
            entries.append(rec)
            t_idx += 1
            total_entries += 1

        if not entries:
            zero_text.append(stem)
            continue

        sig = tuple(f"{e['op']}:{e['source']}" for e in entries)
        if sig in seen_text_sigs:
            duplicates[stem] = seen_text_sigs[sig]
        else:
            seen_text_sigs[sig] = stem
            canonical_scripts.append(stem)

        script_doc = {
            'script': f'{stem}.AB',
            'stem': stem,
            'orig_size': len(raw),
            'total_instructions': len(insns),
            'duplicate_of': duplicates.get(stem),
            'entries': entries,
        }
        (SCRIPTS_DIR / f'{stem}.json').write_text(
            json.dumps(script_doc, indent=2, ensure_ascii=False), encoding='utf-8'
        )

    # Write speakers_raw.json
    speakers_payload = [
        {'jp': sp, 'count': cnt, 'samples': speaker_samples[sp]}
        for sp, cnt in speaker_counts.most_common()
    ]
    SPEAKERS_RAW_PATH.write_text(
        json.dumps(speakers_payload, indent=2, ensure_ascii=False), encoding='utf-8'
    )

    # Write tm_candidates.tsv (all OPTIONs, all SAVE_TITLEs, and TEXT strings appearing >= 3x)
    tm_lines = [
        '# Translation Memory Candidates (KIND<TAB>COUNT<TAB>JP_SOURCE<TAB>EN_TRANSLATION)',
        '# Copy to work/tl/tm.tsv and fill EN_TRANSLATION.',
    ]
    seen_tm: Set[str] = set()
    for src, cnt in option_counts.most_common():
        if src.strip() and not is_pure_punctuation(src) and src not in seen_tm:
            seen_tm.add(src)
            tm_lines.append(f'OPTION\t{cnt}\t{src}\t')
    for src, cnt in save_title_counts.most_common():
        if src.strip() and not is_pure_punctuation(src) and src not in seen_tm:
            seen_tm.add(src)
            tm_lines.append(f'SAVE_TITLE\t{cnt}\t{src}\t')
    for src, cnt in text_freq.most_common():
        if cnt >= 3 and src not in seen_tm:
            seen_tm.add(src)
            tm_lines.append(f'BOILERPLATE\t{cnt}\t{src}\t')
    TM_CANDIDATES_PATH.write_text('\n'.join(tm_lines) + '\n', encoding='utf-8')

    manifest = {
        'total_scripts': len(ab_paths),
        'zero_text_scripts': zero_text,
        'canonical_scripts': canonical_scripts,
        'duplicate_scripts': duplicates,
        'stats': {
            'total_entries': total_entries,
            'empty_entries': empty_entries,
            'ellipsis_entries': punc_entries,
            'unique_speakers': len(speaker_counts),
            'tm_candidates': len(seen_tm),
        },
        'blocks': [],
    }
    MANIFEST_PATH.write_text(json.dumps(manifest, indent=2, ensure_ascii=False), encoding='utf-8')

    print(
        f'Initialized work/tl/: {len(ab_paths)} scripts '
        f'({len(canonical_scripts)} canonical, {len(duplicates)} exact dupes, {len(zero_text)} zero-text)\n'
        f'Entries: {total_entries} total ({empty_entries} empty, {punc_entries} pure-ellipsis)\n'
        f'Speakers: {len(speaker_counts)} unique -> {SPEAKERS_RAW_PATH}\n'
        f'TM candidates: {len(seen_tm)} -> {TM_CANDIDATES_PATH}'
    )


def script_stage_key(stem: str) -> str:
    """Group small scripts by chronological stage suffix (e.g. F10_1 -> stage_1, AASTART -> opening)."""
    if stem == 'AASTART':
        return 'opening'
    m = re.match(r'^F\d+_(\d+)', stem)
    if m:
        return f'stage_{m.group(1)}'
    return 'misc'


def cmd_pack(args) -> None:
    """Pack all canonical scripts into ~130-155 LLM-line blocks with chunk linkage."""
    if not MANIFEST_PATH.exists():
        raise RuntimeError('Run `init` first.')
    manifest = json.loads(MANIFEST_PATH.read_text(encoding='utf-8'))
    glossary = load_glossary()
    speaker_map = glossary.get('speakers', {})
    tm = load_tm()

    target_size = args.block_size
    max_size = int(target_size * 1.15)

    # Clean and rebuild blocks_in/
    if BLOCKS_IN_DIR.exists():
        shutil.rmtree(BLOCKS_IN_DIR)
    BLOCKS_IN_DIR.mkdir(parents=True, exist_ok=True)
    BLOCKS_OUT_DIR.mkdir(parents=True, exist_ok=True)

    # Gather LLM items per canonical script
    script_items: List[Tuple[str, str, List[dict], List[dict]]] = []
    tm_hits = 0
    total_llm = 0

    for stem in manifest['canonical_scripts']:
        doc = json.loads((SCRIPTS_DIR / f'{stem}.json').read_text(encoding='utf-8'))
        llm_rows = []
        all_rows = doc['entries']
        for e in all_rows:
            if e['kind'] in ('empty', 'ellipsis'):
                continue
            if e['source'] in tm:
                tm_hits += 1
                continue
            llm_rows.append(e)
            total_llm += 1
        if llm_rows:
            script_items.append((stem, script_stage_key(stem), llm_rows, all_rows))

    # Build raw block definitions: list of (stage, list of (stem, chunk_idx, chunk_total, llm_rows, all_rows))
    raw_blocks = []
    cur_stage = None
    cur_parts = []
    cur_count = 0

    def flush_cur():
        nonlocal cur_parts, cur_count, cur_stage
        if cur_parts:
            raw_blocks.append((cur_stage, cur_parts))
            cur_parts = []
            cur_count = 0

    for stem, stage, llm_rows, all_rows in script_items:
        n = len(llm_rows)
        if n > max_size:
            flush_cur()
            # Split large script into balanced sequential chunks of ~target_size
            num_chunks = max(2, round(n / target_size))
            chunk_size = (n + num_chunks - 1) // num_chunks
            for ci in range(num_chunks):
                sub = llm_rows[ci * chunk_size:(ci + 1) * chunk_size]
                if sub:
                    raw_blocks.append((stage, [(stem, ci + 1, num_chunks, sub, all_rows)]))
            cur_stage = None
        else:
            if cur_parts and (stage != cur_stage or cur_count + n > max_size):
                flush_cur()
            cur_stage = stage
            cur_parts.append((stem, 1, 1, llm_rows, all_rows))
            cur_count += n
    flush_cur()

    blocks_meta = []
    prev_script_last_block: Dict[str, str] = {}

    for b_idx, (stage, parts) in enumerate(raw_blocks, 1):
        block_id = f'B{b_idx:03d}'
        tsv_lines = []
        id_map = []
        gid = 1

        # Determine prev_block link if this block continues a split script
        prev_block = None
        first_stem, first_ci, first_ct, _, _ = parts[0]
        if first_ci > 1 and first_stem in prev_script_last_block:
            prev_block = prev_script_last_block[first_stem]

        scripts_in_block = []
        for stem, ci, ct, llm_rows, all_rows in parts:
            scripts_in_block.append(f'{stem} ({ci}/{ct})' if ct > 1 else stem)
            header = f'=== SCRIPT: {stem}' + (f' [part {ci}/{ct}]' if ct > 1 else '') + ' ==='
            tsv_lines.append(header)

            llm_tidx_set = {e['text_index'] for e in llm_rows}
            min_tidx = llm_rows[0]['text_index']
            max_tidx = llm_rows[-1]['text_index']

            last_bg = ''
            last_chars = ''
            last_ctx_was_pause = False

            for e in all_rows:
                ti = e['text_index']
                if ti < min_tidx or ti > max_tidx:
                    continue
                if ti in llm_tidx_set:
                    # Emit compact scene cue only on BG/CHAR change
                    cues = []
                    if e['bg'] and e['bg'] != last_bg:
                        cues.append(f"BG:{e['bg']}")
                        last_bg = e['bg']
                    if e['chars'] != last_chars:
                        if e['chars']:
                            cues.append(f"CHAR:{e['chars']}")
                        last_chars = e['chars']
                    if cues:
                        tsv_lines.append('# [' + ' '.join(cues) + ']')

                    clean_src = strip_wait_code(e['source'])
                    tsv_lines.append(f"{gid}\t{e['op']}\t{clean_src}")
                    id_map.append({
                        'gid': gid,
                        'script': stem,
                        'text_index': ti,
                        'insn_index': e['insn_index'],
                        'op': e['op'],
                        'source': e['source'],
                    })
                    gid += 1
                    last_ctx_was_pause = False
                else:
                    # Compact read-only context beat for TM / speaker-pause lines inside a scene
                    if e['source'] in tm:
                        tsv_lines.append(f"# (TM {e['op']}) {tm[e['source']]}")
                        last_ctx_was_pause = False
                    elif e['kind'] == 'ellipsis' and not last_ctx_was_pause:
                        msp = SPEAKER_PREFIX_RE.match(e['source'])
                        if msp:
                            sp_en = speaker_map.get(msp.group(1), msp.group(1))
                            tsv_lines.append(f'# (pause) [{sp_en}] ...')
                            last_ctx_was_pause = True

            prev_script_last_block[stem] = block_id

        (BLOCKS_IN_DIR / f'{block_id}.tsv').write_text('\n'.join(tsv_lines) + '\n', encoding='utf-8')
        meta = {
            'block_id': block_id,
            'stage': stage,
            'scripts': scripts_in_block,
            'line_count': len(id_map),
            'prev_block': prev_block,
            'next_block': None,
            'items': id_map,
        }
        blocks_meta.append(meta)

    # Wire next_block pointers
    by_id = {m['block_id']: m for m in blocks_meta}
    for m in blocks_meta:
        if m['prev_block'] and m['prev_block'] in by_id:
            by_id[m['prev_block']]['next_block'] = m['block_id']

    for m in blocks_meta:
        (BLOCKS_IN_DIR / f"{m['block_id']}.meta.json").write_text(
            json.dumps(m, indent=2, ensure_ascii=False), encoding='utf-8'
        )

    manifest['stats']['tm_hits'] = tm_hits
    manifest['stats']['llm_lines'] = total_llm
    manifest['stats']['total_blocks'] = len(blocks_meta)
    manifest['blocks'] = [
        {
            'block_id': m['block_id'],
            'stage': m['stage'],
            'scripts': m['scripts'],
            'line_count': m['line_count'],
            'prev_block': m['prev_block'],
            'next_block': m['next_block'],
        }
        for m in blocks_meta
    ]
    MANIFEST_PATH.write_text(json.dumps(manifest, indent=2, ensure_ascii=False), encoding='utf-8')

    print(
        f'Packed {total_llm:,} LLM lines (after {tm_hits:,} TM hits) into {len(blocks_meta)} blocks '
        f'(target={target_size}, max={max_size}) -> {BLOCKS_IN_DIR}/'
    )
    print('First 8 blocks:')
    for b in manifest['blocks'][:8]:
        link = f" (continues {b['prev_block']})" if b['prev_block'] else ''
        print(f"  {b['block_id']}: {b['line_count']:3d} lines | {', '.join(b['scripts'][:4])}{link}")


def format_compact_glossary(glossary: dict) -> str:
    lines = ['## GLOBAL GLOSSARY & STYLE RULES']
    lines.append('Speakers (JP -> EN): ' + ', '.join(
        f'{k}={v}' for k, v in glossary.get('speakers', {}).items()
    ))
    if glossary.get('full_names'):
        lines.append('Full Names: ' + '; '.join(
            f'{k} = {v}' for k, v in glossary['full_names'].items()
        ))
    if glossary.get('honorifics'):
        lines.append('Honorifics & Register:')
        for h in glossary['honorifics']:
            lines.append(f'  - {h}')
    if glossary.get('locations'):
        lines.append('Locations: ' + ', '.join(
            f'{k}={v}' for k, v in glossary['locations'].items()
        ))
    if glossary.get('terms'):
        lines.append('Key Terms: ' + ', '.join(
            f'{k}={v}' for k, v in glossary['terms'].items()
        ))
    if glossary.get('style_rules'):
        lines.append('Style Rules:')
        for r in glossary['style_rules']:
            lines.append(f'  - {r}')
    return '\n'.join(lines)


def parse_block_output(out_path: Path) -> Tuple[Dict[int, str], Dict[int, str]]:
    """Parse work/tl/blocks_out/B###.tsv -> (translations_by_gid, tl_notes_by_gid)."""
    translations: Dict[int, str] = {}
    notes: Dict[int, str] = {}
    for raw_line in out_path.read_text(encoding='utf-8').splitlines():
        line = raw_line.strip()
        if not line or line.startswith('#') or line.startswith('==='):
            continue
        if line.startswith('NOTE\t') or line.startswith('NOTE |'):
            sep = '\t' if '\t' in line else '|'
            parts = [p.strip() for p in line.split(sep, 2)]
            if len(parts) == 3 and parts[1].isdigit():
                notes[int(parts[1])] = parts[2]
            continue
        # Accept TAB or ' | ' delimiter cleanly
        if '\t' in line:
            parts = line.split('\t', 1)
        elif ' | ' in line:
            parts = line.split(' | ', 1)
        else:
            continue
        id_str = parts[0].strip()
        if id_str.isdigit():
            translations[int(id_str)] = parts[1].strip()
    return translations, notes


def render_prompt_for_block(block_id: str) -> str:
    meta = json.loads((BLOCKS_IN_DIR / f'{block_id}.meta.json').read_text(encoding='utf-8'))
    block_tsv = (BLOCKS_IN_DIR / f'{block_id}.tsv').read_text(encoding='utf-8')
    glossary = load_glossary()

    sections = [
        f'# Divi-Dead Literal Fansub Translation — Block {block_id}',
        '',
        format_compact_glossary(glossary),
        '',
        '## OUTPUT FORMAT (STRICT)',
        'Output ONLY tab-separated lines (no markdown fences, no commentary):',
        '- For EVERY numeric ID in the input, output exactly one line:',
        '  <ID>\\t<ENGLISH_TRANSLATION>',
        '- Preserve speaker tags at the start of lines using ASCII brackets matching the glossary, e.g. [Ranmaru] "..." or [Ranmaru] (...).',
        '- Use normal ASCII quotes ("), apostrophes (\'), ellipses (...), and double hyphens (--). Zero Japanese characters in dialogue.',
        '- Do NOT trim or summarize English sentences — our engine automatically splits long lines across multiple textboxes.',
        '- For OPTION lines, keep them concise (<= 22 chars ideally) so they fit the choice bar cleanly.',
        '- For legitimate, non-patronizing TL notes (kanji nuance, wordplay, architectural/90s/cultural specifics, lore motifs — NEVER explain -kun/-san/-chan/-sensei or basic Japanese), append:',
        '  NOTE\\t<ID>\\tTL Note: <concise 1-2 sentence explanation>',
        '- Lines starting with `#` or `===` are read-only context cues — do NOT translate or echo them.',
    ]

    # Inject previous translated tail if continuing a split script
    if meta.get('prev_block'):
        prev_out = BLOCKS_OUT_DIR / f"{meta['prev_block']}.tsv"
        if prev_out.exists():
            prev_tls, _ = parse_block_output(prev_out)
            tail_ids = sorted(prev_tls.keys())[-6:]
            if tail_ids:
                sections.append('')
                sections.append(f"## PREVIOUS TRANSLATED CONTEXT from {meta['prev_block']} (READ-ONLY, DO NOT RE-TRANSLATE)")
                for tid in tail_ids:
                    sections.append(f'  {prev_tls[tid]}')

    # Inject lookahead if continuing into next block
    if meta.get('next_block'):
        next_meta_path = BLOCKS_IN_DIR / f"{meta['next_block']}.meta.json"
        if next_meta_path.exists():
            nmeta = json.loads(next_meta_path.read_text(encoding='utf-8'))
            if nmeta['items']:
                sections.append('')
                sections.append(f"## LOOKAHEAD from {meta['next_block']} (READ-ONLY, DO NOT TRANSLATE)")
                for it in nmeta['items'][:2]:
                    sections.append(f"  {strip_wait_code(it['source'])}")

    sections.append('')
    sections.append(f'## LINES TO TRANSLATE ({meta["line_count"]} lines)')
    sections.append(block_tsv.strip())
    return '\n'.join(sections) + '\n'


def cmd_render_prompt(args) -> None:
    print(render_prompt_for_block(args.block_id), end='')


def validate_block(block_id: str) -> Tuple[List[str], List[str], dict]:
    """Validate one block output. Returns (errors, warnings, stats)."""
    meta = json.loads((BLOCKS_IN_DIR / f'{block_id}.meta.json').read_text(encoding='utf-8'))
    out_path = BLOCKS_OUT_DIR / f'{block_id}.tsv'
    glossary = load_glossary()
    speaker_map = glossary.get('speakers', {})
    valid_speakers = set(speaker_map.values())

    errors: List[str] = []
    warnings: List[str] = []
    if not out_path.exists():
        return [f'{block_id}: missing output file {out_path}'], warnings, {}

    tls, notes = parse_block_output(out_path)
    expected_ids = {it['gid'] for it in meta['items']}
    got_ids = set(tls.keys())

    missing = sorted(expected_ids - got_ids)
    extra = sorted(got_ids - expected_ids)
    if missing:
        errors.append(f'{block_id}: missing {len(missing)} ID(s): {missing[:10]}')
    if extra:
        errors.append(f'{block_id}: unexpected extra ID(s): {extra[:10]}')

    auto_splits = 0
    for it in meta['items']:
        gid = it['gid']
        if gid not in tls:
            continue
        tl = tls[gid]
        if not tl:
            errors.append(f'{block_id}#{gid}: empty translation')
            continue

        norm = ab_tool.normalize_english_ascii(tl)
        if CJK_RE.search(norm):
            errors.append(f'{block_id}#{gid}: leaked Japanese characters: {tl!r}')
        try:
            ab_tool.encode_english_text(norm)
        except UnicodeEncodeError as exc:
            errors.append(f'{block_id}#{gid}: non-ASCII character ({exc}): {tl!r}')

        # Speaker tag check
        msp = SPEAKER_PREFIX_RE.match(it['source'])
        if msp:
            jp_sp = msp.group(1)
            expected_en = speaker_map.get(jp_sp)
            if expected_en and not norm.startswith(f'[{expected_en}]'):
                errors.append(
                    f'{block_id}#{gid}: expected speaker [{expected_en}] (from 【{jp_sp}】), got: {norm[:40]!r}'
                )

        # Check any bracketed speaker tag is recognized
        mb = re.match(r'^\[([^\]]+)\]', norm)
        if mb and valid_speakers and mb.group(1) not in valid_speakers:
            warnings.append(f'{block_id}#{gid}: unrecognized speaker tag [{mb.group(1)}]')

        if it['op'] == 'OPTION' and len(norm) > 28:
            warnings.append(f'{block_id}#{gid}: long OPTION ({len(norm)} chars): {norm!r}')
        elif it['op'] == 'TEXT':
            nlines = ab_tool.measure_text_lines(norm)
            if nlines > ab_tool.TEXT_BOX_MAX_LINES:
                auto_splits += 1

    # Validate TL notes
    for nid, ntxt in notes.items():
        if nid not in expected_ids:
            errors.append(f'{block_id}: NOTE references invalid ID {nid}')
        if not ntxt.startswith('TL Note:'):
            warnings.append(f'{block_id}#{nid}: NOTE should start with "TL Note:"')
        if PATRONIZING_TL_NOTE_RE.search(ntxt):
            warnings.append(f'{block_id}#{nid}: NOTE may explain basic honorific: {ntxt[:80]!r}')

    stats = {
        'lines': len(meta['items']),
        'notes': len(notes),
        'auto_splits': auto_splits,
    }
    return errors, warnings, stats


def cmd_validate(args) -> None:
    if args.all:
        block_ids = sorted(p.stem for p in BLOCKS_OUT_DIR.glob('B*.tsv'))
    else:
        block_ids = args.blocks
    if not block_ids:
        print('No translated block files found to validate.')
        return

    total_err = 0
    total_warn = 0
    total_lines = 0
    total_notes = 0
    total_splits = 0
    for bid in block_ids:
        errs, warns, st = validate_block(bid)
        total_err += len(errs)
        total_warn += len(warns)
        total_lines += st.get('lines', 0)
        total_notes += st.get('notes', 0)
        total_splits += st.get('auto_splits', 0)
        status = 'PASS' if not errs else 'FAIL'
        print(
            f'[{status}] {bid}: {st.get("lines", 0)} lines, '
            f'{st.get("notes", 0)} notes, {st.get("auto_splits", 0)} multi-box splits'
            + (f', {len(warns)} warn' if warns else '')
            + (f', {len(errs)} err' if errs else '')
        )
        for e in errs:
            print(f'  ERROR: {e}')
        for w in warns:
            print(f'  WARN:  {w}')

    print(
        f'\nSummary: {len(block_ids)} block(s), {total_lines} lines, '
        f'{total_notes} TL notes, {total_splits} auto-splits, '
        f'{total_err} error(s), {total_warn} warning(s)'
    )
    if total_err > 0:
        sys.exit(1)


def cmd_compile(args) -> None:
    """Compile all translated scripts + TM + 14 uncensored CGs into out/SG.DL1 & runtime/."""
    manifest = json.loads(MANIFEST_PATH.read_text(encoding='utf-8'))
    glossary = load_glossary()
    speaker_map = glossary.get('speakers', {})
    tm = load_tm()

    # Load all translated block outputs into per-script maps:
    # script_tl[stem][text_index] = english_str
    # script_notes[stem][text_index] = note_str
    script_tl: Dict[str, Dict[int, str]] = defaultdict(dict)
    script_notes: Dict[str, Dict[int, str]] = defaultdict(dict)
    translated_blocks = sorted(p.stem for p in BLOCKS_OUT_DIR.glob('B*.tsv'))

    for bid in translated_blocks:
        errs, _, _ = validate_block(bid)
        if errs:
            raise RuntimeError(f'Cannot compile: {bid} failed validation:\n' + '\n'.join(errs))
        meta = json.loads((BLOCKS_IN_DIR / f'{bid}.meta.json').read_text(encoding='utf-8'))
        tls, notes = parse_block_output(BLOCKS_OUT_DIR / f'{bid}.tsv')
        for it in meta['items']:
            gid = it['gid']
            stem = it['script']
            ti = it['text_index']
            script_tl[stem][ti] = tls[gid]
            if gid in notes:
                script_notes[stem][ti] = notes[gid]

    PATCHED_AB_DIR.mkdir(parents=True, exist_ok=True)
    overrides: Dict[str, bytes] = {}
    all_tl_note_rows: List[Tuple[str, int, str]] = []

    compiled_scripts = 0
    total_replaced = 0
    total_split_boxes = 0
    total_ptrs_verified = 0

    # Build canonical scripts first, then mirror exact duplicates if their canonical was compiled
    compiled_canonical: Set[str] = set()

    def compile_one_script(stem: str, source_stem: str) -> None:
        nonlocal compiled_scripts, total_replaced, total_split_boxes, total_ptrs_verified
        jp_ab = JP_DIR / f'{stem}.AB'
        raw = jp_ab.read_bytes()
        insns, bad = ab_tool.parse_ab(raw)
        if bad:
            raise RuntimeError(f'Bad pointers in source {jp_ab}: {bad}')

        doc = json.loads((SCRIPTS_DIR / f'{stem}.json').read_text(encoding='utf-8'))
        tl_map = script_tl.get(source_stem, {})
        note_map = script_notes.get(source_stem, {})

        replacements = {}
        replaced_here = 0
        splits_here = 0

        for e in doc['entries']:
            ti = e['text_index']
            idx = e['insn_index']
            ins = insns[idx]
            src = e['source']
            en: Optional[str] = None

            if e['kind'] == 'empty':
                en = ''
            elif e['kind'] == 'ellipsis':
                en = render_pure_punctuation(src, speaker_map)
            elif ti in tl_map:
                en = tl_map[ti]
            elif src in tm:
                en = tm[src]
            else:
                # Untranslated line in partial/pilot mode: leave original bytes untouched
                continue

            if en == '':
                replacements[idx] = b''
            else:
                norm = ab_tool.normalize_english_ascii(en)
                if ins.opcode == 0x00 and ab_tool.measure_text_lines(norm) > ab_tool.TEXT_BOX_MAX_LINES:
                    chunks = ab_tool.split_text_for_box(norm)
                    replacements[idx] = [ab_tool.encode_english_text(c, quotes_as_at=True) for c in chunks]
                    splits_here += len(chunks) - 1
                else:
                    replacements[idx] = ab_tool.encode_english_text(norm, quotes_as_at=True)
            replaced_here += 1

        insertions = ab_tool.get_known_en_bugfix_insertions(f'{stem}.AB', insns)
        rebuilt, new_offsets, orig_idx_to_new_off = ab_tool.reassemble_ab_with_map(
            insns, replacements, len(raw), insertions=insertions
        )
        ptrs = ab_tool.verify_rebuilt_ab(insns, len(raw), rebuilt, new_offsets)

        (PATCHED_AB_DIR / f'{stem}.AB').write_bytes(rebuilt)
        overrides[f'{stem}.AB'] = rebuilt

        # Emit exact post-relocation TL Note offsets
        for ti, note_txt in sorted(note_map.items()):
            insn_idx = doc['entries'][ti]['insn_index']
            new_off = orig_idx_to_new_off[insn_idx]
            all_tl_note_rows.append((stem, new_off, note_txt))

        compiled_scripts += 1
        total_replaced += replaced_here
        total_split_boxes += splits_here
        total_ptrs_verified += ptrs

    for stem in manifest['canonical_scripts']:
        if args.only_translated and stem not in script_tl:
            continue
        compile_one_script(stem, stem)
        compiled_canonical.add(stem)

    for dup_stem, canon_stem in manifest['duplicate_scripts'].items():
        if canon_stem in compiled_canonical:
            compile_one_script(dup_stem, canon_stem)

    # Always swap the 14 uncensored EN CGs
    for cg in UNCENSORED_CGS:
        overrides[cg] = (EN_DIR / cg).read_bytes()

    # Include localized English campus map BMPs when present
    map_en_dir = Path('work/map_en')
    english_maps = 0
    for map_name in ('M_A1.BMP', 'M_A2.BMP', 'M_B1.BMP', 'M_B2.BMP'):
        mp = map_en_dir / map_name
        if mp.exists():
            overrides[map_name] = mp.read_bytes()
            english_maps += 1

    base_dl1 = getattr(args, 'base_dl1', None)
    if base_dl1 is None:
        candidates = sorted(Path('raw').rglob('SG.DL1'))
        if not candidates:
            raise FileNotFoundError('Could not locate JP SG.DL1 under raw/. Pass --base-dl1 PATH.')
        base_dl1 = candidates[0]
    else:
        base_dl1 = Path(base_dl1)
    out_dl1 = Path('out/SG.DL1')
    out_dl1.parent.mkdir(parents=True, exist_ok=True)
    dl1_tool.repack_dl1(base_dl1, overrides, out_dl1)

    runtime_dir = Path('runtime')
    runtime_dir.mkdir(parents=True, exist_ok=True)
    shutil.copy2(out_dl1, runtime_dir / 'SG.DL1')

    # Write runtime/tl_notes.tsv
    tl_lines = [
        '# Divi-Dead Translator Notes (auto-generated with exact post-relocation byte offsets)',
        '# Format: SCRIPT_NAME<TAB>OFFSET<TAB>NOTE_TEXT',
    ]
    for stem, off, txt in sorted(all_tl_note_rows, key=lambda r: (r[0], r[1])):
        tl_lines.append(f'{stem}\t0x{off:04x}\t{txt}')
    tl_tsv = runtime_dir / 'tl_notes.tsv'
    tl_tsv.write_text('\n'.join(tl_lines) + '\n', encoding='utf-8')

    # End-to-end verification of out/SG.DL1
    entries = dl1_tool.read_dl1_index(out_dl1)
    assert len(entries) == 966, f'Expected 966 entries in SG.DL1, got {len(entries)}'
    by_name = {e['name'].upper(): e for e in entries}
    with open(out_dl1, 'rb') as f:
        for name, expected_bytes in overrides.items():
            ent = by_name[name.upper()]
            f.seek(ent['offset'])
            blob = f.read(ent['size'])
            assert blob == expected_bytes, f'Byte mismatch in SG.DL1 for {name}'
            if name.upper().endswith('.AB'):
                _, bad = ab_tool.parse_ab(blob)
                assert not bad, f'Bad pointers in packed {name}: {bad}'
            elif name.upper().endswith('.BMP'):
                raw_bmp = dl1_tool.lz_decompress(blob) if blob[:2] == b'LZ' else blob
                assert raw_bmp[:2] == b'BM', f'Invalid BMP {name}'

    print(
        f'COMPILED & VERIFIED {out_dl1} (+ runtime/SG.DL1):\n'
        f'  Blocks loaded:    {len(translated_blocks)}\n'
        f'  Scripts patched:  {compiled_scripts}\n'
        f'  Strings replaced: {total_replaced:,} (+{total_split_boxes} multi-box splits)\n'
        f'  Pointers checked: {total_ptrs_verified:,} (0 bad)\n'
        f'  Uncensored CGs:   {len(UNCENSORED_CGS)}\n'
        f'  English maps:     {english_maps}\n'
        f'  TL Notes emitted: {len(all_tl_note_rows)} -> {tl_tsv}'
    )


def main():
    p = argparse.ArgumentParser(description='Divi-Dead Translation Engine')
    sub = p.add_subparsers(dest='cmd', required=True)

    sub.add_parser('init', help='Extract all 469 JP .AB scripts, deduplicate, export speakers & TM candidates')

    pp = sub.add_parser('pack', help='Pack canonical scripts into ~140-line translation blocks')
    pp.add_argument('--block-size', type=int, default=140, help='Target LLM lines per block (default: 140)')

    pr = sub.add_parser('render-prompt', help='Print the compact worker prompt for one block')
    pr.add_argument('block_id')

    pv = sub.add_parser('validate', help='Run strict automated QA on block output(s)')
    pv.add_argument('blocks', nargs='*')
    pv.add_argument('--all', action='store_true')

    pc = sub.add_parser('compile', help='Compile translated scripts + TM + uncensored CGs into SG.DL1')
    pc.add_argument('--only-translated', action='store_true', help='Only patch scripts with translated blocks (pilot mode)')
    pc.add_argument('--base-dl1', type=Path, default=None, help='Path to original JP SG.DL1 (auto-discovered under raw/ by default)')

    args = p.parse_args()
    if args.cmd == 'init':
        cmd_init(args)
    elif args.cmd == 'pack':
        cmd_pack(args)
    elif args.cmd == 'render-prompt':
        cmd_render_prompt(args)
    elif args.cmd == 'validate':
        cmd_validate(args)
    elif args.cmd == 'compile':
        cmd_compile(args)


if __name__ == '__main__':
    main()
