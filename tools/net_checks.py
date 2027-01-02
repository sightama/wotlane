#!/usr/bin/env python3
# ABOUTME: Network match checks on one computer (macOS, Linux or Windows; same table as tools\net_checks.ps1): each runs net_check.py
# ABOUTME: with 2 players (3 where it says so) and checks identical state on every frame plus the log. Exit 1 if any fail.
"""Usage: python3 tools/net_checks.py [--only <name>] [--list] [--port 7811]
  --port: the local server's port (another wotm_server on this computer may hold the default)."""
import argparse
import hashlib
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

TOOLS = Path(__file__).resolve().parent
# map creator: map t1 (stage_map.py, CENTRAL: one removed, three moved, one turned) in a folder every PC uses, and an empty mods
# folder for the PC that lacks it
MAP_MODS = Path(tempfile.gettempdir()) / 'wotm_map_net'
NO_MAP = Path(tempfile.gettempdir()) / 'wotm_map_net_none'


SKIN_MODS = Path(tempfile.gettempdir()) / 'wotm_skin_net'


def make_skin():
    """A skin of Togera in a fresh mods folder: skin.json alone (no PNG: the base costume's textures serve), as the creator writes it."""
    shutil.rmtree(SKIN_MODS, ignore_errors=True)
    d = SKIN_MODS / 'Creator' / 'skins' / 'green'
    d.mkdir(parents=True)
    (d / 'skin.json').write_text('{"monster": "togera", "id": "green", "name": "GREEN", "base": 1, "ai": false}\n', encoding='utf-8')


# ENEMY BARS from one PC's settings.ini (the FEATURES tab, also open in a network match's personal pause), which no network profile
# forces: its own save folder with only that key
BARS_SAVE = Path(tempfile.gettempdir()) / 'wotm_bars_net'


def make_bars_save():
    shutil.rmtree(BARS_SAVE, ignore_errors=True)
    BARS_SAVE.mkdir(parents=True)
    (BARS_SAVE / 'settings.ini').write_text('WOTM_ENEMYBARS=1\n', encoding='utf-8')


def make_map():
    for d in (MAP_MODS, NO_MAP):
        shutil.rmtree(d, ignore_errors=True)
        d.mkdir(parents=True)
    subprocess.run([sys.executable, str(TOOLS / 'stage_map.py'), 'make', '--base', 'CENTRAL', '--id', 't1', '--name', 'TEST MAP',
                    '--out', str(MAP_MODS / 'Maps' / 'stages'), '--remove', '0x18a410', '--move', '0x165a70=-185.7,475.8,0',
                    '--move', '0x2d85a0=768.1,499.6,74.1', '--turn', '0x4da6b0=90', '--move', '0x5c95a0=400,-100,11.9'], check=True)


# map copies (docs/superpowers/specs/2026-11-09-map-copy-design.md): live_checks.ps1's c1 (the Apcomm tower 0x165a70 removed, the
# low building 0x2d85a0 copied onto player 1's start point and 0x18a410 into the park, with their riders and power-ups 5 and 15)
# plus 50 copies of 0x2d85a0 without riders on a 10 x 5 lattice from (-1300, -1100), 260 and 440 apart, at its disc z 74.1.
# make's --no-riders applies to a whole map, so the lattice is made as a second map and its copies are spliced into c1's edits
# after c1's own copies (the loader's file order: piece edits, copies, power-up moves, power-up additions).
COPY_DUMPS = Path(tempfile.gettempdir()) / 'wotm_net_c1'


