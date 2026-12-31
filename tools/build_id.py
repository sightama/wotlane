#!/usr/bin/env python3
# ABOUTME: Build identity for the netcode: the simulation id (what decides the game's states: native/ less its presentation and not-in-the-game files,
# ABOUTME: runtime patches, the VU0 generator, PS2Recomp commit, recompiled game, build folder) that lobbies compare, and the full id of the whole build.
"""Usage: python tools/build_id.py [--runtime <folder>] [--build build_dev] [--full] [--write]

Prints the simulation id (--full: the full id). --write writes both next to the exe: wotm.buildid (the simulation id, which wotm.exe
and the page send to the server and lobbies compare) and wotm.fullid (which picks the build a page loads).

Two machines only simulate identically with the same code. The simulation id leaves out PRESENTATION, the files that only draw or
present, NOT_IN_GAME, the files that are not in the game, and SERVER_ONLY, the files only wotm_server compiles (a drawing-only or
server-only change keeps it, so players on either build share a lobby and a server change needs no player reload); every other file
counts, and a file that mixes drawing with game hooks stays in. If a file is ever misfiled, the server's per-frame state hash still
stops the match (desync).

The compiler is left out: every target builds with strict FP (tools/fplint.py), so MSVC on Windows and clang on the Mac produce the same states, and
the server's per-frame state hash stops any match where they don't. Paths, dates and file line endings (CRLF or LF) are left out,
so two clones in different folders with the same code give the same id.
Called by tools/build_runtime.ps1 after every build; wotm.exe reads wotm.buildid and sends it to the server (wotm_sync.inc).
"""
import argparse
import hashlib
import json
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent

# Files and folders (relative to the repo) that only draw, present or measure: the simulation id leaves them out (NOT_IN_GAME, below,
# too). tools/test_build_id.py checks each exists, that none matches the ways code here changes the game (the EE's memory or
# context, a hook it registers, a g_wotm* global it sets: a pattern check, not a proof) and that the core simulation files are not here.
PRESENTATION = (
    # drawing: Scene (reads guest RAM through the read-only Ram) and what only it includes
    'native/wotm_native.hpp', 'native/wotm_fx.hpp', 'native/wotm_gs.hpp', 'native/wotm_glsl.hpp', 'native/wotm_interp.hpp',
    'native/wotm_msaa.hpp', 'native/wotm_preview.hpp', 'native/wotm_flame.hpp', 'native/wotm_texmods.hpp', 'native/wotm_texindex.hpp', 'native/wotm_glad_web.cpp',
    'native/wotm_silhouette.hpp', 'native/wotm_gpupass.hpp', 'native/wotm_dust.hpp', 'native/wotm_dust_gpu.hpp',
    'native/wotm_flare_gpu.hpp', 'native/wotm_part_gpu.hpp', 'native/wotm_chasecam.hpp', 'native/wotm_bsp.hpp', 'native/wotm_gpumesh.hpp', 'native/wotm_shadowkey.hpp', 'native/wotm_frameshots.hpp',
    'native/wotm_fileview.hpp',
    # a thin player's local camera: the copy's orbit report and the drawn camera turned ahead of it (the turn per input is the orbit's own,
    # wotm_orbitturn.hpp)
    'native/wotm_orbitahead.hpp',
    # (not wotm_model.hpp or wotm_tint.hpp: the creator makes the skins' PNGs with them, and mods are in the config hash)
    # presenting and measuring: the present phase, the window, the pause view, the latency probes. The present phase slews when this
    # machine's vblanks fire (g_wotmVblankSlewUs): wall-clock pacing only, since lockstep keys every input by frame index
    'native/wotm_framephase.hpp', 'native/wotm_present_speedup.hpp', 'native/wotm_windowfit.hpp', 'native/wotm_pauseview.hpp', 'native/wotm_latency.hpp',
    # the browser's sound output: the AudioWorklet and the ring the engine's mixed frames go through (the engine's state is in wotm_snd.hpp)
    'native/wotm_snd_web.hpp',
    # raylib's audio device opened on first use: output only, no game state
    'native/wotm_lazydevice.hpp',
    # the autosave icon: spins in a corner of the window; it only reads the save counter and the disc's ICON.ICO
    'native/wotm_saveicon.hpp',
    # the score the page's result card reads: it only reads guest RAM and publishes copies for the page
    'native/wotm_matchresult.hpp',
    # the monsters' and the camera's positions for the page's proximity voice chat: it only reads guest RAM and publishes copies
    'native/wotm_voicepos.hpp',
    # the bytes of a recorded frame of drawing for thin spectators (its reader and writer only; wotm_thin.inc, which stops a thin
    # spectator's game, is in SIMULATION)
    'native/wotm_scenestream.hpp',
    # a thin frame's area of interest: what of the copy's drawing stays out of a seat's frame (wotm_thin.inc cuts with it)
    'native/wotm_aoi.hpp',
    # the copy's thin-stream recording thread: the order and the lag of the jobs it runs, never the game's state
    'native/wotm_ordered_worker.hpp',
    # the copy's chase pool: the followed chase seats collected on other threads while the game waits, never the game's state
    'native/wotm_parallel.hpp',
    # drawn screens: the menu font, the legend and prompts (not the map editor's view, which hands the pad to the free camera, nor the
    # training view, which resets the training state it shares with the hooks)
    'native/runtime/wotm_menufont.inc', 'native/runtime/wotm_legend.inc', 'native/runtime/wotm_prompts.inc',
    # the live layer's drawing (wotm_live.inc includes them and keeps what changes the game: hooks, the debug menu's cheats, the menu
    # logo it takes out of RAM, the vblank slew): the boot screen, the window and present setup, what the EE thread collects for the
    # window (HUD and text hooks read guest RAM through const pointers; the chase camera of players 5..8 is a native view, not the
    # game's camera) and the present
    'native/runtime/wotm_bootscreen.inc', 'native/runtime/wotm_window.inc', 'native/runtime/wotm_framecapture.inc',
    'native/runtime/wotm_present.inc',
)

