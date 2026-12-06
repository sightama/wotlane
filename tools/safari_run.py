#!/usr/bin/env python3
# ABOUTME: Runs the game in the real Safari on this Mac without WebDriver: serves a copy of a built web_dist with a collector script,
# ABOUTME: opens the page with `open -a Safari`, collects the game's log for a while and prints the synctest cost lines. Opens a visible window.
"""Usage: python3 tools/safari_run.py [--site DIR] [--data DIR] [--match 3,1,1] [--minutes 2] [--env K=V ...] [--out FILE] [--keep-safari]
  Needs the page's own game environment from --env (WOTM_SYNCTEST=1 gives the cost lines; WOTM_FIXEDSTEP, WOTM_SEED, WOTM_MUTE=1 and PS2X_STATS=1 are
  set by default). Safari must not be running with tabs you care about: if it was not running, this starts it and ends it afterwards (by
  PID); if it was, the page opens as a new tab in it and stays open. A visible window: only while nobody is at the machine.
  The collected log goes to --out (default <runtime>/async_ab/safari_<site name>.log).
"""
import argparse
import json
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
import threading
import time
import urllib.parse
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import serve_web  # noqa: E402

REPO = Path(__file__).resolve().parent.parent


def collecting_handler(out_path):
    lock = threading.Lock()

    class Collector(serve_web.Handler):
        def do_POST(self):
            if self.path != '/__collect':
                self.send_error(404)
                return
            body = self.rfile.read(int(self.headers.get('content-length', 0)))
            with lock, open(out_path, 'ab') as f:
                f.write(f'{time.time():.1f} '.encode() + body.replace(b'\n', b'\n' + f'{time.time():.1f} '.encode()) + b'\n')
            self.send_response(204)
            self.end_headers()

    return Collector


def idle_seconds():
    """Seconds since the last keyboard or mouse input on this Mac (IOHIDSystem's HIDIdleTime)."""
    text = subprocess.run(['ioreg', '-c', 'IOHIDSystem'], capture_output=True, text=True).stdout
    m = re.search(r'"HIDIdleTime" = (\d+)', text)
    return int(m.group(1)) / 1e9 if m else 0.0


def main():
    rt = serve_web.runtime_dir(REPO)
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--site', type=Path, default=rt / 'web_dist')
    ap.add_argument('--data', type=Path, default=rt / 'web_data')
    ap.add_argument('--match', default='3,1,1')
    ap.add_argument('--minutes', type=float, default=2)
    ap.add_argument('--env', action='append', default=[], metavar='K=V')
    ap.add_argument('--out', type=Path)
    ap.add_argument('--min-idle', type=float, default=120, help='seconds without keyboard or mouse input before a window may open')
    ap.add_argument('--keep-safari', action='store_true', help='leave Safari running even when this started it')
    ap.add_argument('--front', action='store_true',
                    help='bring Safari to the front: a window left behind others gets no animation frames, so the game presents nothing')
    a = ap.parse_args()
    env = {'WOTM_FIXEDSTEP': '1', 'WOTM_SEED': '7', 'WOTM_MUTE': '1', 'PS2X_STATS': '1'}
    env.update(dict(kv.split('=', 1) for kv in a.env))
    idle = idle_seconds()
    if idle < a.min_idle:
        sys.exit(f'safari_run: someone is at this Mac (idle {idle:.0f} s, needs {a.min_idle:.0f}): not opening a window')
    out = a.out or rt / 'async_ab' / f'safari_{a.site.name}.log'
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(b'')

    tmp = Path(tempfile.mkdtemp(prefix='safari_run_'))
    server = None
    was_running = subprocess.run(['pgrep', '-x', 'Safari'], capture_output=True).returncode == 0
    try:
        site = tmp / 'site'
        shutil.copytree(a.site, site)
        shutil.copy(REPO / 'tools' / 'safari_collect.js', site / 'safari_collect.js')
        index = (site / 'index.html').read_text()
        marker = '<script src="support.js"></script>'
        if marker not in index:
            sys.exit('error: index.html has no support.js script tag to put the collector before')
        (site / 'index.html').write_text(index.replace(marker, '<script src="safari_collect.js"></script>\n' + marker, 1))

        handler = collecting_handler(out)
        server = serve_web.Server(('127.0.0.1', 0), lambda *args, **kw: handler(*args, site=site, data=a.data, **kw))
        port = server.server_address[1]
        threading.Thread(target=server.serve_forever, daemon=True).start()

        url = f'http://127.0.0.1:{port}/?WOTM_MATCH={a.match}&WOTM_AIVSAI=1&__env={urllib.parse.quote(json.dumps(env))}'
        print(f'safari_run: {a.site.name}, match {a.match}, {a.minutes} min, env {env}; log {out}')
        subprocess.run(['open', *([] if a.front else ['-g']), '-a', 'Safari', url], check=True)   # -g: do not bring it to the front
        time.sleep(a.minutes * 60)
    finally:   # also on an error or Ctrl-C: the server stops, a Safari this started ends, the copy of the site goes
        if server:
            server.shutdown()
        if not was_running and not a.keep_safari:
            pid = subprocess.run(['pgrep', '-x', 'Safari'], capture_output=True, text=True).stdout.split()
            for p in pid:
                subprocess.run(['kill', p])   # Safari was not running before this script started it
        shutil.rmtree(tmp, ignore_errors=True)

    text = out.read_text(errors='replace')
    print('\n'.join(l[:300] for l in text.splitlines() if '[safari]' in l or '[page' in l)[:2000])
    device = [l for l in text.splitlines() if '[device]' in l]
    if device:
        print(device[-1][:300])
    for l in [l for l in text.splitlines() if 'saved files failed' in l][:1]:
        print(l[:300])
    frames_seen = [l for l in text.splitlines() if re.search(r'\[native\] frame \d+ redraws=', l)]
    print(frames_seen[-1][:300] if frames_seen else 'no [native] frame line (the fight did not start?)')
    pres = [float(m.group(1)) for m in re.finditer(r'present frame ([\d.]+)/', text)]
    mism = len(re.findall(r'\[synctest\] MISMATCH', text))
    frames = re.findall(r'\[frames\] (\{.*?\})', text)
    last = json.loads(frames[-1]) if frames else {}
    print(f'summary: {len(pres)} synctest reports, present frame avg ms median {statistics.median(pres) if pres else float("nan"):.2f}, '
          f'mismatch lines {mism}, main thread frames presented {last.get("frames")}')


if __name__ == '__main__':
    main()
