#!/usr/bin/env python3
# ABOUTME: Tests for tools/scene_cut.py, which models cuts to a server-to-client scene stream (area of interest, quantization,
# ABOUTME: game-state messages, lower rate) on WOTM_SCENEBYTES records. Run: python3 tools/test_scene_cut.py
import math
import random
import struct
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import scene_bytes  # noqa: E402
import scene_cut  # noqa: E402


def section(tag, count, body):
    return struct.pack('<BII', tag, count, len(body)) + body


def record(g, sections):
    body = b''.join(sections)
    return b'SCNB' + struct.pack('<II', g, len(body)) + body


def matrix(x, y, z, yaw=0.0, s=1.0):
    c, n = math.cos(yaw) * s, math.sin(yaw) * s
    return struct.pack('<16f', c, n, 0, 0, -n, c, 0, 0, 0, 0, s, 0, x, y, z, 1)


def item(node, pos, cs=0, pal=0, yaw=0.0):
    # the fixed 124-byte layout of wotm_scenebytes.hpp's item(): no own light, no point lights
    return (struct.pack('<I', node) + matrix(*pos, yaw=yaw) + struct.pack('<Bf2f4ffBfHHIhBBIB', 0x44, 1.0, 0, 0, 1, 1, 1, 1, 0.0, 0, 0.0,
                                                                      0, 0, cs, 8, 0, 0, pal, 0) + b'\x00')


def sprite(pos, key):
    return struct.pack('<3fff4fIQ4fIhBI', *pos, 2.0, 0.0, 1, 1, 1, 1, 5, 0, 0, 0, 1, 1, 0, 8, 0, key)


def particles(base, pts):
    body = struct.pack('<IIif', base, 3, len(pts), 0.0)
    body += b''.join(struct.pack('<4f', *p, 1.0) for p in pts) + b''.join(struct.pack('<h', 5) for _ in pts)
    return body


def monsters(positions):
    return section(17, len(positions), b''.join(struct.pack('<III3f', k, 0x1000 + k, 0x2000 + k, *p) for k, p in enumerate(positions)))


def frame(g, items=(), sprites=(), systems=(), mons=((0, 0, 0), (5000, 0, 0)), pal=()):
    secs = [section(1, len(items), b''.join(items))]
    if pal:
        secs.append(section(7, len(pal), b''.join(struct.pack('<I', b) + b''.join(matrix(0, 0, 0) for _ in range(32)) for b in pal)))
    secs.append(section(8, len(sprites), b''.join(sprites)))
    secs.append(section(9, len(systems), b''.join(systems)))
    secs.append(section(15, 1, b'\x00' * 40))
    secs.append(monsters(mons))
    return scene_bytes.parse(record(g, secs))[0]


class ParseTest(unittest.TestCase):
    def test_items_sprites_particles_and_monsters_come_back(self):
        f = frame(1, items=[item(7, (10, 20, 30), cs=0x500)], sprites=[sprite((1, 2, 3), 9)], systems=[particles(0x900, [(4, 5, 6)])],
                  pal=[0x77])
        s = scene_cut.decode(f)
        self.assertEqual(s.items[0].node, 7)
        self.assertEqual(s.items[0].cs, 0x500)
        self.assertEqual(s.items[0].pos, (10.0, 20.0, 30.0))
        self.assertEqual(s.sprites[0].pos, (1.0, 2.0, 3.0))
        self.assertEqual(s.systems[0].n, 1)
        self.assertEqual(s.systems[0].pos[0][:3], (4.0, 5.0, 6.0))
        self.assertEqual([p.blk for p in s.palettes], [0x77])
        self.assertEqual([m.pos for m in s.monsters], [(0.0, 0.0, 0.0), (5000.0, 0.0, 0.0)])
        self.assertEqual(scene_cut.encode_raw(s), scene_bytes.raw_record(f)[12:])

    def test_the_other_views_are_left_out(self):
        inner = record(1, [section(1, 1, item(9, (0, 0, 0)))])
        f = scene_bytes.parse(record(1, [section(1, 1, item(7, (0, 0, 0))), section(20, 1, inner), section(30, 1, inner), monsters([(0, 0, 0)])]))[0]
        s = scene_cut.decode(f)
        self.assertEqual([it.node for it in s.items], [7])
        self.assertNotIn(20, s.order)
        self.assertNotIn(30, s.order)


