#!/usr/bin/env python3
"""Clean C's Ware .DL1 archive extractor, repacker, and LZ77 codec for Divi-Dead."""

import argparse
import os
import struct
import sys
from pathlib import Path

DL1_MAGIC = b'DL1.0\x1a\x00\x00'


def lz_decompress(data: bytes) -> bytes:
    """Decompress a C's Ware 'LZ'-prefixed blob (or return data unchanged if not LZ)."""
    if len(data) < 10 or data[:2] != b'LZ':
        return data
    comp_size, uncomp_size = struct.unpack_from('<II', data, 2)
    src = data[10:10 + comp_size]
    ring = bytearray(0x1000)
    rinp = 0xFEE
    out = bytearray()
    i = 0
    n = len(src)
    while i < n and len(out) < uncomp_size:
        ctrl = src[i]
        i += 1
        for bit in range(8):
            if len(out) >= uncomp_size or i >= n:
                break
            if (ctrl >> bit) & 1:
                b = src[i]
                i += 1
                out.append(b)
                ring[rinp] = b
                rinp = (rinp + 1) & 0xFFF
            else:
                if i + 1 >= n:
                    break
                d = src[i] | (src[i + 1] << 8)
                i += 2
                pos = (d & 0xFF) | ((d >> 4) & 0xF00)
                length = ((d >> 8) & 0xF) + 3
                for _ in range(length):
                    if len(out) >= uncomp_size:
                        break
                    b = ring[pos]
                    out.append(b)
                    ring[rinp] = b
                    pos = (pos + 1) & 0xFFF
                    rinp = (rinp + 1) & 0xFFF
    return bytes(out)


def lz_compress_stream(data: bytes) -> bytes:
    """Compress raw bytes into a C's Ware LZ77 stream (without the 10-byte LZ header)."""
    ring = bytearray(0x1000)
    rinp = 0xFEE
    out = bytearray()
    pos = 0
    ln = len(data)
    ops = []

    # Hash table for fast 3-byte match lookup: key = 3 bytes -> list of ring positions
    # Keeping it simple and exact with bounded bucket size for speed.
    buckets = {}

    def put_ring(b: int):
        nonlocal rinp
        ring[rinp] = b
        rinp = (rinp + 1) & 0xFFF

    # Note: for small files like .AB scripts (<100KB), hash-accelerated search is instant
    # and matches the exact ring buffer semantics.
    # For simplicity and 100% fidelity on ring state, maintain recent positions per 3-byte key.
    while pos < ln:
        best_len = 0
        best_pos = 0
        if pos + 2 < ln:
            key = data[pos:pos + 3]
            candidates = buckets.get(key)
            if candidates:
                # Check most recent positions first (up to 64 candidates)
                for cand_rinp in reversed(candidates[-64:]):
                    # Verify ring currently holds this 3-byte sequence at cand_rinp
                    p = cand_rinp
                    ml = 0
                    while ml < 18 and pos + ml < ln and p != rinp and ring[p] == data[pos + ml]:
                        ml += 1
                        p = (p + 1) & 0xFFF
                    if ml > best_len:
                        best_len = ml
                        best_pos = cand_rinp
                        if best_len >= 18:
                            break
            # Also check zero-initialized ring match (very common in padding)
            if best_len < 3 and data[pos] == 0 and data[pos + 1] == 0 and data[pos + 2] == 0:
                # Find any zero run in ring starting at 0 (ring starts zeroed before rinp)
                p = 0
                ml = 0
                while ml < 18 and pos + ml < ln and ring[p] == 0 and data[pos + ml] == 0:
                    ml += 1
                    p = (p + 1) & 0xFFF
                if ml >= 3 and ml > best_len:
                    best_len = ml
                    best_pos = 0

        if best_len >= 3:
            lc = best_len - 3
            d = (best_pos & 0xFF) | ((best_pos & 0xF00) << 4) | (lc << 8)
            ops.append((False, d))
            for k in range(best_len):
                cur_pos = pos + k
                if cur_pos + 2 < ln:
                    k3 = data[cur_pos:cur_pos + 3]
                    lst = buckets.get(k3)
                    if lst is None:
                        buckets[k3] = [rinp]
                    else:
                        lst.append(rinp)
                        if len(lst) > 128:
                            del lst[:64]
                put_ring(data[cur_pos])
            pos += best_len
        else:
            if pos + 2 < ln:
                k3 = data[pos:pos + 3]
                lst = buckets.get(k3)
                if lst is None:
                    buckets[k3] = [rinp]
                else:
                    lst.append(rinp)
                    if len(lst) > 128:
                        del lst[:64]
            ops.append((True, data[pos]))
            put_ring(data[pos])
            pos += 1

        if len(ops) == 8:
            ctrl = sum(1 << idx for idx, (lit, _) in enumerate(ops) if lit)
            out.append(ctrl)
            for lit, val in ops:
                if lit:
                    out.append(val & 0xFF)
                else:
                    out.append(val & 0xFF)
                    out.append((val >> 8) & 0xFF)
            ops.clear()

    if ops:
        ctrl = sum(1 << idx for idx, (lit, _) in enumerate(ops) if lit)
        out.append(ctrl)
        for lit, val in ops:
            if lit:
                out.append(val & 0xFF)
            else:
                out.append(val & 0xFF)
                out.append((val >> 8) & 0xFF)

    return bytes(out)


