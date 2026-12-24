#!/usr/bin/env python3
# ABOUTME: Reads the round trip's WOTM_THIN_BYTESLOG (one row per seat's frame, packed as the server packs it) into the median and 95th
# ABOUTME: percentile of each part's packed bytes, the frames sent alone apart, and the wire with its message framing, per seat group.
"""Where a thin client's stream goes, part by part.

Record with the native round trip (WOTM_THIN_SELFTEST=1, e.g. sh tools/thin_cut_measure.sh --env WOTM_THIN_BYTESLOG=<file>), then:

    python3 tools/thin_bytes.py <file> [--hz 30] [--skip 300] [--seats 1,5,6]

Each row of the log is one seat's frame: its bytes raw, packed whole with zstd against that seat's frame before (as Server::sendScenes
sends it to a client following that seat; the first frame and one every 300 go alone), and each part (palettes, draw items, ...)
packed alone against its own the frame before, with its count of things. Parts packed apart do not add up to the whole: they show
where the bytes are, the whole is what goes.

Seats are grouped: seat 1 (the copy's own view), seats 2-4 (its other game views) and the chase seats (5 and up). Per group: the whole
frame's median and 95th percentile, the frames sent alone and the ones sent against the frame before apart, each part's median and
95th percentile (packed, raw, and its count of things), and the wire at --hz: the mean frame (alone ones included) with its framing,
each 32 KB part's ScenePart header and its WebSocket header. TCP, IP and TLS add about 4% more on top, not counted here.
"""
import argparse
import csv
import io
import math
import statistics
import sys
from pathlib import Path

PARTS = ['palettes', 'items', 'sprites', 'shadows', 'rects', 'polys', 'text', 'particles', 'sound', 'rest']
LABELS = {'palettes': 'palettes (bones)', 'items': 'draw items', 'sprites': 'sprites', 'shadows': 'shadows', 'rects': 'bars and fades',
          'polys': 'HUD polygons', 'text': 'text', 'particles': 'particles', 'sound': 'sounds', 'rest': 'the rest (camera, lights, fog)'}
PART_BYTES = 32 * 1024        # proto::kSnapshotPartBytes
SCENE_PART_HEADER = 1 + 1 + 4 * 4   # type, seat, frame, total, offset, size (proto::encodePart)
GROUPS = ['seat 1', 'seats 2-4', 'chase seats']


def parse(text):
    """The log's rows as dicts of ints; a row cut off at the end (the game was ended mid-write: no newline after it) is dropped."""
    if not text.endswith('\n'):
        text = text[:text.rfind('\n') + 1]
    reader = csv.reader(io.StringIO(text))
    header = next(reader, None)
    if not header or header[:5] != ['frame', 'seat', 'alone', 'raw', 'packed']:
        raise ValueError('not a WOTM_THIN_BYTESLOG file (no frame,seat,alone,raw,packed header)')
    rows = []
    for cells in reader:
        if len(cells) != len(header):
            continue
        rows.append({k: int(v) for k, v in zip(header, cells)})
    return rows


def group_of(seat):
    return 'seat 1' if seat == 1 else 'seats 2-4' if seat <= 4 else 'chase seats'


def median(values):
    return statistics.median(values)


def p95(values):
    """Nearest rank: the smallest value at or past 95% of them."""
    s = sorted(values)
    return s[max(0, math.ceil(0.95 * len(s)) - 1)]


def websocket_header(n):
    return 2 if n < 126 else 4 if n <= 0xFFFF else 10


def framing(packed):
    """Bytes the messages add to a packed frame of `packed` bytes: per 32 KB part, its ScenePart header and its WebSocket header."""
    total, at = 0, 0
    while at < packed or at == 0:
        n = min(PART_BYTES, packed - at)
        total += SCENE_PART_HEADER + websocket_header(SCENE_PART_HEADER + n)
        at += PART_BYTES
    return total


def mbit(bytes_per_frame, hz):
    return bytes_per_frame * 8 * hz / 1e6