class AreaOfInterestTest(unittest.TestCase):
    def setUp(self):
        self.items = [item(1, (100, 0, 0), cs=0x10), item(2, (2500, 0, 0), cs=0x20), item(3, (9000, 0, 0), cs=0x30)]

    def test_near_every_frame_mid_every_nth_far_never(self):
        aoi = scene_cut.Aoi(near=1000, far=4000, mid_every=4)
        sent = []
        for g in range(8):
            s = scene_cut.decode(frame(g, items=self.items))
            sent.append([it.node for it in aoi.select(s, client=0, g=g).items])
        self.assertTrue(all(1 in x for x in sent))
        self.assertEqual(sum(2 in x for x in sent), 2)
        self.assertFalse(any(3 in x for x in sent))

    def test_the_view_side_always_goes(self):
        s = scene_cut.decode(frame(0, items=self.items))
        out = scene_cut.Aoi(near=10, far=20).select(s, client=0, g=1)
        self.assertEqual(out.rest, s.rest)
        self.assertEqual(len(out.monsters), 2)   # every monster's position goes: the client places the far ones itself

    def test_a_palette_goes_with_its_item(self):
        items = [item(1, (100, 0, 0), pal=0x77), item(3, (9000, 0, 0), pal=0x88)]
        s = scene_cut.decode(frame(0, items=items, pal=[0x77, 0x88]))
        out = scene_cut.Aoi(near=1000, far=4000).select(s, client=0, g=0)
        self.assertEqual([p.blk for p in out.palettes], [0x77])


class QuantizeTest(unittest.TestCase):
    def test_positions_and_rotations_stay_within_the_steps(self):
        s = scene_cut.decode(frame(0, items=[item(1, (1234.567, -89.1, 40.25), yaw=0.7)]))
        q = scene_cut.quantize(s)
        back = scene_cut.dequantize_item(scene_cut.encode_item_q(s.items[0]))
        for a, b in zip(back.pos, s.items[0].pos):
            self.assertLessEqual(abs(a - b), scene_cut.POS_STEP / 2 + 1e-6)
        self.assertLess(scene_cut.angle_between(back.rot, s.items[0].rot), math.radians(0.2))
        self.assertLess(len(scene_cut.encode_raw(q)), len(scene_cut.encode_raw(s)))

    def test_far_positions_clamp_instead_of_wrapping(self):
        s = scene_cut.decode(frame(0, items=[item(1, (1e9, 0, 0))]))
        back = scene_cut.dequantize_item(scene_cut.encode_item_q(s.items[0]))
        self.assertGreater(back.pos[0], 0)


class GameStateTest(unittest.TestCase):
    def test_one_transform_per_moving_object_and_monster_state(self):
        items = [item(1, (0, 0, 0), cs=0x10), item(2, (5, 0, 0), cs=0x10), item(3, (0, 50, 0), cs=0), item(4, (9, 9, 9), cs=0x30)]
        prev = scene_cut.decode(frame(0, items=items))
        moved = [item(1, (1, 0, 0), cs=0x10), item(2, (6, 0, 0), cs=0x10), item(3, (0, 50, 0), cs=0), item(4, (9, 9, 9), cs=0x30)]
        cur = scene_cut.decode(frame(1, items=moved))
        msg = scene_cut.game_state(prev, cur)
        self.assertEqual(msg.objects, 1)     # cs 0x10 moved; the stage item and the still cs 0x30 are not sent
        self.assertEqual(msg.monsters, 2)
        self.assertGreater(len(msg.data), 0)

    def test_new_particles_are_events(self):
        a = scene_cut.decode(frame(0, systems=[particles(0x900, [(1, 1, 1)])]))
        b = scene_cut.decode(frame(1, systems=[particles(0x900, [(1, 1, 1), (2, 2, 2), (3, 3, 3)])]))
        self.assertEqual(scene_cut.game_state(a, b).spawned, 2)


class StreamTest(unittest.TestCase):
    def test_every_other_frame_halves_the_messages(self):
        frames = [frame(g, items=[item(1, (g, 0, 0), cs=0x10)]) for g in range(10)]
        full = scene_cut.stream_bytes(frames, scene_cut.Plan(), every=1)
        half = scene_cut.stream_bytes(frames, scene_cut.Plan(), every=2)
        self.assertEqual(full['messages'], 10 * 2)   # two clients (two monsters)
        self.assertEqual(half['messages'], 5 * 2)

    def test_the_steps_in_order_and_what_each_must_cut(self):
        rnd = random.Random(3)
        frames = []
        for g in range(20):
            near = [item(i, (i * 10 + g, 0, 0), cs=0x100 + i) for i in range(10)]
            far = [item(50 + i, (20000 + rnd.uniform(0, 3000), rnd.uniform(0, 3000), 0), cs=0x200 + i, yaw=rnd.uniform(0, 6)) for i in range(60)]
            frames.append(frame(g, items=near + far, mons=((0, 0, 0), (50, 0, 0))))
        rows = scene_cut.steps(frames)
        self.assertEqual([r['step'] for r in rows], ['baseline', 'area of interest', 'quantized', 'game state'])
        size = {r['step']: r['bytes_per_client_frame'] for r in rows}
        self.assertLess(size['area of interest'], size['baseline'] / 3)   # the busy far objects are not sent
        s0, s1 = scene_cut.decode(frames[0]), scene_cut.decode(frames[1])
        aoi = scene_cut.Aoi()
        state = scene_cut.Plan(aoi, True, True).message(s0, s1, 0, 1)
        scene = scene_cut.Plan(aoi, True).message(s0, s1, 0, 1)
        self.assertLess(len(state), len(scene) / 3)   # one transform per moved object, against every drawn node


if __name__ == '__main__':
    unittest.main()
