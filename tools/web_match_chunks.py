#!/usr/bin/env python3
# ABOUTME: Writes web/match_chunks.json, the 1 MiB game.iso chunks a fight on each stage and with each monster (every costume) loads,
# ABOUTME: from fight logs of the game (tools/web_match_logs.mjs) and the ISO's directory; the page prefetches them for a lobby's match.
import argparse
import json
import re
import struct
import sys
from pathlib import Path

MIB = 1 << 20
SECTOR = 2048
READ = re.compile(r'(?:disc|sound): LSN (\d+), (\d+) sectors \(ISO\) in [\d.]+ ms(?! FAILED)')
FIGHT = re.compile(r'\[match\] 1: monster (.*), stage (\d+)')
LOADED = 'ready: stage on screen'
COSTUME = re.compile(r'^((?:MON|RST)/[A-Z]+)(\d)(\..*)$')   # MON/LIZARD0.NGP, RST/LIZARD0.AIC: one costume's file
FEW_BANK = re.compile(r'^SND/[A-Z0-9]+_S\.BNK$')   # SND/LIZARD_S.BNK: a sound bank of fights of 2 (SND/LIZRD_LS.BNK for 3 or more)
BANK_IN_CODE = re.compile(rb'([A-Za-z0-9]+_l?s\.bnk)', re.IGNORECASE)   # "Lizrd_ls.bnk" in SoundManager's code