def make_copy_map():
    for f in COPY_DUMPS.parent.glob(COPY_DUMPS.name + '_*.bin*'):   # no stale dumps from an earlier run
        f.unlink()
    lattice = Path(tempfile.gettempdir()) / 'wotm_map_net_lattice'
    for d in (MAP_MODS, lattice):
        shutil.rmtree(d, ignore_errors=True)
        d.mkdir(parents=True)
    stage_map = [sys.executable, str(TOOLS / 'stage_map.py'), 'make', '--base', 'CENTRAL']
    subprocess.run(stage_map + ['--id', 'c1', '--name', 'COPY TEST', '--out', str(MAP_MODS / 'Maps' / 'stages'), '--remove', '0x165a70',
                                '--copy', '0x2d85a0=768.1,499.6,74.1', '--copy', '0x18a410=400,-100,-0.8'], check=True)
    copies = []
    for i in range(50):
        copies += ['--copy', f'0x2d85a0={-1300 + 260 * (i % 10)},{-1100 + 440 * (i // 10)},74.1']
    subprocess.run(stage_map + ['--id', 'lattice', '--name', 'LATTICE', '--out', str(lattice), '--no-riders'] + copies, check=True,
                   stdout=subprocess.DEVNULL)
    file = MAP_MODS / 'Maps' / 'stages' / 'c1' / 'stage.json'
    doc = json.loads(file.read_text(encoding='utf-8'))
    extra = json.loads((lattice / 'lattice' / 'stage.json').read_text(encoding='utf-8'))['edits']
    edits = doc['edits']
    last = max((i for i, e in enumerate(edits) if 'copy' in e), default=-1)
    if last < 0 or len(extra) != 50:
        raise RuntimeError(f'unexpected maps: c1 copies end at {last}, lattice has {len(extra)} edits')
    doc['edits'] = edits[:last + 1] + extra + edits[last + 1:]
    file.write_text(json.dumps(doc, indent=2), encoding='utf-8')
    shutil.rmtree(lattice)
    print(f"        c1: {len(doc['edits'])} edits ({len(extra)} lattice copies after edit {last})")


def same_copy_dumps():
    """Both PCs' stage image and map reserve dumps match byte for byte."""
    same = True
    for ext in ('.bin', '.bin.reserve'):
        a, b = (Path(f'{COPY_DUMPS}_{n}{ext}') for n in (1, 2))
        ha, hb = (hashlib.sha256(p.read_bytes()).hexdigest() for p in (a, b))
        print(f"        {ext} : {a.stat().st_size} / {b.stat().st_size} bytes, {'same SHA256 ' + ha if ha == hb else 'DIFFERENT'}")
        same = same and a.stat().st_size > 0 and ha == hb
    return same


# Entry keys: net_check.py's options, setup (optional: a function run before the match; an error fails the entry) and after
# (optional: a function run after a passing match; a false result or an error fails the entry)
def wobbling_mouse(first, frames, every=3):
    """WOTM_ORBITMOUSE steps whose motion changes every `every` frames: a prediction (the newest input repeated) keeps failing."""
    return ';'.join(f'{f}:{every}:{1 + (f // every) % 6}:{(f // every) % 3 - 1}' for f in range(first, first + frames, every))


# rollback (WOTM_ROLLBACK): both PCs run 2 frames past their newest confirmed input, so the server cuts each delay by 2; the round trip
# gives a delay to cut
ROLLBACK = dict(rtt=60, extra_env='WOTM_ROLLBACK=2;WOTM_ROLLBACK_WINDOW=2')
ROLLBACK_MOUSE = 'WOTM_CAMERA=1;WOTM_ORBITMOUSE=' + wobbling_mouse(300, 1800)
# the mouse moves on every other frame only: the newest input that arrived flips between two values from one frame to the next, so an
# input arriving between two pad reads of a predicted frame changes the prediction (a frame keeps the one it first ran on)
ROLLBACK_TAPS = 'WOTM_CAMERA=1;WOTM_ORBITMOUSE=' + ';'.join(f'{f}:1:{3 * (f % 2)}:0' for f in range(300, 2100))