# Not in the game: the standalone viewers and players, tests, and the build script; also the Windows resources (wotm.rc links the icon
# and the embedded UI assets into the exe: pure visuals, kept apart from PRESENTATION because the pattern check reads C++ only), and
# native/net's standalone programs (the netcode's test, probe and load generator, the lobby command line and its client).
# Left out of the simulation id.
NOT_IN_GAME = (
    'native/fmvplay.cpp', 'native/monview.cpp', 'native/sndplay.cpp', 'native/sndgolden.cpp', 'native/viewer.cpp', 'native/tests', 'native/assets',
    'native/build.bat', 'native/wotm.ico', 'native/wotm.rc',
    'native/net/wotm_net_test.cpp', 'native/net/wotm_net_probe.cpp', 'native/net/wotm_statezip_bench.cpp', 'native/net/wotm_net_load.cpp', 'native/net/wotm_net_load.hpp',
    'native/net/wotm_lobby.cpp', 'native/net/wotm_lobby_client.cpp', 'native/net/wotm_lobby_client.hpp',
)

# Only wotm_server compiles these (the match server, the master server and the headers only they include): a change here is a server
# deploy and no player's states, so it leaves the simulation id. The clients (wotm.exe, the wasm) link the whole wotm_net library, but
# the linker only pulls an object something they compiled refers to, and tools/test_build_id.py checks that no file the clients
# compile includes one of these. What the clients and the server both compile (the wire in wotm_net_proto.hpp, the lockstep, the
# modifiers, the config hash, the monster list) stays in SIMULATION: a change there forks the id on purpose. wotm_world_stages.hpp is
# the server's choice of the world's next stage (rotation list, vote tally): the stage it picks reaches the clients as a number in the
# protocol, so nothing in it has to agree with a client.
SERVER_ONLY = (
    'native/net/wotm_net_server.cpp', 'native/net/wotm_net_server.hpp', 'native/net/wotm_server.cpp', 'native/net/wotm_net_master.cpp',
    'native/net/wotm_net_master.hpp', 'native/net/wotm_net_holdback.hpp', 'native/net/wotm_net_pacewatch.hpp', 'native/net/wotm_net_diag.hpp',
    'native/net/wotm_net_rttgate.hpp',
    'native/net/wotm_net_judging.hpp',
    'native/net/wotm_net_visitors.hpp', 'native/net/wotm_net_quorum.hpp', 'native/net/wotm_world_stages.hpp', 'native/net/wotm_net_voice.hpp',
    'native/net/wotm_child_process.cpp', 'native/net/wotm_child_process.hpp', 'native/net/wotm_net_clock.hpp', 'native/net/wotm_copy_host.hpp',
)

