#!/usr/bin/env python3
# ABOUTME: Tests for tools/build_id.py (the build identity the netcode compares): the same input in different folders gives the same id,
# ABOUTME: any change of code changes it, the compiler and the server-only files don't. Run: python tools/test_build_id.py
import posixpath
import re
import sys
import tempfile
import unittest
from unittest import mock
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import build_id  # noqa: E402

CACHE = """# CMake cache
CMAKE_BUILD_TYPE:STRING=Release
CMAKE_CXX_COMPILER:FILEPATH=C:/VS/VC/Tools/MSVC/{ver}/bin/Hostx64/x64/cl.exe
CMAKE_CXX_FLAGS_RELEASE:STRING=/O2 /Ob2 /DNDEBUG
WOTM_NATIVE_DIR:PATH={repo}/native
"""


def make_tree(root, ver='14.44.35207', native_text='int a;\n', crlf=False):
    """Minimal repo + runtime: native/, patches, recomp/retail, PS2Recomp (HEAD in a file) and the build_dev CMakeCache."""
    repo, runtime = root / 'repo', root / 'repo' / 'runtime'
    nl = '\r\n' if crlf else '\n'
    files = {
        repo / 'native' / 'a.hpp': native_text,
        repo / 'native' / 'runtime' / 'b.inc': 'void f();\n',
        repo / 'native' / 'net' / 'build' / 'junk.obj': 'ignored\n',   # build output: not part of the id
        repo / 'native' / 'net' / 'wotm_net_proto.hpp': 'struct Hello {};\n',   # the wire: clients and server compile it
        repo / 'native' / 'net' / 'wotm_net_server.cpp': 'void serve();\n',   # only wotm_server compiles it
        repo / 'tools' / 'runtime_patch' / 'wotm-runtime.patch': '+x\n',
        repo / 'tools' / 'vu0native.py': 'CODE_SIZE = 4096\n',   # generates the VU0 programs the game runs
        repo / 'recomp' / 'retail' / 'f_100.cpp': 'void f_100() {}\n',
        runtime / 'build_dev' / 'CMakeCache.txt': CACHE.format(ver=ver, repo=str(repo).replace('\\', '/')),
    }
    for p, text in files.items():
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(text.replace('\n', nl).encode())
    return repo, runtime


# The parts of wotm_live.inc that only draw, present or collect what the window draws (wotm_live.inc includes them)
LIVE_PRESENTATION = ('native/runtime/wotm_bootscreen.inc', 'native/runtime/wotm_window.inc', 'native/runtime/wotm_framecapture.inc',
                     'native/runtime/wotm_present.inc')

# The ways code changes what the game computes: a writable pointer to guest RAM (a hook's uint8_t *rdram; a const one only reads), a
# cast that drops const (const_cast, or a C cast of rdram to a pointer), a write into guest RAM (an index store, the guestmem writers),
# the EE's context, the runtime, a hook it registers, a g_wotm* global it sets
ASSIGN = r'\s*(=(?!=)|[-+|&^]=|<<=|>>=|\+\+|--)'
WRITES = re.compile(r'(?<!const )\buint8_t\s*\*\s*rdram|const_cast<|\(\s*[\w:]+\s*\*\s*\)\s*rdram\b|rdram\[[^;]*\]' + ASSIGN + r'|'
                    r'(\+\+|--)\s*rdram\[|guestmem::|R5900Context|ctx->|runtime->|PS2Runtime &|registerFunction|hostLeaf|ps2_stubs::|'
                    r'setReturn|setReg|g_wotm\w*' + ASSIGN + r'|(\+\+|--)\s*g_wotm')
# and a write to a global the simulation reads: an atomic's store, fetch_*, exchange or compare_exchange_*, an assignment, ++ or --
GLOBAL_WRITE = re.compile(r'\b(g_\w+)(\.(store|fetch_\w+|exchange|compare_exchange_\w+)\(|' + ASSIGN + r')|(\+\+|--)\s*(g_\w+)')
LITERAL_OR_COMMENT = re.compile(r'"(\\.|[^"\\\n])*"|\'(\\.|[^\'\\\n])*\'|//[^\n]*|/\*.*?\*/', re.S)


