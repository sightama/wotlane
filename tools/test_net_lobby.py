#!/usr/bin/env python3
# ABOUTME: Tests for the lobby client (tools/net_lobby.py) against the real wotm_server (native/net/build, tools/build_net.bat).
# ABOUTME: Run: python tools/test_net_lobby.py
import re
import socket
import subprocess
import sys
import time
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import net_lobby  # noqa: E402

REPO = Path(__file__).resolve().parent.parent
SERVER = REPO / 'native' / 'net' / 'build' / ('wotm_server.exe' if sys.platform == 'win32' else 'wotm_server')


class ServerAddressTest(unittest.TestCase):
    # no --server: the always-on game server everyone shares (the launcher's LobbyClient.DefaultServer)
    def test_default_server_when_none_is_given(self):
        host, port = net_lobby.server_address(None)
        self.assertEqual(f'{host}:{port}', net_lobby.DEFAULT_SERVER)

    def test_port_defaults_to_7777(self):
        self.assertEqual(net_lobby.server_address('203.0.113.7'), ('203.0.113.7', 7777))
        self.assertEqual(net_lobby.server_address('203.0.113.7:7000'), ('203.0.113.7', 7000))


class DefaultBuildTest(unittest.TestCase):
    # the runtime is found as the other scripts find it (gamecheck.runtime_dir, posix_env.sh): WOTM_RECOMP_DIR first
    def test_the_build_next_to_the_runtime_wotm_recomp_dir_names(self):
        import os
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            exe_dir = Path(d) / 'build_dev' / 'ps2xRuntime'
            exe_dir.mkdir(parents=True)
            (exe_dir / 'wotm.buildid').write_text('wl-0123456789abcdef\n')
            old = os.environ.get('WOTM_RECOMP_DIR')
            os.environ['WOTM_RECOMP_DIR'] = d
            try:
                self.assertEqual(net_lobby.default_build(), 'wl-0123456789abcdef')
            finally:
                if old is None:
                    del os.environ['WOTM_RECOMP_DIR']
                else:
                    os.environ['WOTM_RECOMP_DIR'] = old