def lz_compress(data: bytes) -> bytes:
    """Wrap raw bytes with the 10-byte C's Ware LZ header."""
    comp = lz_compress_stream(data)
    return b'LZ' + struct.pack('<II', len(comp), len(data)) + comp


def read_dl1_index(path: Path):
    """Return list of dicts {name, offset, size} from a .DL1 archive."""
    with open(path, 'rb') as f:
        header = f.read(16)
        if header[:6] != b'DL1.0\x1a':
            raise ValueError(f'Invalid DL1 header in {path}: {header[:6]!r}')
        count, index_offset = struct.unpack_from('<HI', header, 8)
        f.seek(index_offset)
        entries = []
        cur_off = 0x10
        for _ in range(count):
            rec = f.read(16)
            raw_name = rec[:12].split(b'\x00', 1)[0].decode('ascii', errors='replace')
            size = struct.unpack_from('<I', rec, 12)[0]
            entries.append({'name': raw_name, 'offset': cur_off, 'size': size})
            cur_off += size
    return entries


def extract_dl1(dl1_path: Path, out_dir: Path, decompress: bool = False):
    out_dir.mkdir(parents=True, exist_ok=True)
    entries = read_dl1_index(dl1_path)
    lz_count = 0
    with open(dl1_path, 'rb') as f:
        for e in entries:
            f.seek(e['offset'])
            blob = f.read(e['size'])
            if blob[:2] == b'LZ':
                lz_count += 1
                if decompress:
                    blob = lz_decompress(blob)
            (out_dir / e['name']).write_bytes(blob)
    print(f'Extracted {len(entries)} files ({lz_count} LZ-compressed) from {dl1_path} -> {out_dir}')


def repack_dl1(base_dl1: Path, overrides: dict[str, bytes], out_dl1: Path):
    """Repack base_dl1, replacing any entry whose uppercase name is in overrides.

    override values are exact bytes to store in the DL1 entry (already LZ-wrapped
    if desired, or raw).
    """
    entries = read_dl1_index(base_dl1)
    upper_overrides = {k.upper(): v for k, v in overrides.items()}
    out_dl1.parent.mkdir(parents=True, exist_ok=True)

    replaced = 0
    new_sizes = []
    with open(base_dl1, 'rb') as fin, open(out_dl1, 'wb') as fout:
        fout.write(b'\x00' * 16)  # placeholder header
        for e in entries:
            key = e['name'].upper()
            if key in upper_overrides:
                blob = upper_overrides[key]
                replaced += 1
            else:
                fin.seek(e['offset'])
                blob = fin.read(e['size'])
            fout.write(blob)
            new_sizes.append((e['name'], len(blob)))

        index_offset = fout.tell()
        for name, size in new_sizes:
            nb = name.encode('ascii')[:12]
            fout.write(nb + b'\x00' * (12 - len(nb)))
            fout.write(struct.pack('<I', size))

        fout.seek(0)
        fout.write(DL1_MAGIC)
        fout.write(struct.pack('<HI', len(new_sizes), index_offset))
        fout.write(b'\x00\x00')

    print(f'Repacked {out_dl1} ({len(new_sizes)} files, {replaced} replaced)')


def main():
    p = argparse.ArgumentParser(description='C\'s Ware .DL1 archive tool')
    sub = p.add_subparsers(dest='cmd', required=True)

    pe = sub.add_parser('extract')
    pe.add_argument('dl1', type=Path)
    pe.add_argument('out_dir', type=Path)
    pe.add_argument('--decompress', action='store_true', help='Decompress LZ-wrapped entries')

    pr = sub.add_parser('repack')
    pr.add_argument('base_dl1', type=Path)
    pr.add_argument('override_dir', type=Path)
    pr.add_argument('out_dl1', type=Path)

    args = p.parse_args()
    if args.cmd == 'extract':
        extract_dl1(args.dl1, args.out_dir, decompress=args.decompress)
    elif args.cmd == 'repack':
        overrides = {}
        for item in args.override_dir.iterdir():
            if item.is_file():
                overrides[item.name] = item.read_bytes()
        repack_dl1(args.base_dl1, overrides, args.out_dl1)


if __name__ == '__main__':
    main()