def strip_comments(text):
    """The text without comments; string and character literals stay (a // or /* inside one is not a comment)."""
    return LITERAL_OR_COMMENT.sub(lambda m: m.group(0) if m.group(0)[0] in '"\'' else '', text)


_sim_reads = None


def simulation_reads():
    """The g_ names the simulation mentions: SIMULATION's files and the runtime patches (comments and a std::atomic declaration
    left out, so a global the simulation only declares for the window, like settings::g_presentHz, is not read by it)."""
    global _sim_reads
    if _sim_reads is None:
        texts = []
        for rel in build_id.SIMULATION:
            root = build_id.REPO / rel
            texts += [p.read_text(errors='replace') for p in ([root] if root.is_file() else root.rglob('*')) if p.is_file()]
        texts += [p.read_text(errors='replace') for p in (build_id.REPO / 'tools' / 'runtime_patch').glob('*.patch')]
        names = set()
        for t in texts:
            t = re.sub(r'std::atomic<[^>]*>\s+g_\w+', '', strip_comments(t))
            names |= set(re.findall(r'\bg_\w+', t))
        _sim_reads = names
    return _sim_reads


def defines(text, m):
    """Whether GLOBAL_WRITE's match m defines its name ('constexpr uint32_t g_x = ...', 'static int *g_x = ...': a type right before
    it) instead of writing it."""
    before = re.search(r'(\w+|[>*&])\s*$', text[max(0, m.start() - 80):m.start()])
    return bool(m.group(1) and m.group(4) == '=' and before and before.group(1) not in ('return', 'else', 'do', 'co_return'))


def definitions(text):
    """The g_ globals the text (comments stripped) defines with an initializer."""
    return {m.group(1) for m in GLOBAL_WRITE.finditer(text) if defines(text, m)}


_presentation_globals = None


def presentation_globals():
    """The g_ globals the PRESENTATION files define: theirs to assign, whoever else mentions the name."""
    global _presentation_globals
    if _presentation_globals is None:
        names = set()
        for rel in build_id.PRESENTATION:
            root = build_id.REPO / rel
            for p in ([root] if root.is_file() else [q for q in root.rglob('*') if q.suffix in ('.hpp', '.h', '.cpp', '.inc')]):
                names |= definitions(strip_comments(p.read_text(errors='replace')))
        _presentation_globals = names
    return _presentation_globals


def game_state_write(text, sim_reads=None, own=None):
    """The first way the text changes what the game computes (WRITES, or GLOBAL_WRITE to a name in sim_reads, by default
    simulation_reads()), or None. An assignment, ++ or -- to a global in own (by default presentation_globals()) or defined in the
    text itself is presentation's (a simulation file's global of the same name, in its own namespace, is another variable); an
    atomic's store, fetch_*, exchange or compare_exchange_* is checked by name alone. A pattern check, not a proof."""
    text = strip_comments(text)
    if m := WRITES.search(text):
        return m.group(0)
    reads = simulation_reads() if sim_reads is None else sim_reads
    own = (presentation_globals() if own is None else own) | definitions(text)
    for m in GLOBAL_WRITE.finditer(text):
        name = m.group(1) or m.group(6)
        if not defines(text, m) and name in reads and (m.group(3) or name not in own):
            return m.group(0)
    return None


INCLUDE = re.compile(r'^\s*#\s*include\s*(?:"([^"]+)"|<([^>]+)>|(\S+))', re.M)