def summarize(rows, skip=300, hz=30, seats=None):
    """Per seat group, past the first `skip` frames: {group: {frames, alone, packed_median, ...}}."""
    first = min((r['frame'] for r in rows), default=0)
    out = {}
    for g in GROUPS:
        rs = [r for r in rows if group_of(r['seat']) == g and r['frame'] - first >= skip and (seats is None or r['seat'] in seats)]
        if not rs:
            continue
        packed = [r['packed'] for r in rs]
        alone = [r['packed'] for r in rs if r['alone']]
        deltas = [r['packed'] for r in rs if not r['alone']]
        wire = [p + framing(p) for p in packed]
        s = {
            'frames': len(rs), 'seats': sorted({r['seat'] for r in rs}),
            'raw_median': median([r['raw'] for r in rs]),
            'packed_median': median(packed), 'packed_p95': p95(packed),
            'alone': len(alone), 'alone_median': median(alone) if alone else None,
            'delta_median': median(deltas) if deltas else None, 'delta_p95': p95(deltas) if deltas else None,
            'mbit_mean': mbit(statistics.fmean(wire), hz), 'mbit_median': mbit(median(wire), hz), 'mbit_p95': mbit(p95(wire), hz),
            'parts': {},
        }
        for p in PARTS:
            k = [r[f'{p}_packed'] for r in rs]
            s['parts'][p] = {'median': median(k), 'p95': p95(k), 'mean': statistics.fmean(k), 'raw_median': median([r[f'{p}_raw'] for r in rs]),
                             'n_median': median([r[f'{p}_n'] for r in rs])}
        out[g] = s
    return out


def kb(n):
    return '-' if n is None else f'{n / 1024:.1f}'


def report(summary, hz=30):
    lines = []
    for g, s in summary.items():
        lines.append(f'## {g} (seats {",".join(map(str, s["seats"]))}): {s["frames"]} frames')
        lines.append(f'whole frame packed: median {kb(s["packed_median"])} KB, p95 {kb(s["packed_p95"])} KB (raw median {kb(s["raw_median"])} KB); '
                     f'against the frame before: median {kb(s["delta_median"])}, p95 {kb(s["delta_p95"])} KB; '
                     f'{s["alone"]} sent alone, median {kb(s["alone_median"])} KB')
        lines.append(f'wire at {hz} Hz with framing: mean {s["mbit_mean"]:.2f} Mbit/s, median frame {s["mbit_median"]:.2f}, '
                     f'p95 frame {s["mbit_p95"]:.2f}')
        total = sum(v['mean'] for v in s['parts'].values()) or 1
        lines.append('')
        lines.append('| part | packed median KB | packed p95 KB | share of the parts (mean) | Mbit/s (mean) | raw median KB | things (median) |')
        lines.append('|---|---|---|---|---|---|---|')
        for p in sorted(PARTS, key=lambda p: -s['parts'][p]['mean']):
            v = s['parts'][p]
            lines.append(f'| {LABELS[p]} | {kb(v["median"])} | {kb(v["p95"])} | {100 * v["mean"] / total:.0f}% | {mbit(v["mean"], hz):.2f} | '
                         f'{kb(v["raw_median"])} | {v["n_median"]:g} |')
        lines.append('')
    return '\n'.join(lines)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('log', type=Path, help='a WOTM_THIN_BYTESLOG file')
    ap.add_argument('--hz', type=int, default=30, help='frames a second the client gets (default 30)')
    ap.add_argument('--skip', type=int, default=300, help='frames left out at the start: loading and the intro (default 300)')
    ap.add_argument('--seats', help='comma list of seats to count (default every seat in the log)')
    a = ap.parse_args()
    try:
        rows = parse(a.log.read_text())
    except (OSError, ValueError) as e:
        sys.exit(f'thin_bytes: {e}')
    seats = {int(x) for x in a.seats.split(',')} if a.seats else None
    summary = summarize(rows, skip=a.skip, hz=a.hz, seats=seats)
    if not summary:
        sys.exit(f'thin_bytes: no rows past --skip {a.skip} in {a.log} ({len(rows)} rows in all)')
    print(report(summary, a.hz))


if __name__ == '__main__':
    main()
