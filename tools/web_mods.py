#!/usr/bin/env python3
# ABOUTME: Copies the repo's enabled mods (mods/<mod>/, not starting with _ or .) into the browser dist with mods/manifest.json (the
# ABOUTME: file list and a hash), which web/builtin_mods.js mirrors into the browser's mods folder. Called by tools/build_web.sh.
"""Usage: python3 tools/web_mods.py <repo mods dir> <dist mods dir>"""
import hashlib
import json
import shutil
import sys
from pathlib import Path

# in the repo's mods/ (a file there is no mod): the built-in files an online match may start without, one "<mod>/<path>" a line
AFTER_FIRST_FRAME = 'web_after_first_frame.txt'


def after_first_frame(repo_mods):
    """The paths listed in repo_mods/AFTER_FIRST_FRAME (none without the file); '#' lines and blank lines are skipped."""
    listed = Path(repo_mods) / AFTER_FIRST_FRAME
    if not listed.is_file():
        return set()
    return {line.strip() for line in listed.read_text().splitlines() if line.strip() and not line.startswith('#')}


def build(repo_mods, out):
    """Replaces `out` with the enabled mods of `repo_mods` and their manifest; returns the manifest."""
    repo_mods, out = Path(repo_mods), Path(out)
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    files = []
    if repo_mods.is_dir():
        for mod in sorted(p for p in repo_mods.iterdir() if p.is_dir() and not p.name.startswith(('_', '.'))):
            for f in sorted(p for p in mod.rglob('*') if p.is_file()):
                files.append(f.relative_to(repo_mods).as_posix())
    later = after_first_frame(repo_mods)
    if later - set(files):
        sys.exit(f"{AFTER_FIRST_FRAME}: not an enabled mod file: {', '.join(sorted(later - set(files)))}")
    # the marks count too: a file taken off the list changes the hash, so a browser that skipped it copies the built-in mods again
    digest = hashlib.sha256()
    for rel in files:
        src = repo_mods / rel
        (out / rel).parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(src, out / rel)
        digest.update(rel.encode() + b'\0' + src.read_bytes() + b'\0' + (b'afterFirstFrame\0' if rel in later else b''))
    entries = [{'path': rel, 'afterFirstFrame': True} if rel in later else {'path': rel} for rel in files]
    manifest = {'hash': digest.hexdigest()[:16], 'files': entries}
    (out / 'manifest.json').write_text(json.dumps(manifest, indent=1) + '\n')
    return manifest


if __name__ == '__main__':
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    m = build(sys.argv[1], sys.argv[2])
    print(f"web mods: {len(m['files'])} file(s), hash {m['hash']}")