def client_includes(repo=None, roots=None):
    """Follows the include graph from the files the clients compile. Returns (reached, parents, unfollowed): the repo-relative paths
    reached (the roots too), each included file's first includer, and the include lines the walk cannot follow (a macro).
    Default roots: every file in native/ (as tree_digest lists them) under SIMULATION or PRESENTATION, and every include the runtime
    patches add to PS2Recomp's sources (the + lines of tools/runtime_patch/*.patch, resolved like an include from native/).
    An include is resolved by path (from the including file's folder, then the clients' include folders native/, native/runtime and
    native/net, then the repo) and, failing that, by basename against the files of those three folders (a spelling the walk does not
    know), so no spelling slips past. native/tests holds stubs of PS2Recomp's headers, so basenames are not matched there."""
    repo = repo or build_id.REPO
    include_dirs = ('native', 'native/runtime', 'native/net')
    files = {p.relative_to(repo).as_posix() for p in (repo / 'native').rglob('*')
             if p.is_file() and not {'build', '__pycache__'} & set(p.relative_to(repo).parts[:-1])}
    by_name = {}
    for rel in files:
        if posixpath.dirname(rel) in include_dirs:
            by_name.setdefault(posixpath.basename(rel), []).append(rel)

    def resolve(target, from_rel):
        for folder in (posixpath.dirname(from_rel),) + include_dirs + ('',):
            rel = posixpath.normpath(posixpath.join(folder, target))
            if rel in files:
                return [rel]
        return by_name.get(posixpath.basename(target), [])   # a system or PS2Recomp header, unless an include folder has that name

    stack = []
    if roots is None:
        roots = [rel for rel in files if any(rel == e or rel.startswith(e + '/') for e in build_id.SIMULATION + build_id.PRESENTATION)]
        for patch in sorted((repo / 'tools' / 'runtime_patch').glob('*.patch')):
            for line in patch.read_text(errors='replace').splitlines():
                if line.startswith('+') and (m := INCLUDE.match(line[1:])):
                    for rel in resolve(m.group(1) or m.group(2) or m.group(3), 'native/'):
                        stack.append((rel, patch.relative_to(repo).as_posix()))
    stack += [(rel, None) for rel in sorted(roots)]
    reached, parents, unfollowed = set(), {}, []
    while stack:
        rel, parent = stack.pop()
        if rel in reached:
            continue
        reached.add(rel)
        if parent is not None:
            parents[rel] = parent
        for quoted, angled, other in INCLUDE.findall((repo / rel).read_text(errors='replace')):
            if other:
                unfollowed.append(f'{rel}: #include {other}')
                continue
            stack += [(r, rel) for r in resolve(quoted or angled, rel) if r not in reached]
    return reached, parents, sorted(unfollowed)