CHECKS = {
    # mouse on one PC only (WOTM_ORBITMOUSE: mouse-like movement from input frame 300 on), modern camera on both: the motion travels in
    # player 2's input with player 2's own sensitivity and inversion, so both PCs turn that camera alike
    'camera_mouse': dict(player_env='1:WOTM_CAMERA=1|||2:WOTM_CAMERA=1;WOTM_CAMSENS=8;WOTM_CAMINVERT=1;WOTM_ORBITMOUSE=300:600:4:1', secs=50,
                         expect='network match: fixed profile'),
    # different game options on each PC: the camera options are each player's own and travel with their input, lock-on is the fixed
    # profile's on both
    'pc_options': dict(player_env='1:WOTM_CAMERA=0;WOTM_CAMSENS=10;WOTM_CAMINVERT=1|||2:WOTM_CAMERA=1;WOTM_LOCKTOGGLE=1', secs=50),
    # enemy bars on one PC only (its settings.ini): they replace the game's health icon on that PC's screen, and the game's own icon
    # quads still go into s_polyBuffer on both PCs, so the state stays the same
    'enemy_bars_one_pc': dict(setup=make_bars_save, player_env=f'2:WOTM_SETTINGS=1;WOTM_SAVEDIR={BARS_SAVE}', secs=40,
                              expect=r'2:health and energy bars over enemies'),
    # photo mode on one PC only (WOTM_PHOTO: turns itself on 25 s after the first scene): on the network it stays off
    'photo': dict(player_env='2:WOTM_PHOTO=25', secs=50, reject=r'\[photo\] on|||\[photo\] automatic test'),
    # pause by player 1, X on RECOMPILED OPTIONS: on the network that line does not open the panel and the pause stays in lockstep
    'pause_panel': dict(player_env='1:PS2X_PAD=24:0.3:start;26:0.2:down;27:0.2:down;28:0.3:cross;31:0.3:start;33:3:up;37:1:square', secs=50,
                        reject=r'\[pause\] panel opened'),
    # pause by player 1, screen while paused: both PCs must write the photo taken while paused (it is written only when a frame is drawn)
    'pause_screen': dict(extra_env='WOTM_SHOTS=30', player_env='1:PS2X_PAD=24:0.3:start;25:0.3:up;26:0.3:cross', secs=40,
                         expect=r'\[dialog\] 0 opened|||\[shot\] shot_30\.png'),
    # 1-win target: "vencer" knocks out player 2, dialog 5 opens on both PCs, player 1's X picks PLAY AGAIN; round 2 plays the same on both
    'wins_target': dict(wins=1, extra_env='WOTM_CHEATS=vencer=8', player_env='1:PS2X_PAD=34:0.3:cross|||2:PS2X_PAD=12:0.3:square', secs=60,
                        expect=r'\[dialog\] 5 opened|||round 2 ended'),
    # REBUILD LEVEL in dialog 5 (down, X): the stage loads again (Shell::LoadLevelFiles); round 2 plays and ends the same on both
    'rebuild_level': dict(wins=1, extra_env='WOTM_CHEATS=vencer=8', player_env='1:PS2X_PAD=34:0.2:down;35:0.3:cross|||2:PS2X_PAD=12:0.3:square',
                          secs=60, expect=r'\[dialog\] 5 opened|||round 2 ended'),
    # QUIT in dialog 5: on the network the match ends and the game closes on every PC (no second stage load, which would desync)
    'quit_match': dict(wins=1, extra_env='WOTM_CHEATS=vencer=8',
                       player_env='1:PS2X_PAD=34:0.2:down;35:0.2:down;36:0.3:cross;38:0.2:up;39:0.3:cross|||2:PS2X_PAD=12:0.3:square', secs=55,
                       expect=r'\[net\] match ended by QUIT', reject='second level load'),
    # different mods (player 2 without the repo's mods): the mods digest is part of the configuration hash and the server rejects it
    'different_mods': dict(player_env='2:WOTM_MODS=0', secs=30, expect_refused='game configuration differs'),
    # a PC launched without WOTM_LOCALPLAYER (the game's split screen) next to one with it (one view per player): different states, refused at join
    'local_player_missing': dict(player_env='2:WOTM_LOCALPLAYER=', secs=30, expect_refused='game configuration differs'),
    # training on one PC only: outside the configuration hash and it changes the game state, so online it is ignored
    'training_online': dict(player_env='1:WOTM_TRAINING=1;PS2X_PAD=24:0.3:start;25:0.3:up;26:0.3:cross', secs=40,
                            expect=r'1:\[training\] WOTM_TRAINING ignored|||\[dialog\] 0 opened'),
    # 3 players (the game's 30 Hz mode, quadrant views), modern camera on everyone, player 2 pauses
    'pause_3p': dict(players=3, player_env='1:WOTM_CAMERA=1|||2:WOTM_CAMERA=1;PS2X_PAD=24:0.3:start;25:0.3:up;26:0.3:cross|||3:WOTM_CAMERA=1', secs=50,
                     expect=r'\[dialog\] 0 opened'),
    # 3 players, player 3 (camera 2, special-cased by the orbit code) with the mouse orbit, its own sensitivity and inversion, and the pause
    'pause_3p_mouse': dict(players=3, player_env='1:WOTM_CAMERA=1|||2:WOTM_CAMERA=1|||3:WOTM_CAMERA=1;WOTM_CAMSENS=8;WOTM_CAMINVERT=1;'
                           'WOTM_ORBITMOUSE=300:900:4:1;PS2X_PAD=24:0.3:start;25:0.3:up;26:0.3:cross', secs=50, expect=r'\[dialog\] 0 opened'),
    # 3 players whose windows have different shapes (4:3, 16:9, 21:9): the screen is each PC's own, the game state the same (the
    # strip's HUD bar, which player 3's view moves, is placed the same way on every PC)
    'aspect_3p': dict(players=3, player_env='1:WOTM_ASPECT=4:3|||3:WOTM_ASPECT=21:9', secs=50),
    # 3 players with Turbo (2 fields per frame on top of the 30 Hz mode) and a pause by player 1
    'turbo_3p': dict(players=3, mods='turbo', player_env='1:PS2X_PAD=24:0.3:start;25:0.3:up;26:0.3:cross', secs=45, expect=r'\[dialog\] 0 opened'),
    # a skin made by the character creator in every PC's mods folder (the same folder) does not break the mods digest or the lockstep
    # (nobody picks it: creator_skin_online does). Run the WOTM_CREATOR live check first (tools\live_checks.ps1 -Only creator_script):
    # it creates the folder
    'creator_skin_folder': dict(extra_env='WOTM_MODS=' + str(Path(tempfile.gettempdir()) / 'wotm_creator_mods'), secs=60,
                                expect=r'\[mods\] skin togera/green .* = costume 4'),
    # a skin picked in the lobby (protocol 5: "<monster>:<skin id>"): player 1 plays Togera's "green" on both PCs, same state
    'creator_skin_online': dict(setup=make_skin, extra_env=f'WOTM_MODS={SKIN_MODS}', monsters='3:green,1', secs=60,
                                expect=r'\[mods\] skin togera/green \(costume 4\) in the fight', reject='not found in mods'),
    # a saved map picked in the lobby (protocol 5: the stage is the map id; the same mods folder on both PCs): applied on both, same state
    'map_online': dict(setup=make_map, extra_env=f'WOTM_MODS={MAP_MODS}', stage='t1', secs=60,
                       expect=r'\[stages\] map t1 |||\[stages\] t1: applied 13 edits',
                       reject='does not match|||nothing applied|||not found in mods'),
    # the second PC without the map's folder: the mods digest differs and the server refuses the match (as different_mods)
    'map_online_missing': dict(setup=make_map, extra_env=f'WOTM_MODS={MAP_MODS}', player_env=f'2:WOTM_MODS={NO_MAP}', stage='t1',
                               secs=30, expect_refused='game configuration differs'),
    # rollback: every player's mouse camera changes every 3 frames, so whichever PC runs ahead rolls back all the time; the final frames
    # match
    'rollback_mouse': dict(**ROLLBACK, player_env=f'1:{ROLLBACK_MOUSE}|||2:{ROLLBACK_MOUSE}', secs=50,
                           expect=r'\[rollback\] window 0 -> 2|||[1-9]\d* rollbacks'),
    # rollback with the pause dialog (a lockstep point): player 1 pauses while the mice keep the predictions failing
    'rollback_pause': dict(**ROLLBACK, player_env=f'1:{ROLLBACK_MOUSE};PS2X_PAD=24:0.3:start;25:0.3:up;26:0.3:cross|||2:{ROLLBACK_MOUSE}',
                           secs=45, expect=r'\[dialog\] 0 opened|||[1-9]\d* rollbacks'),
    # rollback through a round's end (dialog 5) and PLAY AGAIN
    'rollback_wins': dict(rtt=60, wins=1, extra_env='WOTM_ROLLBACK=2;WOTM_ROLLBACK_WINDOW=2;WOTM_CHEATS=vencer=8',
                          player_env=f'1:{ROLLBACK_MOUSE};PS2X_PAD=34:0.3:cross|||2:{ROLLBACK_MOUSE};PS2X_PAD=12:0.3:square', secs=60,
                          expect=r'\[dialog\] 5 opened|||round 2 ended|||[1-9]\d* rollbacks'),
    # rollback on player 1 only: player 2 runs today's lockstep and its delay is the one cut (player 1 absorbs it)
    'rollback_mixed': dict(rtt=60, player_env=f'1:WOTM_ROLLBACK=3;WOTM_ROLLBACK_WINDOW=3;{ROLLBACK_MOUSE}|||2:{ROLLBACK_MOUSE}', secs=50,
                           expect=r'1:\[rollback\] window 0 -> 3|||1:[1-9]\d* rollbacks|||2:\[net\] delay \d+ -> \d+'),
    # every prediction wrong (WOTM_ROLLBACK_MISPREDICT) and a cut of 3 frames, so both PCs predict: every predicted frame rolls back,
    # the round's end (dialog 5) included, which opens on a predicted frame and restores through the runtime's unwind (on at least one
    # PC: which one finds the wrong prediction there depends on timing); then PLAY AGAIN and round 2 the same on both
    'rollback_mispredict': dict(rtt=60, wins=1, extra_env='WOTM_ROLLBACK=3;WOTM_ROLLBACK_WINDOW=3;WOTM_ROLLBACK_MISPREDICT=1;'
                                'WOTM_CHEATS=vencer=8', player_env='1:PS2X_PAD=34:0.3:cross|||2:PS2X_PAD=12:0.3:square', secs=60,
                                expect=r'\[dialog\] 5 opened|||round 2 ended|||[1-9]\d* rollbacks|||*:through the unwind'),
    # player 2's reads of the game's sound data (streams' headers, banks) fail their first 3 tries (WOTM_SND_READFAIL): that PC waits
    # for each until it goes through, and the match goes on the same on both (#642)
    'sound_reads_fail_one_pc': dict(player_env='2:WOTM_SND_READFAIL=3', secs=45,
                                    expect=r'2:\[snd\] stream at LSN \d+: read failed \(1 tries\)|||2:\[snd\] bank at LSN \d+: read failed \(1 tries\)'),
    # every prediction wrong, and at frame 300 each PC loads one more sound bank and unloads it 3 frames later (WOTM_SND_BANKCHURN): the
    # restores that go back past the load or the unload bring the banks back, and the final frames match
    'rollback_bank_change': dict(rtt=60, extra_env='WOTM_ROLLBACK=3;WOTM_ROLLBACK_WINDOW=3;WOTM_ROLLBACK_MISPREDICT=1;WOTM_SND_BANKCHURN=300;WOTM_BACKGROUND=2',
                                 secs=45, expect=r'[1-9]\d* rollbacks', reject='sound bank changed'),
    # rollback with 3 players (30 Hz), every mouse changing and player 2 pausing
    'rollback_3p': dict(**ROLLBACK, players=3, player_env=f'1:{ROLLBACK_MOUSE}|||2:{ROLLBACK_MOUSE};PS2X_PAD=24:0.3:start;25:0.3:up;'
                        f'26:0.3:cross|||3:{ROLLBACK_MOUSE}', secs=50, expect=r'\[dialog\] 0 opened|||[1-9]\d* rollbacks'),
    # every prediction wrong with 3 players (30 Hz) and player 2 pausing: the split screen's host state (the strip HUD bar, the HUDs'
    # animations) comes back with each restore, and the pause opens on a predicted frame and restores through the runtime's unwind on
    # at least one PC (which one depends on timing)
    'rollback_3p_mispredict': dict(rtt=60, players=3, extra_env='WOTM_ROLLBACK=2;WOTM_ROLLBACK_WINDOW=2;WOTM_ROLLBACK_MISPREDICT=1',
                                   player_env='2:PS2X_PAD=24:0.3:start;25:0.3:up;26:0.3:cross', secs=50,
                                   expect=r'\[dialog\] 0 opened|||[1-9]\d* rollbacks|||*:through the unwind'),
    # the same with 4 players: HUDs 2 and 3 swap into both columns
    'rollback_4p_mispredict': dict(rtt=60, players=4, extra_env='WOTM_ROLLBACK=2;WOTM_ROLLBACK_WINDOW=2;WOTM_ROLLBACK_MISPREDICT=1',
                                   player_env='2:PS2X_PAD=24:0.3:start;25:0.3:up;26:0.3:cross', secs=50,
                                   expect=r'\[dialog\] 0 opened|||[1-9]\d* rollbacks|||*:through the unwind'),
    # rollback_mouse's match without rollback: today's lockstep, whose delays and stalls the rollback checks compare against
    'lockstep_mouse': dict(rtt=60, player_env=f'1:{ROLLBACK_MOUSE}|||2:{ROLLBACK_MOUSE}', secs=50),
    # rollback with mice that move on every other frame (inputs arriving between two pad reads of one frame)
    'rollback_taps': dict(**ROLLBACK, player_env=f'1:{ROLLBACK_TAPS}|||2:{ROLLBACK_TAPS}', secs=50,
                          expect=r'\[rollback\] window 0 -> 2|||[1-9]\d* rollbacks'),
    # map copies online: c1 plus 50 lattice copies applied on both PCs, same state on every frame. The per-frame state hash covers
    # only the low 32 MB of guest RAM and the copies' nodes live in the map reserve above it, so each PC also dumps its stage image
    # and reserve (WOTM_STAGE_DUMP) and both pairs must match byte for byte
    'map_copy_online': dict(setup=make_copy_map, after=same_copy_dumps, extra_env=f'WOTM_MODS={MAP_MODS}', stage='c1', secs=60,
                            player_env=f'1:WOTM_STAGE_DUMP={COPY_DUMPS}_1.bin|||2:WOTM_STAGE_DUMP={COPY_DUMPS}_2.bin',
                            expect=r'\[stages\] c1: copies: 58 applied, 0 refused',
                            reject=r'does not match|||nothing applied|||not found in mods|||Interactives table full|||'
                                   r'MemoryStack::global has \d+ bytes free'),
}