class MatchEnvTest(unittest.TestCase):
    # a world fight's bot seats and a mid-fight join reach the game (web/lobby.js matchEnv does the same)
    def test_world_bots_and_join(self):
        match = dict(kv.split('=', 1) for kv in (
            'players=8 stage=9 wins=0 mods= monsters=3,1,2,4,5,7,8,9 names=Ana,CPU2,CPU3,CPU4,Bia,CPU6,CPU7,CPU8 seed=5 step=2 '
            'bots=1,2,3,5,6,7 you=4 token=t port=7777 join=1').split())
        env = net_lobby.match_env(match, '127.0.0.1')
        self.assertEqual(env['WOTM_NETBOTS'], '1,2,3,5,6,7')
        self.assertEqual(env['WOTM_NETJOIN'], '1')
        match['bots'] = ''   # a world fight of 8 humans: no bot seat, still a fight with drop-in
        self.assertEqual(net_lobby.match_env(match, '127.0.0.1')['WOTM_NETBOTS'], '')
        match['watch'] = '1'   # a spectator of the fight in progress: the state comes first (join=1), no seat of its own
        watcher = net_lobby.match_env(match, '127.0.0.1')
        self.assertEqual(watcher['WOTM_NETWATCH'], '1')
        self.assertEqual(watcher['WOTM_NETJOIN'], '1')
        del match['watch']
        match['clock'] = '1'   # a fight on the server clock: the game proposes its inputs and takes its own seat's from the server
        self.assertEqual(net_lobby.match_env(match, '127.0.0.1')['WOTM_NETCLOCK'], '1')
        self.assertGreaterEqual(net_lobby.WIRE, 6)   # wire level 6 added the server clock (proto::kWireClock)
        self.assertNotIn('WOTM_ROLLBACK_DEFER', net_lobby.match_env(match, '127.0.0.1'))
        match['rbk'] = '3'   # how many frames rollback may wait to correct a wrong stick or mouse (the server's --rollback-defer)
        self.assertEqual(net_lobby.match_env(match, '127.0.0.1')['WOTM_ROLLBACK_DEFER'], '3')
        del match['clock'], match['rbk']
        self.assertNotIn('WOTM_NETCLOCK', net_lobby.match_env(match, '127.0.0.1'))
        del match['bots'], match['join']
        env = net_lobby.match_env(match, '127.0.0.1')
        self.assertNotIn('WOTM_NETBOTS', env)
        self.assertNotIn('WOTM_NETJOIN', env)
        self.assertNotIn('WOTM_NETWATCH', env)
        self.assertNotIn('WOTM_THIN', env)
        self.assertNotIn('WOTM_STREAMFIRST', env)
        self.assertNotIn('WOTM_BIGMAP', env)
        match['bigmap'] = '1'   # a big-map stage: the game arms the big-map gate (only a 128 MB game is let in)
        self.assertEqual(net_lobby.match_env(match, '127.0.0.1')['WOTM_BIGMAP'], '1')
        self.assertNotIn('WOTM_PAST16', net_lobby.match_env(match, '127.0.0.1'))
        match['past16'] = '1'   # a fight past 16 monsters (--world-bigmap-monsters): the game forms it on the past-16 tables to draw it
        self.assertEqual(net_lobby.match_env(match, '127.0.0.1')['WOTM_PAST16'], '1')

    def test_parked_fight_passes_the_games_players(self):
        # park=<n>: a bots-off world fight that parks its free seats, whose game has n players (the starters, from seat 1)
        match = dict(kv.split('=', 1) for kv in (
            'players=8 stage=9 wins=0 mods= monsters=3,1,2,4,5,7,8,9 names=Ana,CPU2,CPU3,CPU4,CPU5,CPU6,CPU7,CPU8 seed=5 step=2 '
            'bots=1,2,3,4,5,6,7 park=1 you=0 token=t port=7777').split())
        self.assertEqual(net_lobby.match_env(match, '127.0.0.1')['WOTM_NETPARK'], '1')
        match['park'] = '2'
        self.assertEqual(net_lobby.match_env(match, '127.0.0.1')['WOTM_NETPARK'], '2')
        del match['park']
        self.assertNotIn('WOTM_NETPARK', net_lobby.match_env(match, '127.0.0.1'))

    def test_thin_and_stream_first_match_env_and_wire_level(self):
        self.assertGreaterEqual(net_lobby.WIRE, 12)   # wire level 12 added stream-first joins (proto::kWireStreamFirst)
        match = dict(kv.split('=', 1) for kv in (
            'players=8 stage=9 wins=0 mods= monsters=3,1,2,4,5,7,8,9 names=Ana,CPU2,CPU3,CPU4,Bia,CPU6,CPU7,CPU8 seed=5 step=2 '
            'bots=1,2,3,5,6,7 clock=1 you=4 token=t port=7777 join=1 thin=1 promote=1').split())
        env = net_lobby.match_env(match, '127.0.0.1')
        self.assertEqual(env['WOTM_THIN'], '1')
        self.assertEqual(env['WOTM_STREAMFIRST'], '1')
        del match['promote']
        env_thin = net_lobby.match_env(match, '127.0.0.1', demote=True)
        self.assertEqual(env_thin['WOTM_THIN'], '1')
        self.assertNotIn('WOTM_STREAMFIRST', env_thin)
        del match['thin'], match['join']
        env_member = net_lobby.match_env(match, '127.0.0.1', demote=True)
        self.assertEqual(env_member['WOTM_STREAMFIRST'], '1')
        self.assertNotIn('WOTM_STREAMFIRST', net_lobby.match_env(match, '127.0.0.1'))