# Everything else in native/ decides the game's states (or mixes drawing with game hooks) and is hashed into the simulation id.
# tools/test_build_id.py fails for a file in native/ that is in none of the four lists or in more than one, so a new file is filed
# on purpose: add it here (a PR that changes it then forks the id) or to PRESENTATION, NOT_IN_GAME or SERVER_ONLY (it does not).
# native/net's client side is all three transports (ENet and the WebSocket over TCP in the native client, the page's WebSocket in the
# browser build) and the WebSocket framing they share with the server (wotm_net_ws.hpp, wotm_net_wslink.hpp).
SIMULATION = (
    'native/net/CMakeLists.txt', 'native/net/wotm_camsettings.hpp', 'native/net/wotm_confighash.hpp', 'native/net/wotm_inputfile.hpp',
    'native/net/wotm_lockstep.hpp', 'native/net/wotm_modifiers.hpp', 'native/net/wotm_monsters.hpp', 'native/net/wotm_net_client.cpp',
    'native/net/wotm_net_client.hpp', 'native/net/wotm_net_proto.hpp', 'native/net/wotm_net_socket.hpp', 'native/net/wotm_net_transport.hpp',
    'native/net/wotm_net_transport_enet.cpp', 'native/net/wotm_net_transport_web.cpp', 'native/net/wotm_net_transport_ws.cpp',
    'native/net/wotm_net_ws.hpp', 'native/net/wotm_net_wslink.hpp', 'native/net/wotm_net_sendlag.hpp', 'native/net/wotm_prediction.hpp', 'native/net/wotm_promote.hpp', 'native/net/wotm_repair.hpp', 'native/net/wotm_net_scenezip.hpp', 'native/net/wotm_net_statezip.hpp',
    'native/third_party/zstd',   # the compressor the thin spectators' frames come packed with, linked into wotm_net
    'native/runtime/wotm_ai.inc', 'native/runtime/wotm_arcade.inc', 'native/runtime/wotm_bigfight.inc', 'native/runtime/wotm_bigmap.inc', 'native/runtime/wotm_coop.inc',
    'native/runtime/wotm_creator.inc', 'native/runtime/wotm_custom.inc', 'native/runtime/wotm_dropin.inc', 'native/runtime/wotm_foto.inc', 'native/runtime/wotm_freecam.inc',
    'native/runtime/wotm_gamescreens.inc', 'native/runtime/wotm_guestcall.h', 'native/runtime/wotm_levelpatch.inc', 'native/runtime/wotm_levelreload.inc', 'native/runtime/wotm_levelsel.inc',
    'native/runtime/wotm_live.inc', 'native/runtime/wotm_lms.inc', 'native/runtime/wotm_mainmenu.inc', 'native/runtime/wotm_mapedit.inc',
    'native/runtime/wotm_mapedit_view.inc', 'native/runtime/wotm_menu.inc', 'native/runtime/wotm_modes4.inc',
    'native/runtime/wotm_modifiers.inc', 'native/runtime/wotm_mods.inc', 'native/runtime/wotm_multi.inc',
    'native/runtime/wotm_mechacam.inc', 'native/runtime/wotm_narrator.inc', 'native/runtime/wotm_optscreen.inc', 'native/runtime/wotm_orbit.inc',
    'native/runtime/wotm_overrides.cpp', 'native/runtime/wotm_pad.inc', 'native/runtime/wotm_padsel.inc',
    'native/runtime/wotm_pausemenu.inc', 'native/runtime/wotm_photo.inc', 'native/runtime/wotm_posix.cpp',
    'native/runtime/wotm_rollback.inc', 'native/runtime/wotm_rumble.inc', 'native/runtime/wotm_save.inc', 'native/runtime/wotm_scene.inc',
    'native/runtime/wotm_simab.inc', 'native/runtime/wotm_skins.inc', 'native/runtime/wotm_snd.inc', 'native/runtime/wotm_split4.inc',
    'native/runtime/wotm_stagemap.inc', 'native/runtime/wotm_stages.h',
    'native/runtime/wotm_sync.inc', 'native/runtime/wotm_thin.inc', 'native/runtime/wotm_training.inc', 'native/runtime/wotm_trainview.inc',
    'native/runtime/wotm_trigcheck.inc', 'native/runtime/wotm_vu0_native.cpp', 'native/runtime/wotm_vu0_native.h',
    'native/runtime/wotm_vu1check.inc', 'native/runtime/wotm_world.inc', 'native/wotm_arcade.h', 'native/wotm_cheats.h', 'native/wotm_creator.hpp',
    'native/wotm_bigfight.hpp', 'native/wotm_bigmap.hpp', 'native/wotm_custommoves.hpp', 'native/wotm_firecolor.hpp', 'native/wotm_mecha.hpp', 'native/wotm_detmath.cpp', 'native/wotm_detmath.hpp', 'native/wotm_disc.hpp', 'native/wotm_discchunks.hpp', 'native/wotm_dropin.hpp', 'native/wotm_embedded.hpp',
    'native/wotm_fightbook.hpp', 'native/wotm_fmv.hpp', 'native/wotm_freecam.h', 'native/wotm_guestmem.hpp', 'native/wotm_hudedge.hpp',
    'native/wotm_json.cpp', 'native/wotm_json.hpp', 'native/wotm_keylatch.hpp', 'native/wotm_levelpatch.cpp', 'native/wotm_levelpatch.hpp', 'native/wotm_scene_objects.hpp', 'native/wotm_levelreload.hpp', 'native/wotm_levelsig.hpp', 'native/wotm_lms.h', 'native/wotm_lockon.hpp',
    'native/wotm_mapedit.hpp', 'native/wotm_mapedit_live.h', 'native/wotm_matchstage.hpp', 'native/wotm_memhash.hpp', 'native/wotm_orbitturn.hpp',
    'native/wotm_menucpus.h', 'native/wotm_model.hpp', 'native/wotm_mods.hpp', 'native/wotm_mouse.hpp',
    'native/wotm_netstatus.h', 'native/wotm_pace.hpp', 'native/wotm_pad_clock.hpp', 'native/wotm_padports.hpp', 'native/wotm_personalpause.hpp',
    'native/wotm_prompts.h', 'native/wotm_rollback.hpp', 'native/wotm_savemirror.hpp',
    'native/wotm_savepics.hpp', 'native/wotm_seats.hpp', 'native/wotm_settings.hpp', 'native/wotm_shadowpkt.hpp', 'native/wotm_snd.hpp', 'native/wotm_soundstream.hpp', 'native/wotm_stagemap.cpp', 'native/wotm_stagemap.hpp',
    'native/wotm_syms.h', 'native/wotm_tint.hpp', 'native/wotm_training.h', 'native/wotm_trig_goldens.hpp', 'native/wotm_web.h',
    'native/wotm_webdisc.cpp', 'native/wotm_webfs.cpp', 'native/wotm_websave.cpp', 'native/wotm_zip.hpp',
)


