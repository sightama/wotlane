#!/usr/bin/env python3
# ABOUTME: Sizes a server-to-client scene stream from the game's WOTM_SCENEBYTES file (one record per published Scene snapshot):
# ABOUTME: bytes per frame raw, compressed, XOR delta against the previous frame plus compression, and with the previous frame as dictionary.
"""Bytes per frame of the Scene snapshot the renderer draws from.

Record a fight with WOTM_SCENEBYTES=<file> (a build with native/wotm_scenebytes.hpp hooked where wotm_live.inc publishes the
snapshot; docs/investigacoes/2026-12-05/scale-measurements/), then:

    python3 tools/scene_bytes.py <file> [--hz 60|30] [--skip N] [--no-brotli] [--csv out.csv]

Columns (bytes per frame unless said otherwise):
  raw         the record as written (full precision floats, no quantization)
  zstd        each frame compressed alone (zstd level 3; zlib level 6 when this Python has no zstd): a keyframe
  zstd_xor    each section XORed with the previous frame's section of the same tag (zero-extended), then compressed: a simple delta
  zstd_prev   compressed with the previous frame as a raw dictionary (finds moved and reordered items too)
  brotli      the brotli command (quality 5) on each frame alone, when installed (--no-brotli skips it; one process per frame)
Rates are at --hz frames per second (60 for a 1 vs 1, 30 at 3 or more players online).
"""
import argparse
import csv
import shutil
import statistics
import struct
import subprocess
import sys
import zlib
from dataclasses import dataclass, field
from pathlib import Path

MAGIC = b'SCNB'
NAMES = {1: 'items', 2: 'sky', 3: 'overlay', 4: 'hud', 5: 'hp', 6: 'hpOverlay', 7: 'palettes', 8: 'sprites', 9: 'particles',
         10: 'flares', 11: 'shadows', 12: 'screenRects', 13: 'screenPolys', 14: 'anchors', 15: 'lights+fog+camera',
         16: 'photoLights', 20: 'view 1', 21: 'view 2', 22: 'view 3', 30: 'chase view'}


@dataclass
class Section:
    count: int
    body: bytes


@dataclass
class Frame:
    g: int
    size: int
    sections: dict = field(default_factory=dict)   # tag -> Section, in record order


def parse(data):
    """The records in a WOTM_SCENEBYTES file; a record cut off at the end (the game was killed mid-write) is dropped."""
    frames, at = [], 0
    while at + 12 <= len(data):
        if data[at:at + 4] != MAGIC:
            raise ValueError(f'no record at byte {at}')
        g, n = struct.unpack_from('<II', data, at + 4)
        end = at + 12 + n
        if end > len(data):
            break
        f = Frame(g, 12 + n)
        p = at + 12
        while p < end:
            tag, count, length = struct.unpack_from('<BII', data, p)
            f.sections[tag] = Section(count, data[p + 9:p + 9 + length])
            p += 9 + length
        frames.append(f)
        at = end
    return frames


def raw_record(f):
    body = b''.join(struct.pack('<BII', t, s.count, len(s.body)) + s.body for t, s in f.sections.items())
    return MAGIC + struct.pack('<II', f.g, len(body)) + body


def xor_delta(prev, cur):
    """cur's record with each section body XORed with prev's body of the same tag (zero-extended); headers stay as they are."""
    out = bytearray(MAGIC + struct.pack('<II', cur.g, cur.size - 12))
    for t, s in cur.sections.items():
        out += struct.pack('<BII', t, s.count, len(s.body))
        old = prev.sections[t].body if prev and t in prev.sections else b''
        n = min(len(old), len(s.body))
        x = (int.from_bytes(s.body[:n], 'little') ^ int.from_bytes(old[:n], 'little')).to_bytes(n, 'little')
        out += x + s.body[n:]
    return bytes(out)


def compressors():
    """name -> fn(data, dictionary=None) giving compressed bytes: zstd when this Python has it (3.14+), always zlib."""
    comps = {}
    try:
        from compression import zstd

        def zstd_c(data, dictionary=None):
            if dictionary is None:
                return zstd.compress(data, level=3)
            return zstd.compress(data, level=3, zstd_dict=zstd.ZstdDict(dictionary, is_raw=True))
        comps['zstd'] = zstd_c
    except ImportError:
        pass

    def zlib_c(data, dictionary=None):
        c = zlib.compressobj(6, zdict=dictionary[-32768:]) if dictionary else zlib.compressobj(6)
        return c.compress(data) + c.flush()
    comps['zlib'] = zlib_c
    return comps