def args_for(check):
    out = []
    for key, value in check.items():
        if key in ('setup', 'after'):
            continue
        out += ['--' + key.replace('_', '-'), str(value)]
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--only', default='')
    ap.add_argument('--list', action='store_true')
    ap.add_argument('--port', type=int, default=7811)
    ap.add_argument('--server-arg', action='append', default=[],
                    help='one more wotm_server argument for every check (repeatable), e.g. --server-arg=--server-clock')
    a = ap.parse_args()
    if a.list:
        print('\n'.join(CHECKS))
        return 0
    if a.only and a.only not in CHECKS:
        print(f'unknown check {a.only!r}; --list shows them', file=sys.stderr)
        return 2
    failed = []
    for name, check in CHECKS.items():
        if a.only and name != a.only:
            continue
        print(f'== {name}', flush=True)
        if 'setup' in check:
            try:
                check['setup']()
            except Exception as e:   # noqa: BLE001 (any setup failure fails the entry)
                print(f'FAILED  setup: {e}')
                failed.append(name)
                continue
        extra = [f'--server-arg={arg}' for arg in a.server_arg]
        if subprocess.run([sys.executable, str(Path(__file__).with_name('net_check.py'))] + args_for(check) + ['--port', str(a.port)] +
                          extra).returncode != 0:
            failed.append(name)
            continue
        if 'after' in check:
            try:
                ok = check['after']()
            except Exception as e:   # noqa: BLE001 (any error after the match fails the entry)
                print(f'FAILED  after the match: {e}')
                ok = False
            if not ok:
                print(f'FAILED  {name} (after the match)')
                failed.append(name)
    print(f"Failed: {', '.join(failed)}" if failed else 'All passed')
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