def text_digest(path):
    """sha256 of the contents with CRLF turned into LF (git may check out either)."""
    return hashlib.sha256(path.read_bytes().replace(b'\r\n', b'\n')).hexdigest()


def tree_digest(root, skip_dirs=(), skip=()):
    """sha256 of the files in a folder: each one's relative path and contents, in order; folders named in skip_dirs (at any
    level) are left out, and so are the paths in skip (relative to root: a file, or a folder and everything in it). Files go in
    the order of their relative path strings: Path objects sort differently on Windows (case-insensitive) and POSIX (by parts),
    which would give the same files a different id on each OS."""
    h = hashlib.sha256()
    if root.exists():
        for rel, p in sorted((p.relative_to(root).as_posix(), p) for p in root.rglob('*')):
            if not p.is_file() or any(part in skip_dirs for part in rel.split('/')[:-1]):
                continue
            if any(rel == s or rel.startswith(s + '/') for s in skip):
                continue
            h.update(rel.encode() + b'\0' + text_digest(p).encode() + b'\n')
    return h.hexdigest()


def recomp_digest(retail, runtime):
    """The recompiled game (~90 MB): the hash is cached in <runtime>/.wotm_recomp_hash as long as the folder doesn't change."""
    files = [p for p in retail.rglob('*') if p.is_file()] if retail.exists() else []
    key = [len(files), sum(p.stat().st_size for p in files), max((p.stat().st_mtime_ns for p in files), default=0)]
    cache = runtime / '.wotm_recomp_hash'
    try:
        saved = json.loads(cache.read_text())
        if saved['key'] == key:
            return saved['hash']
    except (OSError, ValueError, KeyError):
        pass
    digest = tree_digest(retail)
    try:
        cache.write_text(json.dumps({'key': key, 'hash': digest}))
    except OSError:
        pass
    return digest