def brotli_size(data, quality=5):
    r = subprocess.run(['brotli', '-c', '-q', str(quality)], input=data, capture_output=True, check=True)
    return len(r.stdout)


def measure(frames, comps, brotli=False):
    """One row per frame: g, raw and, per compressor c, c (alone), c_xor (XOR delta) and c_prev (previous frame as dictionary)."""
    rows, prev, prev_raw = [], None, None
    for f in frames:
        raw = raw_record(f)
        row = {'g': f.g, 'raw': len(raw)}
        delta = xor_delta(prev, f) if prev else raw
        for name, fn in comps.items():
            alone = len(fn(raw))
            row[name] = alone
            row[name + '_xor'] = len(fn(delta)) if prev else alone
            row[name + '_prev'] = len(fn(raw, prev_raw)) if prev else alone
        if brotli:
            row['brotli'] = brotli_size(raw)
        rows.append(row)
        prev, prev_raw = f, raw
    return rows


def summarize(rows, columns, hz):
    out = {'frames': len(rows)}
    for c in columns:
        v = sorted(r[c] for r in rows)
        mean = statistics.fmean(v)
        out[c] = {'mean': mean, 'median': statistics.median(v), 'p95': v[min(len(v) - 1, int(0.95 * len(v)))], 'max': v[-1],
                  'kbit_s': mean * hz * 8 / 1000}
    return out


def breakdown(frames):
    """Mean raw bytes per frame of each section (header included), by name."""
    total = {}
    for f in frames:
        for t, s in f.sections.items():
            name = NAMES.get(t, f'tag {t}')
            total[name] = total.get(name, 0) + 9 + len(s.body)
    return {k: v / len(frames) for k, v in total.items()}


def counts(frames):
    """Mean element count per frame of the main sections."""
    out = {}
    for t in (1, 7, 8, 9, 11):
        out[NAMES[t]] = statistics.fmean(f.sections[t].count if t in f.sections else 0 for f in frames)
    return out


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('file')
    ap.add_argument('--hz', type=float, default=60, help='frames per second for the rates (default 60)')
    ap.add_argument('--skip', type=int, default=0, help='drop the first N records (loading, intro camera)')
    ap.add_argument('--no-brotli', action='store_true', help='skip the brotli command (slow: one process per frame)')
    ap.add_argument('--csv', help='write the per-frame rows here')
    a = ap.parse_args(argv)
    frames = parse(Path(a.file).read_bytes())[a.skip:]
    if not frames:
        raise SystemExit(f'{a.file}: no complete record after --skip {a.skip}')
    comps = compressors()
    brotli = not a.no_brotli and shutil.which('brotli') is not None
    rows = measure(frames, comps, brotli)
    cols = ['raw'] + [n + s for n in comps for s in ('', '_xor', '_prev')] + (['brotli'] if brotli else [])
    s = summarize(rows[1:] if len(rows) > 1 else rows, cols, a.hz)
    lines = [f'{a.file}: frames {len(frames)} (g {frames[0].g}..{frames[-1].g}), rates at {a.hz:g} Hz',
             f'{"column":<11} {"mean B":>9} {"median":>9} {"p95":>9} {"max":>9} {"kbit/s":>9}']
    for c in cols:
        v = s[c]
        lines.append(f'{c:<11} {v["mean"]:9.0f} {v["median"]:9.0f} {v["p95"]:9.0f} {v["max"]:9.0f} {v["kbit_s"]:9.0f}')
    lines.append('raw bytes per frame by section: ' + ', '.join(f'{k} {v:.0f}' for k, v in sorted(breakdown(frames).items(), key=lambda kv: -kv[1])))
    lines.append('mean count per frame: ' + ', '.join(f'{k} {v:.1f}' for k, v in counts(frames).items()))
    out = '\n'.join(lines)
    print(out)
    if a.csv:
        with open(a.csv, 'w', newline='') as fh:
            w = csv.DictWriter(fh, fieldnames=['g'] + cols)
            w.writeheader()
            w.writerows(rows)
    return out


if __name__ == '__main__':
    main(sys.argv[1:])