class BuildIdTest(unittest.TestCase):
    def compute(self, repo, runtime, commit='2c5fbb9'):
        return build_id.compute(repo, runtime, 'build_dev', ps2recomp_commit=commit)

    def test_same_sources_in_other_folders_give_the_same_id(self):
        with tempfile.TemporaryDirectory() as a, tempfile.TemporaryDirectory() as b:
            ida = self.compute(*make_tree(Path(a)))
            idb = self.compute(*make_tree(Path(b) / 'other folder'))
            self.assertEqual(ida, idb)
            self.assertRegex(ida, r'^wl-[0-9a-f]{16}$')

    def test_line_endings_do_not_matter(self):
        with tempfile.TemporaryDirectory() as a, tempfile.TemporaryDirectory() as b:
            self.assertEqual(self.compute(*make_tree(Path(a))), self.compute(*make_tree(Path(b), crlf=True)))

    def test_code_and_commit_changes_change_the_id(self):
        with tempfile.TemporaryDirectory() as a, tempfile.TemporaryDirectory() as b:
            base = self.compute(*make_tree(Path(a)))
            self.assertNotEqual(base, self.compute(*make_tree(Path(b), native_text='int b;\n')))
            self.assertNotEqual(base, self.compute(*make_tree(Path(a)), commit='0000000'))

    def test_the_compiler_does_not_change_the_id(self):
        # game code builds with strict FP, so Windows (MSVC) and the Mac (AppleClang, arm64) simulate alike and must be able to
        # play together; if two compilers ever disagree, the server's per-frame state hash stops the match
        with tempfile.TemporaryDirectory() as a, tempfile.TemporaryDirectory() as b, tempfile.TemporaryDirectory() as c:
            msvc = self.compute(*make_tree(Path(a)))
            self.assertEqual(msvc, self.compute(*make_tree(Path(b), ver='14.44.35208')))
            self.assertEqual(msvc, self.compute(*make_clang_tree(Path(c), '17.0.0.17000013', 'arm64')))

    def test_the_browser_build_plays_with_the_native_dev_build(self):
        # build_web (Emscripten) is build_dev's code, VU0 microprograms included (every build rounds to nearest): the same states, so
        # browser and native players can share a lobby; the LTCG build stays apart
        with tempfile.TemporaryDirectory() as a:
            repo, runtime = make_tree(Path(a))
            dev = build_id.compute(repo, runtime, 'build_dev', ps2recomp_commit='2c5fbb9')
            self.assertEqual(dev, build_id.compute(repo, runtime, 'build_web', ps2recomp_commit='2c5fbb9'))
            self.assertNotEqual(dev, build_id.compute(repo, runtime, 'build', ps2recomp_commit='2c5fbb9'))

    def test_the_linux_build_plays_with_the_native_dev_build(self):
        # build_linux (tools/build_runtime_linux.sh: build_dev's flags for x86-64 Linux, the server's copy of a world fight) is build_dev's
        # code: the copy must share the members' lobby
        with tempfile.TemporaryDirectory() as a:
            repo, runtime = make_tree(Path(a))
            dev = build_id.compute(repo, runtime, 'build_dev', ps2recomp_commit='2c5fbb9', simulation=True)
            self.assertEqual(dev, build_id.compute(repo, runtime, 'build_linux', ps2recomp_commit='2c5fbb9', simulation=True))

    def test_the_128_mb_builds_play_with_the_64_mb_ones(self):
        # build_server, build_web128 and build_linux128 are build_dev's, build_web's and build_linux's code with 128 MB of guest RAM: a
        # page that loads its 128 MB build for a big-map stage keeps the simulation id its lobby connection said, and the copy (on
        # the Mac or the VM's Linux) shares the members' lobby
        with tempfile.TemporaryDirectory() as a:
            repo, runtime = make_tree(Path(a))
            dev = build_id.compute(repo, runtime, 'build_dev', ps2recomp_commit='2c5fbb9', simulation=True)
            for b in ('build_server', 'build_web128', 'build_linux128'):
                self.assertEqual(dev, build_id.compute(repo, runtime, b, ps2recomp_commit='2c5fbb9', simulation=True))

    def test_build_output_is_ignored(self):
        with tempfile.TemporaryDirectory() as a:
            repo, runtime = make_tree(Path(a))
            before = self.compute(repo, runtime)
            (repo / 'native' / 'net' / 'build' / 'junk.obj').write_text('changed')
            self.assertEqual(before, self.compute(repo, runtime))
            # any build folder inside native/ (tests, future tools) is build output
            other = repo / 'native' / 'tests' / 'build' / 'x.obj'
            other.parent.mkdir(parents=True)
            other.write_text('output')
            self.assertEqual(before, self.compute(repo, runtime))

    def test_file_order_is_the_same_on_every_os(self):
        # Path objects sort case-insensitively on Windows and by path parts on POSIX: the tree digest must order files by their
        # relative path string (case-sensitive), or the same files give a different id on Windows and the Mac
        with tempfile.TemporaryDirectory() as a:
            root = Path(a)
            for rel in ('README.md', 'ps2recomp.patch', 'a-c.txt', 'a/b.txt'):
                (root / rel).parent.mkdir(parents=True, exist_ok=True)
                (root / rel).write_text(rel)
            h = build_id.hashlib.sha256()
            for rel in sorted(('README.md', 'ps2recomp.patch', 'a-c.txt', 'a/b.txt')):
                h.update(rel.encode() + b'\0' + build_id.text_digest(root / rel).encode() + b'\n')
            self.assertEqual(build_id.tree_digest(root), h.hexdigest())


