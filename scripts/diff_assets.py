#!/usr/bin/env python3
"""Compare unpacked JP (work/jp_sg/) and EN (work/en_sg/) SG.DL1 assets."""

import hashlib
import json
import struct
import sys
from collections import Counter, defaultdict
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from dl1_tool import lz_decompress
from ab_tool import parse_ab


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def bmp_info(data: bytes):
    if len(data) >= 26 and data[:2] == b'BM':
        w, h = struct.unpack_from('<ii', data, 18)
        bpp = struct.unpack_from('<H', data, 28)[0] if len(data) >= 30 else 0
        return f'BMP {w}x{abs(h)} {bpp}bpp'
    return None


def main():
    jp_dir = Path('work/jp_sg')
    en_dir = Path('work/en_sg')

    jp_files = {p.name.upper(): p for p in jp_dir.iterdir() if p.is_file()}
    en_files = {p.name.upper(): p for p in en_dir.iterdir() if p.is_file()}

    jp_only = sorted(set(jp_files) - set(en_files))
    en_only = sorted(set(en_files) - set(jp_files))
    common = sorted(set(jp_files) & set(en_files))

    case_diffs = [k for k in common if jp_files[k].name != en_files[k].name]

    identical_raw = []
    identical_decomp_only = []
    diff_images = []
    diff_ab = []
    diff_other = []

    ext_counts_identical = Counter()
    ext_counts_diff = Counter()

    ab_audit = []
    ab_parse_errors = []

    for key in common:
        jp_p = jp_files[key]
        en_p = en_files[key]
        jp_raw = jp_p.read_bytes()
        en_raw = en_p.read_bytes()
        ext = jp_p.suffix.upper()

        jp_lz = jp_raw[:2] == b'LZ'
        en_lz = en_raw[:2] == b'LZ'

        jp_h_raw = sha256(jp_raw)
        en_h_raw = sha256(en_raw)

        if jp_h_raw == en_h_raw:
            identical_raw.append((key, ext, len(jp_raw), jp_lz))
            ext_counts_identical[ext] += 1
            if ext == '.AB':
                ab_audit.append({
                    'name': key, 'identical': True,
                    'jp_size': len(jp_raw), 'en_size': len(en_raw),
                })
            continue

        jp_dec = lz_decompress(jp_raw) if jp_lz else jp_raw
        en_dec = lz_decompress(en_raw) if en_lz else en_raw
        jp_h_dec = sha256(jp_dec)
        en_h_dec = sha256(en_dec)

        if jp_h_dec == en_h_dec:
            identical_decomp_only.append((key, ext, len(jp_raw), len(en_raw), jp_lz, en_lz))
            ext_counts_identical[ext] += 1
            continue

        ext_counts_diff[ext] += 1
        if ext == '.AB':
            rec = {
                'name': key,
                'identical': False,
                'jp_size': len(jp_raw),
                'en_size': len(en_raw),
                'jp_lz': jp_lz,
                'en_lz': en_lz,
            }
            try:
                jp_ins, jp_bad = parse_ab(jp_dec)
                en_ins, en_bad = parse_ab(en_dec)
                jp_ops = [i.opcode for i in jp_ins]
                en_ops = [i.opcode for i in en_ins]
                rec['jp_insns'] = len(jp_ins)
                rec['en_insns'] = len(en_ins)
                rec['jp_bad_ptrs'] = len(jp_bad)
                rec['en_bad_ptrs'] = len(en_bad)
                rec['same_opcode_seq'] = (jp_ops == en_ops)
                # Compare non-text args if same opcode seq
                if jp_ops == en_ops:
                    non_text_diffs = 0
                    for ji, ei in zip(jp_ins, en_ins):
                        for sp, jv, ev in zip(ji.arg_specs, ji.args, ei.args):
                            if sp in ('B', 'H', 'I', 'S') and jv != ev:
                                non_text_diffs += 1
                    rec['non_text_arg_diffs'] = non_text_diffs
                else:
                    rec['jp_text_ops'] = sum(1 for i in jp_ins if 'T' in i.arg_specs)
                    rec['en_text_ops'] = sum(1 for i in en_ins if 'T' in i.arg_specs)
                    # Check if non-TEXT opcodes match
                    jp_nontxt = [(i.opcode, [a for sp, a in zip(i.arg_specs, i.args) if sp in ('B', 'H', 'I', 'S')])
                                 for i in jp_ins if i.opcode != 0x00]
                    en_nontxt = [(i.opcode, [a for sp, a in zip(i.arg_specs, i.args) if sp in ('B', 'H', 'I', 'S')])
                                 for i in en_ins if i.opcode != 0x00]
                    rec['same_nontext_flow'] = (jp_nontxt == en_nontxt)
            except Exception as e:
                ab_parse_errors.append((key, str(e)))
                rec['parse_error'] = str(e)
            ab_audit.append(rec)
            diff_ab.append(rec)
        elif ext in ('.BMP', '.B', '.G', '.MSK') or bmp_info(jp_dec) or bmp_info(en_dec):
            diff_images.append({
                'name': key,
                'ext': ext,
                'jp_raw_size': len(jp_raw),
                'en_raw_size': len(en_raw),
                'jp_dec_size': len(jp_dec),
                'en_dec_size': len(en_dec),
                'jp_lz': jp_lz,
                'en_lz': en_lz,
                'jp_bmp': bmp_info(jp_dec),
                'en_bmp': bmp_info(en_dec),
                'jp_sha': jp_h_dec[:12],
                'en_sha': en_h_dec[:12],
            })
        else:
            diff_other.append({
                'name': key,
                'ext': ext,
                'jp_raw_size': len(jp_raw),
                'en_raw_size': len(en_raw),
                'jp_dec_size': len(jp_dec),
                'en_dec_size': len(en_dec),
                'jp_head': jp_dec[:16].hex(),
                'en_head': en_dec[:16].hex(),
            })

    # Also parse ALL identical .AB files to verify 100% bytecode coverage!
    for key, ext, _, _ in identical_raw:
        if ext == '.AB':
            raw = jp_files[key].read_bytes()
            dec = lz_decompress(raw) if raw[:2] == b'LZ' else raw
            try:
                ins, bad = parse_ab(dec)
                if bad:
                    ab_parse_errors.append((key, f'bad ptrs: {bad[:3]}'))
            except Exception as e:
                ab_parse_errors.append((key, str(e)))

    print('=== SG.DL1 ASSET DIFF REPORT (JP vs EN) ===')
    print(f'JP files: {len(jp_files)} | EN files: {len(en_files)} | Common: {len(common)}')
    print(f'JP-only: {jp_only}')
    print(f'EN-only: {en_only}')
    print(f'Case-only name diffs: {len(case_diffs)}')
    print()
    print(f'Identical (raw SHA-256): {len(identical_raw)}')
    print(f'Identical (after LZ decompress only): {len(identical_decomp_only)}')
    for item in identical_decomp_only[:10]:
        print(f'  decomp-identical: {item}')
    print(f'Identical by extension: {dict(ext_counts_identical)}')
    print(f'Differing by extension: {dict(ext_counts_diff)}')
    print()

    print(f'=== DIFFERING IMAGES / GRAPHICS ({len(diff_images)}) ===')
    for img in diff_images:
        print(f"  {img['name']:14s} | JP: {img['jp_bmp'] or 'raw':18s} ({img['jp_raw_size']:7d}B raw, lz={img['jp_lz']}) "
              f"| EN: {img['en_bmp'] or 'raw':18s} ({img['en_raw_size']:7d}B raw, lz={img['en_lz']})")
    print()

    if diff_other:
        print(f'=== DIFFERING OTHER FILES ({len(diff_other)}) ===')
        for o in diff_other:
            print(f"  {o['name']:14s} | JP: {o['jp_raw_size']}B ({o['jp_head']}) | EN: {o['en_raw_size']}B ({o['en_head']})")
        print()

    total_ab = sum(1 for k in common if jp_files[k].suffix.upper() == '.AB')
    same_ops = sum(1 for r in diff_ab if r.get('same_opcode_seq'))
    diff_ops = [r for r in diff_ab if not r.get('same_opcode_seq') and 'parse_error' not in r]
    same_nontxt = sum(1 for r in diff_ops if r.get('same_nontext_flow'))
    non_text_arg_diff_files = [r for r in diff_ab if r.get('non_text_arg_diffs', 0) > 0]
    bad_ptr_files = [r for r in diff_ab if r.get('jp_bad_ptrs', 0) or r.get('en_bad_ptrs', 0)]

    print(f'=== .AB SCRIPT AUDIT (Total: {total_ab}, Identical: {total_ab - len(diff_ab)}, Differing: {len(diff_ab)}) ===')
    print(f'Parse errors across ALL {total_ab} JP+EN .AB files: {len(ab_parse_errors)}')
    for err in ab_parse_errors[:20]:
        print(f'  PARSE ERROR: {err}')
    print(f'Bad jump/option pointers: {len(bad_ptr_files)}')
    for b in bad_ptr_files[:10]:
        print(f'  BAD PTR: {b}')
    print(f'Differing .AB with IDENTICAL opcode sequence: {same_ops}/{len(diff_ab)}')
    print(f'  of which have non-text arg diffs (e.g. voice/bg/flags): {len(non_text_arg_diff_files)}')
    for r in non_text_arg_diff_files[:15]:
        print(f"    {r['name']}: non_text_arg_diffs={r['non_text_arg_diffs']}")
    print(f'Differing .AB with DIFFERENT opcode sequence: {len(diff_ops)}/{len(diff_ab)}')
    print(f'  of which have IDENTICAL non-TEXT control flow (only TEXT count differs): {same_nontxt}/{len(diff_ops)}')
    flow_diffs = [r for r in diff_ops if not r.get('same_nontext_flow')]
    print(f'  of which have DIFFERENT non-TEXT control flow: {len(flow_diffs)}')
    for r in flow_diffs[:25]:
        print(f"    {r['name']:14s}: JP {r['jp_size']:6d}B ({r['jp_insns']:4d} ins, {r['jp_text_ops']:3d} txt) "
              f"vs EN {r['en_size']:6d}B ({r['en_insns']:4d} ins, {r['en_text_ops']:3d} txt)")

    # Save structured JSON report to work/diff_report.json
    report = {
        'summary': {
            'jp_count': len(jp_files),
            'en_count': len(en_files),
            'identical_raw': len(identical_raw),
            'identical_decomp_only': len(identical_decomp_only),
            'diff_images': len(diff_images),
            'diff_ab': len(diff_ab),
            'diff_other': len(diff_other),
            'ab_parse_errors': len(ab_parse_errors),
        },
        'jp_only': jp_only,
        'en_only': en_only,
        'diff_images': diff_images,
        'diff_other': diff_other,
        'ab_audit': ab_audit,
        'ab_parse_errors': ab_parse_errors,
    }
    Path('work/diff_report.json').write_text(json.dumps(report, indent=2), encoding='utf-8')
    print('\nSaved detailed JSON report to work/diff_report.json')


if __name__ == '__main__':
    main()
