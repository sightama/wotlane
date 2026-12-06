#!/usr/bin/env python3
# ABOUTME: Reports which disc files make up the 1 MiB chunks of the boot, of a stage and of a monster (web/boot_chunks.json,
# ABOUTME: web/match_chunks.json), with raw and brotli sizes, to see what a first load downloads and what could wait.
"""Usage: python3 tools/web_chunk_report.py <game.iso> <chunk data dir> [--stage N] [--monsters A,B] [--costume C]

  game.iso        the disc image
  chunk data dir  the folder holding index.json and <digest>/<n>.bin(.br) (scripts/split_disc.py, brotli copies of the chunks used)
Prints, per set (boot, stage, each monster): the chunks, raw MiB, brotli MiB (a chunk without a .br counts raw) and the files
that cover them with the bytes each puts in those chunks. Chunks shared with an earlier set are marked and not counted again."""
import argparse
import json
import os
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from web_match_chunks import iso_files  # noqa: E402

MIB = 1 << 20


def wire_size(data_dir, digest, n):
    raw = os.path.join(data_dir, digest, f'{n}.bin')
    br = raw + '.br'
    return os.path.getsize(br) if os.path.exists(br) else os.path.getsize(raw)


def covering(files, n):
    lo, hi = n * MIB, (n + 1) * MIB
    out = []
    for lba, size, name in files:
        start = lba * 2048
        overlap = min(hi, start + size) - max(lo, start)
        if overlap > 0:
            out.append((name, overlap))
    return out


def report(title, chunks, files, data_dir, digest, seen):
    new = [n for n in chunks if n not in seen]
    raw = len(new) * MIB
    wire = sum(wire_size(data_dir, digest, n) for n in new)
    print(f'\n== {title}: {len(chunks)} chunks ({len(chunks) - len(new)} already counted), {raw / MIB:.0f} MiB raw, {wire / MIB:.1f} MiB brotli')
    by_file = {}
    for n in new:
        for name, b in covering(files, n):
            by_file[name] = by_file.get(name, 0) + b
    for name, b in sorted(by_file.items(), key=lambda kv: -kv[1])[:14]:
        print(f'   {b / MIB:6.2f} MiB  {name}')
    seen.update(new)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('iso')
    p.add_argument('data_dir')
    p.add_argument('--stage', type=int, default=1)
    p.add_argument('--monsters', default='3,1')
    p.add_argument('--costume', type=int, default=0)
    a = p.parse_args()
    web = Path(__file__).resolve().parent.parent / 'web'
    boot = json.loads((web / 'boot_chunks.json').read_text())
    match = json.loads((web / 'match_chunks.json').read_text())
    index = json.loads(Path(a.data_dir, 'index.json').read_text())
    digest = index['files']['game.iso']['digest']
    files = sorted(iso_files(a.iso))
    seen = set()
    report('boot (game.iso part; SCUS_971.97 is the ELF, counted apart)', boot['game.iso'], files, a.data_dir, digest, seen)
    report(f'stage {a.stage}', match['stages'][str(a.stage)], files, a.data_dir, digest, seen)
    for m in a.monsters.split(','):
        entry = match['monsters'][m]
        report(f'monster {m} (all + costume {a.costume})', sorted(set(entry['all']) | set(entry['costumes'][a.costume])), files, a.data_dir, digest, seen)
    elf = index['files']['SCUS_971.97']['digest']
    elf_wire = sum(wire_size(a.data_dir, elf, n) for n in boot['SCUS_971.97'])
    print(f'\n== SCUS_971.97 (the game code): {len(boot["SCUS_971.97"])} chunks, {elf_wire / MIB:.1f} MiB brotli')


if __name__ == '__main__':
    main()
