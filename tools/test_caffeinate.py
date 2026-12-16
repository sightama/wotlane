#!/usr/bin/env python3
# ABOUTME: Lint as a test: no tracked script or doc runs caffeinate with -u, which declares user activity and wakes the display on
# ABOUTME: Lane's Mac (hands off); -d, -i and -s only keep it from sleeping. Run: python3 tools/test_caffeinate.py
import re
import subprocess
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
FORBIDDEN = set('u')
# dated investigations are the journal (what was run then); this file holds the forbidden spellings as test cases
SKIP = ('docs/investigacoes/', 'tools/test_caffeinate.py')
TOKEN = re.compile(r"""['"`]?([^\s,'"`\[\]()]+)['"`]?""")


def caffeinate_flags(line):
    """The option letters given to each caffeinate on the line: the flags right after it (shell words or a JS/Python argument
    list), up to the first word that is not an option; -w and -t take the next word as their value."""
    found = []
    for m in re.finditer(r'\bcaffeinate\b', line):
        letters, skip = '', False
        for t in TOKEN.finditer(line[m.end():]):
            word = t.group(1)
            if skip:
                skip = False
                continue
            if not re.fullmatch(r'-[A-Za-z]+', word):
                break
            letters += word[1:]
            skip = word[-1] in 'wt'
        found.append(letters)
    return found


def offenders(paths):
    bad = []
    for rel in paths:
        if rel.startswith(SKIP):
            continue
        try:
            text = (REPO / rel).read_text(encoding='utf-8')
        except (UnicodeDecodeError, OSError):
            continue
        for n, line in enumerate(text.splitlines(), 1):
            if any(FORBIDDEN & set(flags) for flags in caffeinate_flags(line)):
                bad.append(f'{rel}:{n}: {line.strip()[:140]}')
    return bad


class Flags(unittest.TestCase):
    def test_shell_words(self):
        self.assertEqual(caffeinate_flags('caffeinate -d -u timeout 5 "$exe"'), ['du'])
        self.assertEqual(caffeinate_flags('caffeinate -i -s -w $$ &'), ['isw'])
        self.assertEqual(caffeinate_flags('exec caffeinate -dis gtimeout 9 node x.mjs --data d'), ['dis'])
        self.assertEqual(caffeinate_flags('Run it under `caffeinate -dis` (display sleep)'), ['dis'])

    def test_js_argument_list(self):
        self.assertEqual(caffeinate_flags("spawn('caffeinate', ['-d', '-u', '-w', String(process.pid)])"), ['duw'])
        self.assertEqual(caffeinate_flags("spawn('caffeinate', ['-i', '-s', '-w', String(process.pid)])"), ['isw'])

    def test_stops_at_the_command(self):
        # flags of the command caffeinate runs are not caffeinate's
        self.assertEqual(caffeinate_flags('caffeinate -i -s timeout 5 wotm -u -d'), ['is'])
        self.assertEqual(caffeinate_flags('need timeout caffeinate python3'), [''])

    def test_value_of_w_and_t_is_skipped(self):
        self.assertEqual(caffeinate_flags('caffeinate -s -t 60 sleep 1'), ['st'])
        self.assertEqual(caffeinate_flags('caffeinate -i -w 123 -d'), ['iwd'])


class Repo(unittest.TestCase):
    def test_no_tracked_file_wakes_the_display(self):
        paths = subprocess.run(['git', 'ls-files'], cwd=REPO, capture_output=True, text=True, check=True).stdout.split()
        bad = offenders(paths)
        self.assertEqual(bad, [], 'caffeinate -u wakes the display (hands off: drop it; -d -i -s keep the Mac awake):\n' + '\n'.join(bad))


if __name__ == '__main__':
    unittest.main()
