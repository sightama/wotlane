#!/usr/bin/env python3
# ABOUTME: One-shot move of wotm_live.inc's presentation parts into their own files (by line range of origin/wip/browser 7f32e080),
# ABOUTME: kept to show exactly what moved; the debug menu's key handling is split by hand afterwards (see README.md).
"""Usage: python split_live.py <repo>   (run once on the unsplit wotm_live.inc; refuses a file of another length)"""
import sys
from pathlib import Path

repo = Path(sys.argv[1])
live = repo / 'native' / 'runtime' / 'wotm_live.inc'
src = live.read_text().split('\n')
if len(src) != 2862 or not src[1502].startswith('void wotmCaptureFrame('):
    sys.exit('wotm_live.inc is not the 7f32e080 one this script cuts by line number')


def lines(a, b):
    """1-based inclusive range of the original file."""
    return src[a - 1:b]


HEAD = {
    'wotm_bootscreen.inc': ['// ABOUTME: The boot trace (each startup step on stderr and on the black screen until the first movie or stage) and the',
                            '// ABOUTME: overlay scale; included by wotm_live.inc (presentation: changing it keeps the simulation id).'],
    'wotm_window.inc': ['// ABOUTME: The window and the present setup: crash report, the present\'s state, frame size and aspect, present rate,',
                        '// ABOUTME: monitor and fullscreen; included by wotm_live.inc (presentation: changing it keeps the simulation id).'],
    'wotm_framecapture.inc': ['// ABOUTME: What the window draws, collected on the EE thread: the HUD, text and fade hooks, the chase camera, the scene and',
                              '// ABOUTME: frame capture and the damage numbers; included by wotm_live.inc (presentation: keeps the simulation id).'],
    'wotm_present.inc': ['// ABOUTME: The present (wotmDrawNative): draws the captured frame natively, the overlays and the debug menu, once per',
                         '// ABOUTME: window frame; included by wotm_live.inc (presentation: changing it keeps the simulation id).'],
}

capture = lines(1503, 1665)
assert capture[0] == 'void wotmCaptureFrame(const uint8_t *rdram)' and capture[2].lstrip().startswith('wotmMainMenuLogoFrame(')
collect = ['// The capture itself (wotmCaptureFrame, in wotm_live.inc, takes the menu logo out of RAM first)',
           'static void wotmCollectFrame(const uint8_t *rdram)', capture[1]] + capture[3:]

parts = {
    'wotm_bootscreen.inc': lines(138, 281),
    'wotm_window.inc': lines(328, 742) + ['} // namespace wotm_live'],
    'wotm_framecapture.inc': ['namespace wotm_live', '{'] + lines(789, 1034) + lines(1043, 1462) + lines(1464, 1502) + collect +
                             lines(1666, 1798),
    'wotm_present.inc': lines(1815, 2816),
}
for name, body in parts.items():
    (live.parent / name).write_text('\n'.join(HEAD[name] + body) + '\n')

out = (lines(1, 137) +
       ['#include "wotm_bootscreen.inc"   // boot trace on the black screen, overlay scale'] +
       lines(282, 327) +
       ['#include "wotm_window.inc"   // crash report, the present\'s state, frame size, present rate, fullscreen', '',
        'namespace wotm_live', '{'] +
       lines(743, 788) +
       ['} // namespace wotm_live', '',
        '#include "wotm_framecapture.inc"   // HUD, text and fade hooks, chase camera, scene and frame capture, damage numbers', ''] +
       lines(1035, 1042) + [''] +
       lines(1463, 1463) +
       ['// Captures the game frame on the EE thread (wotm_overrides.cpp; the Capture above): the big-screen logo leaves RAM first, so the',
        '// frame already comes out without it, then wotmCollectFrame (wotm_framecapture.inc) takes the frame',
        capture[0], capture[1], capture[2], '    wotmCollectFrame(rdram);', '}', ''] +
       lines(1799, 1814) +
       ['#include "wotm_present.inc"   // the present (wotmDrawNative) and the lens flare capture'] +
       lines(2817, 2862))
live.write_text('\n'.join(out))
print('split', {k: len(v) for k, v in parts.items()}, 'wotm_live.inc', len(out))