def iso_files(iso):
    """Every file of an ISO9660 image as (first sector, bytes, 'DIR/NAME.EXT')."""
    out = []
    with open(iso, 'rb') as f:
        def walk(lsn, size, prefix):
            f.seek(lsn * SECTOR)
            data = f.read(size)
            i = 0
            while i < len(data):
                n = data[i]
                if n == 0:   # records don't cross a sector: the rest of this one is padding
                    i = (i // SECTOR + 1) * SECTOR
                    continue
                rec = data[i:i + n]
                i += n
                name = rec[33:33 + rec[32]]
                if name in (b'\x00', b'\x01'):   # the directory itself and its parent
                    continue
                ext, length = struct.unpack_from('<I', rec, 2)[0], struct.unpack_from('<I', rec, 10)[0]
                path = prefix + name.decode('ascii').split(';')[0]
                if rec[25] & 2:
                    walk(ext, length, path + '/')
                else:
                    out.append((ext, length, path))
        f.seek(16 * SECTOR)
        root = f.read(SECTOR)[156:156 + 34]
        walk(struct.unpack_from('<I', root, 2)[0], struct.unpack_from('<I', root, 10)[0], '')
    return sorted(out)


def fight_of(lines):
    """(stage, [monster index per player]) from the log's '[match] 1: monster 3:0 (...) and 1:0 (...), stage 1' line."""
    for line in lines:
        m = FIGHT.search(line)
        if m:
            return int(m.group(2)), [int(x) for x in re.findall(r'(\d+):\d+', m.group(1))]
    raise ValueError('no "[match] 1: monster ..." line in the log')


def fight_reads(lines):
    """The fight's load reads as (ms after the match line, first sector, last sector): successful reads from the match line to the
    stage on screen. A log line starts with its time in seconds ('3.88s [match] 1: ...')."""
    start, out = None, []
    for line in lines:
        if FIGHT.search(line):
            start = float(line.split('s ', 1)[0])
        elif LOADED in line:
            break
        m = READ.search(line) if start is not None else None
        if m and int(m.group(2)) > 0:
            out.append((round((float(line.split('s ', 1)[0]) - start) * 1000), int(m.group(1)), int(m.group(1)) + int(m.group(2)) - 1))
    return out


def fight_files(lines, files):
    """The disc files the fight's load read (fight_reads)."""
    read = set()
    for _, first, last in fight_reads(lines):
        read.update(name for lsn, size, name in files if lsn <= last and first <= lsn + max(size - 1, 0) // SECTOR)
    return read


def file_times(lines, files):
    """When the fight's load first reads each disc file: name to ms after the match line (fight_reads)."""
    at = {}
    for ms, first, last in fight_reads(lines):
        for lsn, size, name in files:
            if lsn <= last and first <= lsn + max(size - 1, 0) // SECTOR:
                at.setdefault(name, ms)
    return at


def chunk_times(times, files):
    """Each chunk's first read from `times` (file name to ms, for one list's files): chunk (as a string) to the earliest time of
    those files in it. A chunk another list's file shares does not take that file's time."""
    at = {}
    for name, ms in times.items():
        for c in chunks_of([name], files):
            at[str(c)] = min(at.get(str(c), ms), ms)
    return dict(sorted(at.items(), key=lambda kv: int(kv[0])))


def chunks_of(names, files):
    """The 1 MiB chunks that hold the named files, sorted."""
    wanted = set(names)
    out = set()
    for lsn, size, name in files:
        if name in wanted:
            out.update(range(lsn * SECTOR // MIB, (lsn * SECTOR + max(size, 1) - 1) // MIB + 1))
    return sorted(out)


MUSIC_BYTES = 2 << 20   # native/wotm_snd.hpp kMusicBytes: a stream this big is music, read once the stage is on screen


def kind_of(size, name):
    """What a fight's load reads a file as, in the order it reads them: 0 the stage's and the monsters' own files, 1 sound banks
    (SND/*.BNK), 3 music (VAG/*.VPK of MUSIC_BYTES or more; 2 is a music stream's header, chunk_kinds)."""
    if name.startswith('VAG/') and name.endswith('.VPK') and size >= MUSIC_BYTES:
        return 3
    return 1 if name.startswith('SND/') and name.endswith('.BNK') else 0


def chunk_kinds(chunks, files):
    """The kind (kind_of) of each of `chunks` whose files are not all own files: chunk (as a string) to the earliest kind of the
    files in it, where the chunk with a music stream's first sector holds its header (2), which the load reads before the rest of
    the music. The page prefetches a match's own files first, then its sound banks, then the music headers, then the music."""
    out = {}
    for c in sorted(set(chunks)):
        lo, hi = c * MIB, (c + 1) * MIB
        kinds = [2 if kind_of(size, name) == 3 and lo <= lsn * SECTOR else kind_of(size, name)
                 for lsn, size, name in files if lsn * SECTOR < hi and lo < lsn * SECTOR + max(size, 1)]
        if kinds and min(kinds) > 0:
            out[str(c)] = min(kinds)
    return out


def music_chunks(chunks, files):
    """The `chunks` that only music streams (VAG/*.VPK of MUSIC_BYTES or more) cover: a stage's fight can be on screen without them.
    A chunk that also holds any other file is not one, and neither is one that holds the first sector of a stream of the stage's own
    (one that lies wholly in `chunks`): the game reads each of its streams' header there before the stage is on screen."""
    music = [(lsn, size, name) for lsn, size, name in files if kind_of(size, name) == 3]
    own = [lsn for lsn, size, name in music if set(chunks_of([name], files)) <= set(chunks)]
    out = []
    for c in chunks:
        lo, hi = c * MIB, (c + 1) * MIB
        inside = [name for lsn, size, name in files if lsn * SECTOR < hi and lo < lsn * SECTOR + max(size, 1)]
        header = any(lo <= lsn * SECTOR < hi for lsn in own)
        if inside and not header and all(name in {n for _, _, n in music} for name in inside):
            out.append(c)
    return out


def banks_in_code(code):
    """The sound banks (SND/<NAME>_S.BNK and _LS.BNK) whose file names the game's code (SCUS_971.97's bytes) holds: the ones it can load."""
    return {'SND/' + m.decode('ascii').upper() for m in BANK_IN_CODE.findall(code)}


def read_file(iso, files, name):
    """The bytes of the ISO's file `name`."""
    found = next(((lsn, size) for lsn, size, n in files if n == name), None)
    if found is None:
        raise ValueError(f'{name} is not on {iso}')
    lsn, size = found
    with open(iso, 'rb') as f:
        f.seek(lsn * SECTOR)
        return f.read(size)


def table(monster_logs, stage_logs, files, code):
    """match_chunks.json's content. `monster_logs`: one fight per monster with only that monster in it, all on one stage (what every
    one of them reads is the stage's, not a monster's); `stage_logs`: one fight per stage, with monsters that have a monster log;
    `code`: the game's ELF (with_disc_lists). 'at' gives each list's chunks their first read in that list's own log; a costume no log
    wore takes the times of the costume its monster's log wore."""
    names = {name for _, _, name in files}
    runs, times = {}, {}
    for log in monster_logs:
        stage, monsters = fight_of(log)
        if len(set(monsters)) != 1:
            raise ValueError(f'a monster log must have a single monster, not {monsters}')
        runs[monsters[0]] = fight_files(log, files)
        times[monsters[0]] = file_times(log, files)
    shared = set.intersection(*runs.values()) if runs else set()
    monsters, owned, at = {}, {}, {'stages': {}, 'monsters': {}}
    for m, read in sorted(runs.items()):
        own = read - shared
        base = sorted(n for n in own if not COSTUME.match(n))
        per = {COSTUME.match(n).group(1, 3) for n in own if COSTUME.match(n)}
        costumes = []
        for c in range(10):
            have = [f'{a}{c}{b}' for a, b in sorted(per) if f'{a}{c}{b}' in names]
            if not have:
                break
            costumes.append(have)
        owned[m] = set(base).union(*costumes)
        # its sound bank of fights of 2 (SND/<monster>_S.BNK), which fights of 3 or more read the _LS one ('many') in place of: the
        # chunks only that bank covers (a chunk with any other file of the monster's stays out)
        rest = chunks_of([n for n in base if not FEW_BANK.match(n)], files)
        few = [c for c in chunks_of([n for n in base if FEW_BANK.match(n)], files) if c not in rest]
        monsters[str(m)] = {'all': chunks_of(base, files), 'few': few, 'costumes': [chunks_of(c, files) for c in costumes]}
        worn = sorted({COSTUME.match(n).group(2) for n in own if COSTUME.match(n)})

        def worn_time(name):   # the time of the file itself, or of the same file of the costume the log wore
            a, _, b = COSTUME.match(name).groups()
            return next((times[m][f'{a}{w}{b}'] for w in worn if f'{a}{w}{b}' in times[m]), None)
        mine = {n: times[m][n] for n in base if n in times[m]}
        mine.update({n: worn_time(n) for c in costumes for n in c if worn_time(n) is not None})
        at['monsters'][str(m)] = chunk_times(mine, files)
    stages = {}
    for log in stage_logs:
        stage, players = fight_of(log)
        missing = [m for m in players if m not in owned]
        if missing:
            raise ValueError(f'stage {stage}: no monster log for {missing}')
        own = fight_files(log, files) - set().union(*(owned[m] for m in players))
        stages[str(stage)] = chunks_of(own, files)
        at['stages'][str(stage)] = chunk_times({n: ms for n, ms in file_times(log, files).items() if n in own}, files)
    return with_disc_lists({'stages': stages, 'monsters': monsters, 'at': at}, files, code)


def with_disc_lists(t, files, code):
    """`t` with what the disc's directory tells: 'music', each stage's music chunks (music_chunks), which its list keeps as well (the
    whole-game prefetch wants them), and 'many', the chunks of the low resolution sound banks (SND/*_LS.BNK) that fights of 3 fighters
    or more load in place of the _S ones (native/runtime/wotm_snd.inc): the monster runs, of one monster in both seats, never read them.
    Only the banks the game's code names (`code`, SCUS_971.97): the disc has _LS banks that nothing loads (3MILE_LS, GENMN_LS). And
    'kind', the kind of every listed chunk that is not own files (chunk_kinds)."""
    music = {stage: music_chunks(chunks, files) for stage, chunks in t['stages'].items()}
    loads = banks_in_code(code)
    many = chunks_of([name for _, _, name in files if name.startswith('SND/') and name.endswith('_LS.BNK') and name in loads], files)
    if not many:
        raise ValueError('the game\'s code names no SND/*_LS.BNK on the disc: not the NTSC-U SCUS_971.97?')
    listed = [c for chunks in t['stages'].values() for c in chunks] + many
    listed += [c for m in t['monsters'].values() for c in m['all'] + [c for cs in m['costumes'] for c in cs]]
    return {**t, 'music': {stage: chunks for stage, chunks in music.items() if chunks}, 'many': many, 'kind': chunk_kinds(listed, files)}


def main():
    ap = argparse.ArgumentParser(description='web/match_chunks.json from fight logs of the browser or native game')
    ap.add_argument('iso', help='game.iso')
    ap.add_argument('logs', nargs='?', help='folder of tools/web_match_logs.mjs: monster-<n>.log (one monster, both seats, one stage) and stage-<n>.log')
    ap.add_argument('--disc-lists', action='store_true',
                    help='no logs: add the lists the disc tells (each stage\'s music, the banks of fights of 3 or more) to the --out file')
    ap.add_argument('--out', default=str(Path(__file__).resolve().parent.parent / 'web' / 'match_chunks.json'))
    a = ap.parse_args()
    files = iso_files(a.iso)
    code = read_file(a.iso, files, 'SCUS_971.97')
    if a.disc_lists:
        t = with_disc_lists(json.loads(Path(a.out).read_text()), files, code)
        Path(a.out).write_text(json.dumps(t, separators=(',', ':')) + '\n')
        print(f"{a.out}: music for {len(t['music'])} stages, {len(t['many'])} chunks for fights of 3 or more")
        return
    if not a.logs:
        ap.error('logs is needed unless --disc-lists')
    read = lambda pattern: [p.read_text(errors='replace').splitlines() for p in sorted(Path(a.logs).glob(pattern))]
    t = table(read('monster-*.log'), read('stage-*.log'), files, code)
    if not t['stages'] or not t['monsters']:
        sys.exit(f'{a.logs}: needs monster-<n>.log and stage-<n>.log files')
    Path(a.out).write_text(json.dumps(t, separators=(',', ':')) + '\n')
    print(f"{a.out}: {len(t['stages'])} stages, {len(t['monsters'])} monsters")


if __name__ == '__main__':
    main()
