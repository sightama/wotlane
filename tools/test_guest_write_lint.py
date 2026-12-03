# ABOUTME: Runs tools/guest_write_lint.py as a test: its patterns match the known lines, and no host code in native/ writes guest RAM
# ABOUTME: without marking the pages (a raw write is a rollback desync that only shows when a rollback restores that page).
import os
import subprocess
import sys
import unittest

LINT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "guest_write_lint.py")


def run(*args):
    return subprocess.run([sys.executable, LINT, *args], capture_output=True, text=True)


class GuestWriteLint(unittest.TestCase):
    def test_patterns_match_the_known_lines(self):
        done = run("--self-test")
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)

    def test_no_unmarked_guest_writes_in_native(self):
        done = run()
        self.assertEqual(done.returncode, 0, "unmarked guest RAM writes (use wotm::guestmem):\n" + done.stdout + done.stderr)


if __name__ == "__main__":
    unittest.main()
