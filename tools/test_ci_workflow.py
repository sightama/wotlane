# ABOUTME: Tests the CI workflow's triggers (.github/workflows/tests.yml): every pull request head and every push to wip/browser and
# ABOUTME: master run in full, a branch push alone runs nothing (its pull request runs it), and any branch can ask for a run by hand.
import re
import unittest
from pathlib import Path

WORKFLOW = Path(__file__).resolve().parent.parent / '.github' / 'workflows' / 'tests.yml'


def triggers(text):
    """The `on:` block as {event: [its lines]}: the events at two spaces of indent, each with what follows its colon on the same line
    (a one-line filter) and the lines below it; comments are left out."""
    block = re.search(r'^on:\n((?:  .*\n|\s*\n)+)', text, re.M)
    if not block:
        raise AssertionError('tests.yml has no multi-line on: block')
    events, current = {}, None
    for line in block.group(1).splitlines():
        line = re.sub(r'\s+#.*$|^\s*#.*$', '', line)
        event = re.match(r'^  ([a-z_]+):(.*)$', line)
        if event:
            current = event.group(1)
            events[current] = [event.group(2).strip()] if event.group(2).strip() else []
        elif current and line.strip():
            events[current].append(line.strip())
    return events


class CiTriggers(unittest.TestCase):
    def setUp(self):
        self.text = WORKFLOW.read_text()
        self.on = triggers(self.text)

    def test_every_pull_request_runs_with_no_filter(self):
        self.assertIn('pull_request', self.on)
        self.assertEqual(self.on['pull_request'], [], 'a filter on pull_request would leave some pull request heads untested')

    def test_pushes_run_on_wip_browser_and_master_only(self):
        self.assertEqual(self.on.get('push'), ['branches: [wip/browser, master]'])

    def test_a_branch_can_ask_for_a_run_by_hand(self):
        self.assertIn('workflow_dispatch', self.on)

    def test_a_filter_on_the_event_line_is_read_and_comments_are_not(self):
        # the rules above must see a filter written on one line, and must not mistake a comment for one
        on = triggers('on:\n  pull_request: {branches: [master]}   # only master\n  push:   # a comment\n    branches: [wip/browser, master]\n'
                      '  workflow_dispatch:\n')
        self.assertEqual(on['pull_request'], ['{branches: [master]}'])
        self.assertEqual(on['push'], ['branches: [wip/browser, master]'])
        self.assertEqual(on['workflow_dispatch'], [])

    def test_no_job_is_skipped_by_a_condition(self):
        # the merge scripts want SUCCESS on every check: a job skipped by an if: would show as SKIPPED, not as a pass
        self.assertIsNone(re.search(r'^    if:', self.text, re.M))


if __name__ == '__main__':
    unittest.main()