class LobbyTest(unittest.TestCase):
    port = 7861

    @classmethod
    def setUpClass(cls):
        if not SERVER.exists():
            raise unittest.SkipTest(f'{SERVER} does not exist: run tools\\build_net.bat')

    def setUp(self):
        LobbyTest.port += 1
        self.server = subprocess.Popen([str(SERVER), '--port', str(self.port), '--players', '4'], stdout=subprocess.DEVNULL)
        time.sleep(0.3)

    def tearDown(self):
        self.server.kill()
        self.server.wait()

    def test_group_forms_a_match_with_one_env_per_player(self):
        envs = net_lobby.form_group('127.0.0.1', self.port, ['Ana', 'Bia', 'Cai'], [3, 1, 2], stage=5, build='b1', wins=3)
        self.assertEqual(len(envs), 3)
        a, b, c = envs
        self.assertEqual(a['WOTM_NET'], f'127.0.0.1:{self.port}')
        self.assertEqual(a['WOTM_MATCH'], '3,1,2,5')
        self.assertEqual(a['WOTM_PLAYERS'], '3')
        self.assertEqual(a['WOTM_FIXEDSTEP'], '2')     # 3+ players: the game's 30 Hz mode
        self.assertEqual(a['WOTM_SEED'], c['WOTM_SEED'])
        self.assertEqual([e['WOTM_KILLTARGET'] for e in envs], ['3', '3', '3'])
        self.assertEqual([e['WOTM_LOCALPLAYER'] for e in envs], ['1', '2', '3'])
        self.assertEqual([e['WOTM_NETNAME'] for e in envs], ['Ana', 'Bia', 'Cai'])
        self.assertEqual(len({e['WOTM_NETTOKEN'] for e in envs}), 3)

    def test_two_players_run_at_full_rate_and_endless_by_default(self):
        a, b = net_lobby.form_group('127.0.0.1', self.port, ['Ana', 'Bia'], [3, 1], stage=1, build='b1')
        self.assertEqual(a['WOTM_FIXEDSTEP'], '1')
        self.assertEqual(b['WOTM_MATCH'], '3,1,1')
        self.assertEqual(b['WOTM_KILLTARGET'], '0')
        self.assertEqual(b['WOTM_MODIFIERS'], '')       # always set: an unset list in a network match also means none

    def test_group_modifiers_reach_every_player_in_canonical_order(self):
        envs = net_lobby.form_group('127.0.0.1', self.port, ['Ana', 'Bia'], [3, 1], stage=1, build='b1', mods='turbo,jump')
        self.assertEqual([e['WOTM_MODIFIERS'] for e in envs], ['jump,turbo', 'jump,turbo'])
        self.assertEqual(envs[0]['WOTM_FIXEDSTEP'], '1')   # the runtime doubles the step itself during a turbo fight

    def test_unknown_modifier_is_refused(self):
        with net_lobby.Lobby('127.0.0.1', self.port, 'b1') as s:
            s.create('Sala', 'Ana', 3)
            with self.assertRaises(net_lobby.LobbyError):
                s.set(mods='moon')

    def test_list_shows_lobbies_with_code_host_and_lock(self):
        with net_lobby.Lobby('127.0.0.1', self.port, 'b1') as s, net_lobby.Lobby('127.0.0.1', self.port, 'b1') as t, \
                net_lobby.Lobby('127.0.0.1', self.port, 'b1') as watcher:
            self.assertEqual(watcher.list(), [])
            code = s.create('Sala', 'Ana', 4)
            locked = t.create('Fechada', 'Bia', 1, password='abc')
            lobbies = {l['code']: l for l in watcher.list()}
        self.assertEqual(len(code), 4)
        self.assertEqual(set(lobbies), {code, locked})
        self.assertEqual(lobbies[code]['state'], 'waiting')
        self.assertEqual(lobbies[code]['names'], ['Ana'])
        self.assertEqual(lobbies[code]['host'], 'Ana')
        self.assertEqual(lobbies[code]['name'], 'Sala')
        self.assertFalse(lobbies[code]['locked'])
        self.assertTrue(lobbies[locked]['locked'])

    def test_join_by_code_with_password_and_host_only_settings(self):
        with net_lobby.Lobby('127.0.0.1', self.port, 'b1') as a, net_lobby.Lobby('127.0.0.1', self.port, 'b1') as b:
            code = a.create('Sala', 'Ana', 3, password='pw')
            with self.assertRaisesRegex(net_lobby.LobbyError, 'password'):
                b.join(code, 'Bia', 1)
            b.join(code.lower(), 'Bia', 1, password='pw')
            with self.assertRaisesRegex(net_lobby.LobbyError, 'owner'):
                b.set(wins=2)
            self.assertEqual(a.set(stage=4, wins=2), {'stage': '4', 'wins': '2', 'mods': ''})

    def test_watch_makes_a_member_with_no_seat(self):
        with net_lobby.Lobby('127.0.0.1', self.port, 'b1') as a, net_lobby.Lobby('127.0.0.1', self.port, 'b1') as w:
            code = a.create('Sala', 'Ana', 3)
            w.watch(code, 'Wes')
            self.assertEqual(w.code, code)
            with self.assertRaisesRegex(net_lobby.LobbyError, 'name already taken'):
                net_lobby.Lobby('127.0.0.1', self.port, 'b1').watch(code, 'Wes')
            a.start()
            ma, mw = a.wait_match(), w.wait_match()
            self.assertEqual(mw['watch'], '1')
            self.assertNotIn('watch', ma)
            self.assertEqual(mw['players'], '1')   # the watcher took no seat
            self.assertEqual(net_lobby.match_env(mw, '127.0.0.1')['WOTM_NETWATCH'], '1')

    def test_world_fight_of_one_has_drop_in_so_a_watcher_can_come_mid_fight(self):
        # the lobby says its wire level in HELLO: a world fight whose members all know drop-in seats bots (bots=), and only such a fight
        # takes a watcher once started
        self.server.kill()
        self.server.wait()
        self.server = subprocess.Popen([str(SERVER), '--port', str(self.port), '--world', '--world-bots', '--world-wait', '1'], stdout=subprocess.DEVNULL)
        time.sleep(0.3)
        with net_lobby.Lobby('127.0.0.1', self.port, 'b1') as a:
            a.join('WRLD', 'Ana', 3)
            m = a.wait_match()
            self.assertEqual(m['players'], '8')
            self.assertEqual(m['bots'], '1,2,3,4,5,6,7')   # the bots' seats, 0-based: Ana has seat 0
            with net_lobby.Lobby('127.0.0.1', self.port, 'b1') as w:
                w.watch('WRLD', 'Wes')
                mw = w.wait_match()
                self.assertEqual(mw['watch'], '1')   # no join=1: the fight is in progress only once a game connects

    def test_stay_keeps_the_lobby_connection_after_the_environment(self):
        # --stay: the environment comes out as usual and the lobby connection stays until the tool is stopped (the world frees a
        # joiner's reserved seat when its lobby connection goes before its game reaches the fight)
        self.server.kill()
        self.server.wait()
        self.server = subprocess.Popen([str(SERVER), '--port', str(self.port), '--world', '--world-bots', '--world-wait', '1'], stdout=subprocess.DEVNULL)
        time.sleep(0.3)
        tool = [sys.executable, str(REPO / 'tools' / 'net_lobby.py'), '--server', f'127.0.0.1:{self.port}', '--build', 'b1']
        ana = subprocess.Popen(tool + ['--code', 'WRLD', '--name', 'Ana', '--monster', '3', '--stay'], stdout=subprocess.PIPE,
                               stderr=subprocess.PIPE, text=True)
        try:
            env = {}
            deadline = time.time() + 10
            while 'WOTM_NETBOTS' not in env and time.time() < deadline:
                line = ana.stdout.readline()
                if '=' in line:
                    env[line.split('=', 1)[0]] = line.split('=', 1)[1].strip()
            self.assertEqual(env.get('WOTM_NETBOTS'), '1,2,3,4,5,6,7')
            time.sleep(1.0)
            self.assertIsNone(ana.poll())   # still running, its connection still open
            with net_lobby.Lobby('127.0.0.1', self.port, 'b1') as o:
                world = [l for l in o.list() if l['code'] == 'WRLD'][0]
                self.assertIn('Ana', world['names'])
        finally:
            ana.terminate()
            ana.communicate(timeout=10)

    def test_server_errors_raise(self):
        with net_lobby.Lobby('127.0.0.1', self.port, 'b1') as a, net_lobby.Lobby('127.0.0.1', self.port, 'other') as b:
            code = a.create('Sala', 'Ana', 3)
            with self.assertRaisesRegex(net_lobby.LobbyError, 'build'):
                b.join(code, 'Bia', 1)
            with self.assertRaisesRegex(net_lobby.LobbyError, 'no such lobby'):
                b.join('QQQQ' if code != 'QQQQ' else 'RRRR', 'Bia', 1)

    def test_cli_prints_env_lines(self):
        # the owner creates from the command line and starts when the second player joins by code
        tool = [sys.executable, str(REPO / 'tools' / 'net_lobby.py'), '--server', f'127.0.0.1:{self.port}', '--build', 'b1']
        first = subprocess.Popen(tool + ['--create', 'Sala', '--name', 'Ana', '--monster', '3', '--stage', '2', '--wins', '4', '--start-with', '2'],
                                 stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        code = ''
        deadline = time.time() + 10
        while not code and time.time() < deadline:
            line = first.stderr.readline()
            m = re.search(r'code ([A-Z0-9]{4})', line)
            code = m.group(1) if m else ''
        self.assertEqual(len(code), 4)
        second = subprocess.run(tool + ['--code', code, '--name', 'Bia', '--monster', '1'], capture_output=True, text=True, timeout=10)
        out1, _ = first.communicate(timeout=10)
        self.assertEqual(second.returncode, 0, second.stderr)
        self.assertIn('WOTM_MATCH=3,1,2', second.stdout)
        self.assertIn('WOTM_KILLTARGET=4', second.stdout)
        self.assertIn('WOTM_LOCALPLAYER=2', second.stdout)
        self.assertIn('WOTM_LOCALPLAYER=1', out1)

    # protocol 5: a created skin (--monster 3:green) and a saved map (--stage t1) go through the lobby into WOTM_MATCH
    def test_cli_carries_a_skin_and_a_map_id(self):
        tool = [sys.executable, str(REPO / 'tools' / 'net_lobby.py'), '--server', f'127.0.0.1:{self.port}', '--build', 'b1']
        first = subprocess.Popen(tool + ['--create', 'Sala', '--name', 'Ana', '--monster', '3:green', '--stage', 't1', '--start-with', '2'],
                                 stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        code = ''
        deadline = time.time() + 10
        while not code and time.time() < deadline:
            m = re.search(r'code ([A-Z0-9]{4})', first.stderr.readline())
            code = m.group(1) if m else ''
        self.assertEqual(len(code), 4)
        second = subprocess.run(tool + ['--code', code, '--name', 'Bia', '--monster', '1'], capture_output=True, text=True, timeout=10)
        first.communicate(timeout=10)
        self.assertEqual(second.returncode, 0, second.stderr)
        self.assertIn('WOTM_MATCH=3:green,1,t1', second.stdout)

    # match between two PCs: the second player joins (or the owner starts) after the Lobby's 10 s read timeout
    def test_host_waits_longer_than_the_read_timeout_for_players(self):
        tool = [sys.executable, str(REPO / 'tools' / 'net_lobby.py'), '--server', f'127.0.0.1:{self.port}', '--build', 'b1']
        first = subprocess.Popen(tool + ['--create', 'Sala', '--name', 'Ana', '--monster', '3', '--start-with', '2'],
                                 stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        m = re.search(r'code ([A-Z0-9]{4})', first.stderr.readline())
        self.assertIsNotNone(m)
        time.sleep(12)
        second = subprocess.run(tool + ['--code', m.group(1), '--name', 'Bia', '--monster', '1'], capture_output=True, text=True, timeout=10)
        out1, err1 = first.communicate(timeout=10)
        self.assertEqual(first.returncode, 0, err1)
        self.assertEqual(second.returncode, 0, second.stderr)
        self.assertIn('WOTM_LOCALPLAYER=1', out1)

    def test_joiner_waits_longer_than_the_read_timeout_for_the_start(self):
        tool = [sys.executable, str(REPO / 'tools' / 'net_lobby.py'), '--server', f'127.0.0.1:{self.port}', '--build', 'b1']
        with net_lobby.Lobby('127.0.0.1', self.port, 'b1') as host:
            code = host.create('Sala', 'Ana', 3)
            second = subprocess.Popen(tool + ['--code', code, '--name', 'Bia', '--monster', '1'],
                                      stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            host.wait_members(2)
            time.sleep(12)
            host.start()
            out2, err2 = second.communicate(timeout=10)
        self.assertEqual(second.returncode, 0, err2)
        self.assertIn('WOTM_LOCALPLAYER=2', out2)

    def test_repair_flag_sends_repair_in_hello_and_sets_env_except_thin_or_watch(self):
        match = {
            'lobby': 'WRLD', 'players': '8', 'stage': '9', 'wins': '0', 'mods': '',
            'monsters': '3,1,2,4,5,7,8,9', 'names': 'Ana,CPU2,CPU3,CPU4,Bia,CPU6,CPU7,CPU8',
            'seed': '5', 'step': '2', 'bots': '1,2,3,5,6,7', 'clock': '1',
            'you': '0', 'token': 't', 'port': '7777',
        }
        self.assertNotIn('WOTM_REPAIR', net_lobby.match_env(match, '127.0.0.1'))
        self.assertEqual(net_lobby.match_env(match, '127.0.0.1', repair=True).get('WOTM_REPAIR'), '1')
        self.assertNotIn('WOTM_REPAIR', net_lobby.match_env({**match, 'thin': '1'}, '127.0.0.1', repair=True))
        self.assertNotIn('WOTM_REPAIR', net_lobby.match_env({**match, 'watch': '1'}, '127.0.0.1', repair=True))
        self.assertEqual(net_lobby.match_env({**match, 'thin': '1', 'promote': '1'}, '127.0.0.1', repair=True).get('WOTM_REPAIR'), '1')
        with net_lobby.Lobby('127.0.0.1', self.port, 'b1', repair=True) as host:
            code = host.create('RepairRoom', 'Ana', 3)
            self.assertEqual(len(code), 4)


class BigMapRamTest(unittest.TestCase):
    """--ram: the HELLO says the game's RAM (ram=<MB>). A world on a big-map city (wotm_server --bigmap-stages) lists the city as a big map
    to a 128 MB game, whose fight there plays the big version (WOTM_BIGMAP=1); a 64 MB game's fight plays the city's stock version
    (docs/ONLINE.md "Big maps")."""
    port = 7991

    @classmethod
    def setUpClass(cls):
        if not SERVER.exists():
            raise unittest.SkipTest(f'{SERVER} does not exist: run tools\\build_net.bat')

    def setUp(self):
        BigMapRamTest.port += 1
        self.server = subprocess.Popen([str(SERVER), '--port', str(self.port), '--world', '--world-bots', '--world-wait', '1',
                                        '--world-stages', '9,4', '--bigmap-stages', '9'], stdout=subprocess.DEVNULL)
        self.addCleanup(lambda: (self.server.kill(), self.server.wait()))
        time.sleep(0.3)

    def world_row(self, lobby):
        lobby.send('LIST')
        row = ''
        while True:
            line = lobby.expect('')
            if line == 'END':
                return row
            if line.startswith('LOBBY WRLD '):
                row = line

    def test_ram_reaches_the_hello(self):
        with net_lobby.Lobby('127.0.0.1', self.port, 'b1', ram=128) as big, net_lobby.Lobby('127.0.0.1', self.port, 'b1') as small:
            self.assertIn(' bigmap=1', self.world_row(big))   # the server read ram=128: the city is a big map this game can play
            self.assertNotIn('bigmap', self.world_row(small))

    def run_tool(self, *extra):
        tool = [sys.executable, str(REPO / 'tools' / 'net_lobby.py'), '--server', f'127.0.0.1:{self.port}', '--build', 'b1',
                '--code', 'WRLD', '--monster', '3', *extra]
        return subprocess.run(tool, capture_output=True, text=True, timeout=30)

    def test_cli_ram_flag_plays_the_big_version(self):
        big = self.run_tool('--name', 'Ana', '--ram', '128')
        self.assertEqual(big.returncode, 0, big.stderr)
        self.assertIn('WOTM_BIGMAP=1', big.stdout)

    def test_cli_without_ram_plays_the_stock_version(self):
        small = self.run_tool('--name', 'Bia')
        self.assertEqual(small.returncode, 0, small.stderr)
        match = [l for l in small.stdout.splitlines() if l.startswith('WOTM_MATCH=')]
        self.assertEqual(len(match), 1, small.stdout)
        self.assertTrue(match[0].endswith(',9'), match[0])   # the stage field: the big-map city, stage 9
        self.assertNotIn('WOTM_BIGMAP', small.stdout)


class BrowseTest(unittest.TestCase):
    """The public list: a master (wotm_server --master) and servers started with --announce."""
    port = 7961

    @classmethod
    def setUpClass(cls):
        if not SERVER.exists():
            raise unittest.SkipTest(f'{SERVER} does not exist: run tools\\build_net.bat')

    def start(self, *args):
        p = subprocess.Popen([str(SERVER), *args], stdout=subprocess.DEVNULL)
        self.addCleanup(lambda: (p.kill(), p.wait()))
        return p

    def setUp(self):
        BrowseTest.port += 3
        self.master = self.port
        self.start('--master', '--port', str(self.master))
        time.sleep(0.3)

    def wait_rows(self, count):
        deadline = time.time() + 5
        while time.time() < deadline:
            rows = net_lobby.browse('127.0.0.1', self.master)
            if len(rows) == count:
                return rows
            time.sleep(0.1)
        self.fail(f'the master never listed {count} server(s)')

    def test_browse_lists_announced_servers_with_counts_and_ping(self):
        self.assertEqual(net_lobby.browse('127.0.0.1', self.master), [])
        self.start('--port', str(self.port + 1), '--announce', f'127.0.0.1:{self.master}', '--name', 'LanesPC', '--lobbies', '8')
        [row] = self.wait_rows(1)
        self.assertEqual({k: row[k] for k in ('ip', 'port', 'protocol', 'open', 'waiting', 'players', 'max', 'name')},
                         {'ip': '127.0.0.1', 'port': self.port + 1, 'protocol': net_lobby.PROTOCOL, 'open': 0, 'waiting': 0,
                          'players': 0, 'max': 8, 'name': 'LanesPC'})
        self.assertIsNotNone(row['ping'])   # the server answers on its port: reachable

    def test_cli_browse_prints_one_row_per_server(self):
        self.start('--port', str(self.port + 1), '--announce', f'127.0.0.1:{self.master}', '--name', 'Alpha')
        self.start('--port', str(self.port + 2), '--announce', f'127.0.0.1:{self.master}', '--name', 'Beta')
        self.wait_rows(2)
        out = subprocess.run([sys.executable, str(REPO / 'tools' / 'net_lobby.py'), '--browse', f'127.0.0.1:{self.master}'],
                             capture_output=True, text=True, timeout=10)
        self.assertEqual(out.returncode, 0, out.stderr)
        # the master lists servers in the order their announcements arrived: the two start together, so either may be first
        lines = sorted(out.stdout.strip().splitlines())
        self.assertEqual(len(lines), 2, out.stdout)
        self.assertRegex(lines[0], rf'^Alpha +127\.0\.0\.1:{self.port + 1} +0 lobbies \(0 waiting\) +0 players +ping \d+ ms$')
        self.assertRegex(lines[1], rf'^Beta +127\.0\.0\.1:{self.port + 2} ')

    def test_unreachable_and_other_version_servers_are_marked(self):
        with socket.create_connection(('127.0.0.1', self.master)) as s:   # a server that announced but no longer answers
            s.sendall(f'ANNOUNCE {net_lobby.PROTOCOL} 1 0 0 0 16 Gone\n'.encode())
            self.assertEqual(s.recv(64), b'OK\n')
        with socket.create_connection(('127.0.0.1', self.master)) as s:
            s.sendall(b'ANNOUNCE 99 2 0 0 0 16 Future\n')
            self.assertEqual(s.recv(64), b'OK\n')
        rows = {r['name']: r for r in self.wait_rows(2)}
        self.assertIsNone(rows['Gone']['ping'])
        self.assertEqual(net_lobby.row_text(rows['Gone']).split()[-1], 'unreachable')
        self.assertIn('needs another version', net_lobby.row_text(rows['Future']))


if __name__ == '__main__':
    unittest.main()