def ps2recomp_head(runtime):
    try:
        return subprocess.run(['git', '-C', str(runtime / 'PS2Recomp'), 'rev-parse', 'HEAD'], capture_output=True, text=True,
                              check=True).stdout.strip()
    except (OSError, subprocess.CalledProcessError):
        return 'unknown'


def compute(repo, runtime, build, ps2recomp_commit=None, simulation=False):
    """The full id, or with simulation=True the simulation id (native/ without PRESENTATION, NOT_IN_GAME and SERVER_ONLY)."""
    left_out = PRESENTATION + NOT_IN_GAME + SERVER_ONLY
    for p in left_out:
        if not p.startswith('native/') or p.endswith('/') or '\\' in p:
            raise ValueError(f'{p!r}: a left-out entry is written native/<path>, forward slashes, no trailing slash')
    skip = tuple(p[len('native/'):] for p in left_out) if simulation else ()
    parts = {
        'id': 'simulation' if simulation else 'full',   # never the same value for the two kinds
        'native': tree_digest(repo / 'native', skip_dirs=('build', '__pycache__'), skip=skip),   # build outputs (net, tests)
        'patches': tree_digest(repo / 'tools' / 'runtime_patch'),
        'vu0': text_digest(repo / 'tools' / 'vu0native.py'),   # generates the VU0 programs at build time, from the game's microcode
        'ps2recomp': ps2recomp_commit or ps2recomp_head(runtime),
        'recomp': recomp_digest(repo / 'recomp' / 'retail', runtime),
        # build_dev (no LTCG) and build (LTCG) generate different code; build_web is build_dev's code for the browser (VU0 rounds to
        # nearest in both) and build_linux build_dev's for x86-64 Linux (the server's copy of a world fight, tools/build_runtime_linux.sh),
        # so the states are the same, and their games share lobbies with build_dev's. build_server, build_web128 and build_linux128 are
        # build_dev's, build_web's and build_linux's code with 128 MB of guest RAM (WOTM_GUEST_RAM_MB): the same states, and a page that
        # loads its 128 MB build for a big-map stage (tools/build_web.sh --big) must keep the id its lobby connection said
        'build': 'build_dev' if build in ('build_web', 'build_web128', 'build_linux', 'build_linux128', 'build_server') else build,
    }
    return 'wl-' + hashlib.sha256(json.dumps(parts, sort_keys=True).encode()).hexdigest()[:16]


def write_ids(runtime, build, sim, full):
    """wotm.buildid (the simulation id, which the exe sends and lobbies compare) and wotm.fullid next to the build's exe."""
    out = runtime / build / 'ps2xRuntime'
    (out / 'wotm.buildid').write_text(sim + '\n')
    (out / 'wotm.fullid').write_text(full + '\n')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--runtime', default=None)
    ap.add_argument('--build', default='build_dev')
    ap.add_argument('--full', action='store_true', help='print the full id instead of the simulation id')
    ap.add_argument('--write', action='store_true', help='write <runtime>/<build>/ps2xRuntime/wotm.buildid and wotm.fullid')
    a = ap.parse_args()
    saved = REPO / '.wotm_recomp_dir'
    runtime = Path(a.runtime) if a.runtime else (Path(saved.read_text().splitlines()[0].strip()) if saved.exists() else REPO / 'runtime')
    sim, full = compute(REPO, runtime, a.build, simulation=True), compute(REPO, runtime, a.build)
    if a.write:
        write_ids(runtime, a.build, sim, full)
    print(full if a.full else sim)
    return 0


if __name__ == '__main__':
    sys.exit(main())