class SimulationIdTest(unittest.TestCase):
    """The simulation id leaves out the files that only draw or present (build_id.PRESENTATION), the ones not in the game (NOT_IN_GAME) and
    the ones only wotm_server compiles (SERVER_ONLY): two builds that differ only there compute the same states and may share a lobby; the
    full id still tells them apart (it picks the build a page loads)."""

    def ids(self, repo, runtime):
        return (build_id.compute(repo, runtime, 'build_dev', ps2recomp_commit='2c5fbb9', simulation=True),
                build_id.compute(repo, runtime, 'build_dev', ps2recomp_commit='2c5fbb9'))

    def test_a_presentation_change_leaves_the_simulation_id(self):
        with tempfile.TemporaryDirectory() as a:
            repo, runtime = make_tree(Path(a))
            (repo / 'native' / 'wotm_native.hpp').write_text('// draw\n')
            (repo / 'native' / 'assets' / 'font.ttf').parent.mkdir(parents=True)
            (repo / 'native' / 'assets' / 'font.ttf').write_text('glyphs\n')
            sim, full = self.ids(repo, runtime)
            (repo / 'native' / 'wotm_native.hpp').write_text('// draw it another way\n')
            (repo / 'native' / 'assets' / 'font.ttf').write_text('other glyphs\n')
            sim2, full2 = self.ids(repo, runtime)
            self.assertEqual(sim, sim2)
            self.assertNotEqual(full, full2)
            self.assertRegex(sim, r'^wl-[0-9a-f]{16}$')

    def test_a_new_presentation_file_leaves_the_id_other_builds_compute_without_it(self):
        # clients on a build from before the file existed and clients on one with it must still share lobbies
        with tempfile.TemporaryDirectory() as a:
            repo, runtime = make_tree(Path(a))
            before, full_before = self.ids(repo, runtime)
            (repo / 'native' / 'wotm_matchresult.hpp').write_text('// reads the score\n')
            after, full_after = self.ids(repo, runtime)
            self.assertIn('native/wotm_matchresult.hpp', build_id.PRESENTATION)
            self.assertEqual(before, after)
            self.assertNotEqual(full_before, full_after)

    def test_a_simulation_change_moves_the_simulation_id(self):
        with tempfile.TemporaryDirectory() as a:
            repo, runtime = make_tree(Path(a))
            sim, _ = self.ids(repo, runtime)
            (repo / 'native' / 'runtime' / 'b.inc').write_text('void g();\n')
            self.assertNotEqual(sim, self.ids(repo, runtime)[0])
            (repo / 'tools' / 'runtime_patch' / 'wotm-runtime.patch').write_text('+y\n')
            self.assertNotEqual(sim, self.ids(repo, runtime)[0])

    def test_a_vu0_generator_change_moves_the_simulation_id(self):
        # the VU0 programs are generated at build time from tools/vu0native.py: a change there changes the game's states with no
        # file in native/ changing
        with tempfile.TemporaryDirectory() as a:
            repo, runtime = make_tree(Path(a))
            sim, _ = self.ids(repo, runtime)
            (repo / 'tools' / 'vu0native.py').write_text('CODE_SIZE = 4096\nKNOWN = 1\n')
            self.assertNotEqual(sim, self.ids(repo, runtime)[0])

    def test_a_server_only_change_leaves_the_simulation_id(self):
        # wotm_server is the only binary that compiles native/net's server files: a change there changes no player's states, so the
        # players keep their build and only the server is redeployed. The wire (wotm_net_proto.hpp) is compiled by the clients too
        # and still moves the id
        with tempfile.TemporaryDirectory() as a:
            repo, runtime = make_tree(Path(a))
            sim, full = self.ids(repo, runtime)
            (repo / 'native' / 'net' / 'wotm_net_server.cpp').write_text('void serve(int more);\n')
            self.assertIn('native/net/wotm_net_server.cpp', build_id.SERVER_ONLY)
            self.assertEqual(sim, self.ids(repo, runtime)[0])
            self.assertNotEqual(full, self.ids(repo, runtime)[1])
            (repo / 'native' / 'net' / 'wotm_net_proto.hpp').write_text('struct Hello { int version; };\n')
            self.assertNotEqual(sim, self.ids(repo, runtime)[0])

    def test_server_only_files_are_compiled_by_no_client(self):
        # the proof that a SERVER_ONLY (or NOT_IN_GAME) file never reaches a player's build: the include graph, followed from every file
        # the clients compile (SIMULATION and PRESENTATION, plus the includes the runtime patch adds to PS2Recomp's sources), never
        # reaches one. The clients link the whole wotm_net static library, but the linker only pulls an object that something they
        # compiled refers to, and that needs the object's header. A client file with an include the walk cannot follow (a macro) fails
        reached, parents, unfollowed = client_includes()
        self.assertEqual(unfollowed, [], 'includes the walk cannot follow')
        for must in ('native/net/wotm_net_proto.hpp', 'native/net/wotm_net_client.hpp', 'native/net/wotm_net_wslink.hpp', 'native/wotm_syms.h'):
            self.assertIn(must, reached, 'the walk did not reach a file the clients compile: it is broken')
        left_out = build_id.SERVER_ONLY + build_id.NOT_IN_GAME
        for rel in sorted(reached):
            if any(rel == e or rel.startswith(e + '/') for e in left_out):
                chain, at = [rel], rel
                while at in parents:
                    at = parents[at]
                    chain.append(at)
                self.fail(f'a client compiles {rel}, filed as left out: ' + ' <- '.join(chain))
        for rel in build_id.SERVER_ONLY:
            self.assertTrue(rel.startswith('native/net/'), f'{rel}: only native/net has server-only code')

    def test_the_include_walk_follows_every_spelling(self):
        # the forms an include takes in native/ and the patch: "x", <x>, "net/x", "../net/x", "./x", "native/net/x", a trailing comment,
        # and a macro, which the walk refuses instead of guessing
        with tempfile.TemporaryDirectory() as a:
            native = Path(a) / 'native'
            (native / 'net').mkdir(parents=True)
            (native / 'runtime').mkdir()
            (native / 'net' / 'a.hpp').write_text('#include <b.hpp>\n')
            (native / 'net' / 'b.hpp').write_text('')
            (native / 'net' / 'c.hpp').write_text('')
            (native / 'runtime' / 'r.inc').write_text('#include "../net/c.hpp"  // comment\n# include  "./s.inc"\n#include "native/net/b.hpp"\n')
            (native / 'runtime' / 's.inc').write_text('#include INCLUDE_MACRO\n#include <cstdio>\n')
            (native / 'top.cpp').write_text('#include "net/a.hpp"\n#include "runtime/r.inc"\n')
            reached, parents, unfollowed = client_includes(Path(a), ['native/top.cpp'])
            self.assertEqual(reached, {'native/top.cpp', 'native/net/a.hpp', 'native/net/b.hpp', 'native/net/c.hpp', 'native/runtime/r.inc',
                                       'native/runtime/s.inc'})
            self.assertIn(parents['native/net/b.hpp'], ('native/net/a.hpp', 'native/runtime/r.inc'))   # b.hpp is included from both
            self.assertNotIn('native/top.cpp', parents)
            self.assertEqual(unfollowed, ['native/runtime/s.inc: #include INCLUDE_MACRO'])

    def test_the_simulation_id_differs_from_the_full_id(self):
        # a page compares one and loads by the other: they must never be mistaken for each other
        with tempfile.TemporaryDirectory() as a:
            sim, full = self.ids(*make_tree(Path(a)))
            self.assertNotEqual(sim, full)

    def test_write_puts_both_ids_next_to_the_exe(self):
        # wotm.buildid (sent and compared by lobbies) holds the simulation id, wotm.fullid the full one; the CLI prints either
        with tempfile.TemporaryDirectory() as a:
            repo, runtime = make_tree(Path(a))
            out = runtime / 'build_dev' / 'ps2xRuntime'
            out.mkdir(parents=True)
            sim, full = self.ids(repo, runtime)
            build_id.write_ids(runtime, 'build_dev', sim, full)
            self.assertEqual((out / 'wotm.buildid').read_text(), sim + '\n')
            self.assertEqual((out / 'wotm.fullid').read_text(), full + '\n')

    def test_the_core_simulation_files_are_never_left_out(self):
        core = ('native/runtime/wotm_sync.inc', 'native/runtime/wotm_overrides.cpp', 'native/runtime/wotm_live.inc',
                'native/net/wotm_net_proto.hpp', 'native/net/wotm_lockstep.hpp', 'native/net/wotm_net_client.cpp', 'native/net/wotm_modifiers.hpp',
                'native/net/wotm_monsters.hpp', 'native/net/wotm_confighash.hpp', 'native/net/wotm_prediction.hpp', 'native/net/CMakeLists.txt',
                'native/runtime/wotm_snd.inc', 'native/runtime/wotm_rollback.inc', 'native/wotm_detmath.cpp', 'native/wotm_lockon.hpp',
                'native/runtime/wotm_creator.inc', 'native/wotm_model.hpp', 'native/wotm_tint.hpp', 'native/runtime/wotm_mapedit_view.inc',
                'native/runtime/wotm_trainview.inc', 'native/runtime/wotm_orbit.inc', 'native/runtime/wotm_pad.inc',
                'native/runtime/wotm_modifiers.inc')
        for rel in core:
            left_out = build_id.PRESENTATION + build_id.NOT_IN_GAME + build_id.SERVER_ONLY
            self.assertFalse(any(rel == p or rel.startswith(p + '/') or p.startswith(rel + '/') for p in left_out), rel)
            self.assertTrue(any(rel == p or rel.startswith(p + '/') for p in build_id.SIMULATION), rel)

    def test_every_native_file_is_classified_exactly_once(self):
        # a new file in native/ must be filed as simulation, presentation or not in the game, or this fails: nobody picks by accident
        # (an unlisted file would count as simulation and fork the id for every PR that touches it)
        lists = {'SIMULATION': build_id.SIMULATION, 'PRESENTATION': build_id.PRESENTATION, 'NOT_IN_GAME': build_id.NOT_IN_GAME,
                 'SERVER_ONLY': build_id.SERVER_ONLY}
        for p in (build_id.REPO / 'native').rglob('*'):
            rel = p.relative_to(build_id.REPO).as_posix()
            if not p.is_file() or {'build', '__pycache__'} & set(rel.split('/')[:-1]):   # as tree_digest: folders, not the file's name
                continue
            homes = [(name, e) for name, entries in lists.items() for e in entries if rel == e or rel.startswith(e + '/')]
            self.assertEqual(len(homes), 1, f'{rel}: file it under exactly one entry of SIMULATION, PRESENTATION, NOT_IN_GAME, SERVER_ONLY (now {homes})')

    def test_every_listed_entry_exists(self):
        for entries in (build_id.SIMULATION, build_id.PRESENTATION, build_id.NOT_IN_GAME, build_id.SERVER_ONLY):
            for rel in entries:
                self.assertTrue((build_id.REPO / rel).exists(), f'{rel}: listed but not in the repo')
                self.assertTrue(rel.startswith('native/') and not rel.endswith('/') and '\\' not in rel,
                                f'{rel}: write it as native/<path> with forward slashes and no trailing slash')

    def test_a_misspelled_left_out_entry_stops_the_id(self):
        # compute() strips 'native/' from every left-out entry: one outside native/ would skip the wrong path, so it is refused
        with tempfile.TemporaryDirectory() as a:
            repo, runtime = make_tree(Path(a))
            for bad in ('tools/build_id.py', 'native/runtime/', 'native\\runtime\\b.inc'):
                with mock.patch.object(build_id, 'NOT_IN_GAME', (bad,)), self.assertRaises(ValueError, msg=bad):
                    self.ids(repo, runtime)

    def test_presentation_files_do_not_write_game_state(self):
        # the ways code here changes what the game computes (game_state_write); a pattern check, so a listed file that does any of
        # them fails
        for rel in build_id.PRESENTATION:
            root = build_id.REPO / rel
            files = [root] if root.is_file() else [p for p in root.rglob('*') if p.suffix in ('.hpp', '.h', '.cpp', '.inc')]
            for p in files:
                found = game_state_write(p.read_text(errors='replace'))
                self.assertIsNone(found, f'{p.relative_to(build_id.REPO)} looks like simulation code: {found}')

    def test_the_write_check_tells_reading_the_game_from_changing_it(self):
        # a hook that takes the guest RAM read-only (const) only reads it; an atomic that only presentation code reads is the
        # window's business; an atomic the simulation reads, a writable RAM pointer, a const_cast and a cheat are the game's
        sim_reads = {'g_simRead'}
        self.assertIsNone(game_state_write('void wotmHudAnchor(const uint8_t *rdram, float cx) { if (!rdram) return; }', sim_reads, set()))
        self.assertIsNone(game_state_write('static std::atomic<bool> g_drawOnly{false};\nvoid f() { g_drawOnly.store(true); }', sim_reads, set()))
        self.assertIsNone(game_state_write('const char *u = "http://x"; /* note */ int a = 1;', sim_reads, set()))
        self.assertIsNone(game_state_write('constexpr uint32_t g_simRead = 0x6F8770;\nstatic int *g_simRead = nullptr;', sim_reads, set()))
        self.assertIsNotNone(game_state_write('return g_simRead = 1;', sim_reads, set()))
        # a file's own global, named like one a simulation file reads in its own namespace, is the file's to write; its atomic is not
        self.assertIsNone(game_state_write('static float g_simRead = 0.f;\nvoid post(float a) { g_simRead = a; ++g_simRead; }', sim_reads, set()))
        self.assertIsNotNone(game_state_write('static float g_simRead = 0.f;\nvoid f() { g_simRead.store(1); }', sim_reads, set()))
        for text in ('void hook(uint8_t *rdram, R5900Context *c);', 'f(const_cast<uint8_t *>(rdram));', 'g_simRead.store(1);',
                     'g_simRead.exchange(2);', 'g_wotmCheats = n;', 'g_wotmCheatKill |= 1;',
                     'void hook(uint8_t* rdram);', 'f((uint8_t *)rdram);', 'f(const_cast<void *>(p));', 'wotm::guestmem::put(ram, a, 1);',
                     'g_simRead = 1;', 'g_simRead += 2;', '++g_simRead;', 'g_simRead--;', 'g_simRead.compare_exchange_weak(a, b);',
                     'const char *u = "http://x"; g_simRead.store(1);', 'const char *s = "/*"; g_simRead.store(1); // */'):
            self.assertIsNotNone(game_state_write(text, sim_reads, set()), text)

    def test_the_live_layer_keeps_only_simulation_code(self):
        # wotm_live.inc is simulation (it installs hooks, writes the debug menu's cheats, takes the menu logo out of RAM and slews the
        # vblank clock); its drawing, window, capture and present code is in presentation files it includes, so a render change does not
        # move the simulation id. A drawing or window call back in wotm_live.inc fails here: it goes in one of those files
        live = build_id.REPO / 'native' / 'runtime' / 'wotm_live.inc'
        text = strip_comments(live.read_text(errors='replace'))
        for rel in LIVE_PRESENTATION:
            self.assertIn(rel, build_id.PRESENTATION)
            self.assertIn(f'#include "{posixpath.basename(rel)}"', text, f'wotm_live.inc does not include {rel}')
        drawing = re.compile(r'\b(Draw[A-Z]\w*|BeginDrawing|EndDrawing|ClearBackground|Begin\w*Mode|End\w*Mode|rl[A-Z]\w*|LoadFont\w*|'
                             r'LoadRenderTexture|SetWindow\w*|SetTargetFPS|ToggleFullscreen|ToggleBorderlessWindowed)\s*\(')
        found = drawing.search(text)
        self.assertIsNone(found, f'wotm_live.inc draws or manages the window ({found and found.group(0)}): move it to a presentation file')

    def test_a_change_in_the_live_presentation_files_leaves_the_simulation_id(self):
        with tempfile.TemporaryDirectory() as a:
            repo, runtime = make_tree(Path(a))
            for rel in LIVE_PRESENTATION + ('native/runtime/wotm_live.inc',):
                (repo / rel).parent.mkdir(parents=True, exist_ok=True)
                (repo / rel).write_text('// draws\n')
            sim, full = self.ids(repo, runtime)
            for rel in LIVE_PRESENTATION:
                (repo / rel).write_text('// draws it another way\n')
                self.assertEqual(sim, self.ids(repo, runtime)[0], rel)
                self.assertNotEqual(full, self.ids(repo, runtime)[1], rel)
                full = self.ids(repo, runtime)[1]
            (repo / 'native' / 'runtime' / 'wotm_live.inc').write_text('// installs a hook\n')
            self.assertNotEqual(sim, self.ids(repo, runtime)[0])


def make_clang_tree(root, ver, cpu):
    """make_tree with a clang build: CMakeCache with /usr/bin/c++ and the compiler/system files CMake writes under CMakeFiles/<ver>."""
    repo, runtime = make_tree(root)
    build = runtime / 'build_dev'
    (build / 'CMakeCache.txt').write_text('CMAKE_BUILD_TYPE:STRING=Release\nCMAKE_CXX_COMPILER:FILEPATH=/usr/bin/c++\n'
                                          'CMAKE_CXX_FLAGS_RELEASE:STRING=-O3 -DNDEBUG\n')
    files = build / 'CMakeFiles' / '4.4.5'
    files.mkdir(parents=True)
    (files / 'CMakeCXXCompiler.cmake').write_text(f'set(CMAKE_CXX_COMPILER "/usr/bin/c++")\nset(CMAKE_CXX_COMPILER_ID "AppleClang")\n'
                                                  f'set(CMAKE_CXX_COMPILER_VERSION "{ver}")\n')
    (files / 'CMakeSystem.cmake').write_text(f'set(CMAKE_SYSTEM_NAME "Darwin")\nset(CMAKE_SYSTEM_PROCESSOR "{cpu}")\n')
    return repo, runtime


if __name__ == '__main__':
    unittest.main()
