#!/usr/bin/env python3
# ABOUTME: Models cuts to a server-to-client scene stream on WOTM_SCENEBYTES records, step on step: area of interest per client,
# ABOUTME: quantized transforms, game-state messages instead of the render scene, and a lower send rate; prints bytes and Mbit/s per client.
"""Cuts to the scene stream, measured on a recorded fight.

    python3 tools/scene_cut.py <file> [--hz 30] [--skip 60] [--frames 600] [--near 1500] [--far 5000] [--mid-every 4]

Every monster in the record is a client. Each step adds to the one before; every message is compressed with zstd (zlib when this
Python has no zstd) using that client's previous message as dictionary, which is what the baseline (scene_bytes.py's zstd_prev) does.

  baseline          the snapshot record as it is
  area of interest  per client: draw items, sprites and particle systems within --near of the client's monster every frame, within
                    --far every --mid-every frames, none past it; palettes go with their items; HUD, camera, lights, shadows and every
                    monster's position always go
  quantized         transforms as position (3 x 24 bits, 1/16 unit), rotation (smallest-three quaternion, 32 bits) and scale (none
                    when 1, else 3 halves): draw items, palettes, sprites, particles and monsters; the other fields as they are
  game state        modeled, not the game's own format: per client, one quantized transform per object (_cs) that moved since the
                    last message, every monster's transform plus a 4-byte animation key and 4 bytes of state, and spawn events for new
                    particles and debris; the client would run animation, particles and the HUD itself
Then the game-state step again at every second frame (half rate).
One client view: nested split-screen and chase views in the record are left out (each is another client).
Needs the record taken with WOTM_SCENEBYTES_ALL=1 for honest area of interest (otherwise the record is already culled by view 0).
"""
import argparse
import math
import statistics
import struct
import sys
from dataclasses import dataclass, field
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import scene_bytes  # noqa: E402

ITEM_TAGS = (1, 2, 3, 4, 5, 6)
POS_STEP = 1.0 / 16
_POS_MAX = (1 << 23) - 1


@dataclass
class Item:
    node: int
    m: tuple            # 16 floats, rows: three basis vectors then the translation
    tail: bytes         # the fields after the matrix, as recorded
    cs: int
    pal: int
    pos: tuple = ()
    rot: tuple = None   # quaternion (w, x, y, z) or None when the matrix is not a rotation and scale
    scale: tuple = ()
    tag: int = 1        # the section it came from (1 the scene, 2 the sky, 3 to 6 the HUD lists)


@dataclass
class Palette:
    blk: int
    mats: list          # 32 tuples of 16 floats


@dataclass
class SpriteRec:
    pos: tuple
    raw: bytes
    key: int


@dataclass
class System:
    base: int
    type: int
    n: int
    key: float
    pos: list           # n tuples of 4 floats (x, y, z, size)
    ages: bytes


@dataclass
class Monster:
    slot: int
    m: int
    cs: int
    pos: tuple


@dataclass
class Scene:
    g: int
    order: list                                   # section tags in record order
    items: list = field(default_factory=list)     # Item, in record order
    palettes: list = field(default_factory=list)
    sprites: list = field(default_factory=list)
    systems: list = field(default_factory=list)
    monsters: list = field(default_factory=list)
    rest: dict = field(default_factory=dict)      # tag -> Section for everything else
    counts: dict = field(default_factory=dict)    # item tag -> count
    quantized: bool = False


# ---- matrices and quaternions

def decompose(m):
    rows = [m[0:3], m[4:7], m[8:11]]
    s = [math.sqrt(sum(v * v for v in r)) for r in rows]
    if min(s) < 1e-6:
        return None, s
    R = [[r[j] / s[i] for j in range(3)] for i, r in enumerate(rows)]
    for i in range(3):
        j = (i + 1) % 3
        if abs(sum(R[i][k] * R[j][k] for k in range(3))) > 0.02:
            return None, s
    det = (R[0][0] * (R[1][1] * R[2][2] - R[1][2] * R[2][1]) - R[0][1] * (R[1][0] * R[2][2] - R[1][2] * R[2][0])
           + R[0][2] * (R[1][0] * R[2][1] - R[1][1] * R[2][0]))
    if det < 0:
        s[2] = -s[2]
        R[2] = [-v for v in R[2]]
    tr = R[0][0] + R[1][1] + R[2][2]
    if tr > 0:
        t = math.sqrt(tr + 1) * 2
        q = (0.25 * t, (R[1][2] - R[2][1]) / t, (R[2][0] - R[0][2]) / t, (R[0][1] - R[1][0]) / t)
    elif R[0][0] > R[1][1] and R[0][0] > R[2][2]:
        t = math.sqrt(1 + R[0][0] - R[1][1] - R[2][2]) * 2
        q = ((R[1][2] - R[2][1]) / t, 0.25 * t, (R[1][0] + R[0][1]) / t, (R[2][0] + R[0][2]) / t)
    elif R[1][1] > R[2][2]:
        t = math.sqrt(1 + R[1][1] - R[0][0] - R[2][2]) * 2
        q = ((R[2][0] - R[0][2]) / t, (R[1][0] + R[0][1]) / t, 0.25 * t, (R[2][1] + R[1][2]) / t)
    else:
        t = math.sqrt(1 + R[2][2] - R[0][0] - R[1][1]) * 2
        q = ((R[0][1] - R[1][0]) / t, (R[2][0] + R[0][2]) / t, (R[2][1] + R[1][2]) / t, 0.25 * t)
    n = math.sqrt(sum(v * v for v in q))
    return tuple(v / n for v in q), s


def angle_between(a, b):
    d = abs(sum(x * y for x, y in zip(a, b)))
    return 2 * math.acos(min(1.0, d))


def pack_quat(q):
    """Smallest three: 2 bits for the largest component's index, 10 bits for each of the other three in [-1/sqrt2, 1/sqrt2]."""
    i = max(range(4), key=lambda k: abs(q[k]))
    if q[i] < 0:
        q = tuple(-v for v in q)
    out, shift = i, 2
    lim = 1 / math.sqrt(2)
    for k in range(4):
        if k == i:
            continue
        v = round((max(-lim, min(lim, q[k])) + lim) / (2 * lim) * 1023)
        out |= v << shift
        shift += 10
    return struct.pack('<I', out)


def unpack_quat(b):
    v = struct.unpack('<I', b)[0]
    i = v & 3
    lim = 1 / math.sqrt(2)
    comps, shift = [], 2
    for _ in range(3):
        comps.append(((v >> shift) & 1023) / 1023 * 2 * lim - lim)
        shift += 10
    big = math.sqrt(max(0.0, 1 - sum(c * c for c in comps)))
    q = comps[:i] + [big] + comps[i:]
    return tuple(q)


def pack_pos(p):
    out = b''
    for v in p:
        k = max(-_POS_MAX, min(_POS_MAX, round(v / POS_STEP))) if math.isfinite(v) else 0
        out += (k & 0xFFFFFF).to_bytes(3, 'little')
    return out


def unpack_pos(b):
    out = []
    for k in range(3):
        v = int.from_bytes(b[3 * k:3 * k + 3], 'little')
        if v & 0x800000:
            v -= 1 << 24
        out.append(v * POS_STEP)
    return tuple(out)


def pack_transform(m):
    """position 9 bytes, rotation 4, a scale byte (0: unit scale, 1: three halves follow, 2: raw matrix follows)"""
    rot, s = decompose(m)
    if rot is None:
        return pack_pos(m[12:15]) + b'\x00\x00\x00\x00\x02' + struct.pack('<12f', *m[0:3], *m[4:7], *m[8:11], *m[3:4], *m[7:8], *m[11:12])
    if all(abs(abs(v) - 1) < 1e-3 for v in s):
        return pack_pos(m[12:15]) + pack_quat(rot) + b'\x00'
    return pack_pos(m[12:15]) + pack_quat(rot) + b'\x01' + struct.pack('<3e', *s)


# ---- record sections

_ITEM_FIXED = struct.Struct('<I16f')
_ITEM_TAIL = 55    # blend .. ownLight


def _items(body, count, tag):
    out, p = [], 0
    for _ in range(count):
        node, *m = _ITEM_FIXED.unpack_from(body, p)
        q = p + _ITEM_FIXED.size
        cs, = struct.unpack_from('<I', body, q + 42)
        pal, = struct.unpack_from('<I', body, q + 50)
        own = body[q + 54]
        q += _ITEM_TAIL + (48 if own else 0)
        pt = body[q]
        q += 1 + 28 * min(pt, 3)
        it = Item(node, tuple(m), body[p + _ITEM_FIXED.size:q], cs, pal, pos=tuple(m[12:15]), tag=tag)
        out.append(it)
        p = q
    return out


def decode(frame):
    # one client view: the nested split-screen views (20 to 22) and the chase view (30) are other clients' and are left out
    s = Scene(frame.g, [t for t in frame.sections if t < 20])
    for tag, sec in frame.sections.items():
        if tag >= 20:
            continue
        b = sec.body
        if tag in ITEM_TAGS:
            s.counts[tag] = sec.count
            s.items += _items(b, sec.count, tag)
        elif tag == 7:
            for k in range(sec.count):
                at = k * 2052
                mats = [struct.unpack_from('<16f', b, at + 4 + 64 * j) for j in range(32)]
                s.palettes.append(Palette(struct.unpack_from('<I', b, at)[0], mats))
        elif tag == 8:
            for k in range(sec.count):
                raw = b[75 * k:75 * k + 75]
                s.sprites.append(SpriteRec(struct.unpack_from('<3f', raw)[0:3], raw, struct.unpack_from('<I', raw, 71)[0]))
        elif tag == 9:
            p = 0
            for _ in range(sec.count):
                base, typ, n, key = struct.unpack_from('<IIif', b, p)
                p += 16
                n = max(n, 0)
                # positions and ages were written only when readable: take them when the bytes are there
                rest = len(b) - p
                pos = [struct.unpack_from('<4f', b, p + 16 * k) for k in range(n)] if rest >= 18 * n else []
                if pos:
                    p += 16 * n
                ages = b[p:p + 2 * n] if pos else b''
                p += len(ages)
                s.systems.append(System(base, typ, n, key, pos, ages))
        elif tag == 17:
            for k in range(sec.count):
                slot, m, cs, x, y, z = struct.unpack_from('<III3f', b, 24 * k)
                s.monsters.append(Monster(slot, m, cs, (x, y, z)))
        else:
            s.rest[tag] = sec
    for it in s.items:
        it.rot, it.scale = decompose(it.m)
    return s


def encode_item(it, quant):
    if quant:
        return struct.pack('<I', it.node) + pack_transform(it.m) + it.tail
    return struct.pack('<I16f', it.node, *it.m) + it.tail


def encode_item_q(it):
    return encode_item(it, True)


def dequantize_item(b):
    node, = struct.unpack_from('<I', b)
    pos = unpack_pos(b[4:13])
    rot = unpack_quat(b[13:17])
    return Item(node, (), b'', 0, 0, pos=pos, rot=rot)


def _half(v):
    return max(-65000.0, min(65000.0, v)) if math.isfinite(v) else 0.0


def _sec(tag, count, body):
    return struct.pack('<BII', tag, count, len(body)) + body


def encode_raw(s):
    """The scene as a record body (section headers and bodies, no record header). Quantized scenes use the quantized encoders."""
    q = s.quantized
    out = []
    for tag in s.order:
        if tag in ITEM_TAGS:
            its = [it for it in s.items if it.tag == tag]
            out.append(_sec(tag, len(its), b''.join(encode_item(it, q) for it in its)))
        elif tag == 7:
            body = b''
            for p in s.palettes:
                body += struct.pack('<I', p.blk)
                body += b''.join(pack_transform(m) if q else struct.pack('<16f', *m) for m in p.mats)
            out.append(_sec(7, len(s.palettes), body))
        elif tag == 8:
            body = b''
            for sp in s.sprites:   # quantized: position, then size, rotation and RGBA as halves, then texId .. key as they are
                body += pack_pos(sp.pos) + struct.pack('<6e', *(_half(v) for v in struct.unpack_from('<6f', sp.raw, 12))) + sp.raw[36:] if q else sp.raw
            out.append(_sec(8, len(s.sprites), body))
        elif tag == 9:
            body = b''
            for sy in s.systems:
                body += struct.pack('<IIif', sy.base, sy.type, sy.n, sy.key)
                if q:
                    body += b''.join(pack_pos(p[:3]) + struct.pack('<e', _half(p[3])) for p in sy.pos)
                else:
                    body += b''.join(struct.pack('<4f', *p) for p in sy.pos)
                body += sy.ages
            out.append(_sec(9, len(s.systems), body))
        elif tag == 17:
            body = b''.join((struct.pack('<III', m.slot, m.m, m.cs) + (pack_pos(m.pos) if q else struct.pack('<3f', *m.pos))) for m in s.monsters)
            out.append(_sec(17, len(s.monsters), body))
        elif tag in s.rest:
            sec = s.rest[tag]
            out.append(_sec(tag, sec.count, sec.body))
    return b''.join(out)


def quantize(s):
    return Scene(s.g, s.order, s.items, s.palettes, s.sprites, s.systems, s.monsters, s.rest, s.counts, quantized=True)


# ---- area of interest

def _dist(a, b):
    return math.sqrt(sum((x - y) ** 2 for x, y in zip(a, b)))


@dataclass
class Aoi:
    near: float = 1500.0
    far: float = 5000.0
    mid_every: int = 4

    def keep(self, pos, center, g, key):
        if not pos or not all(math.isfinite(v) for v in pos):
            return True
        d = _dist(pos, center)
        if d <= self.near:
            return True
        if d <= self.far:
            return (g + key) % self.mid_every == 0
        return False

    def select(self, s, client, g):
        center = s.monsters[client].pos if client < len(s.monsters) else (0.0, 0.0, 0.0)
        items = [it for it in s.items if it.tag != 1 or self.keep(it.pos, center, g, it.node)]
        blks = {it.pal for it in items if it.pal}
        out = Scene(s.g, s.order, items, [p for p in s.palettes if p.blk in blks],
                    [sp for sp in s.sprites if self.keep(sp.pos, center, g, sp.key)],
                    [sy for sy in s.systems if self.keep(sy.pos[0][:3] if sy.pos else (), center, g, sy.base)],
                    s.monsters, s.rest, s.counts, s.quantized)
        return out


# ---- game-state messages

@dataclass
class GameStateMsg:
    data: bytes
    objects: int
    monsters: int
    spawned: int


def game_state(prev, cur, aoi=None, client=0, g=0):
    """What a client needs if it runs animation, particles and the HUD itself (modeled; see the module doc)."""
    mon_cs = {m.cs for m in cur.monsters}
    center = cur.monsters[client].pos if client < len(cur.monsters) else (0.0, 0.0, 0.0)
    before = {}
    if prev:
        for it in prev.items:
            if it.tag == 1:
                before[(it.cs, it.node)] = it.m
    objs = {}
    for it in cur.items:
        if it.tag != 1 or not it.cs or it.cs in mon_cs:
            continue
        o = objs.setdefault(it.cs, [it, False])
        if before.get((it.cs, it.node)) != it.m:
            o[1] = True
    data = b''
    sent = 0
    for cs, (it, moved) in objs.items():
        if moved and (aoi is None or aoi.keep(it.pos, center, g, cs)):
            data += struct.pack('<I', cs & 0xFFFFFF) + pack_transform(it.m)
            sent += 1
    for m in cur.monsters:
        root = next((it for it in cur.items if it.tag == 1 and it.cs == m.cs), None)
        tr = pack_transform(root.m) if root else pack_pos(m.pos) + b'\x00' * 5
        data += struct.pack('<B', m.slot) + tr + struct.pack('<HH', 0, cur.g & 0xFFFF) + b'\x00' * 4
    old_n = {sy.base: sy.n for sy in prev.systems} if prev else {}
    spawned = 0
    for sy in cur.systems:
        new = max(0, sy.n - old_n.get(sy.base, 0))
        if new and sy.pos and (aoi is None or aoi.keep(sy.pos[0][:3], center, g, sy.base)):
            for p in sy.pos[-new:]:
                data += struct.pack('<H', sy.base & 0xFFFF) + pack_pos(p[:3]) + b'\x00\x00'
            spawned += new
    old_keys = {sp.key for sp in prev.sprites} if prev else set()
    for sp in cur.sprites:
        if sp.key not in old_keys and (aoi is None or aoi.keep(sp.pos, center, g, sp.key)):
            data += struct.pack('<I', sp.key) + pack_pos(sp.pos) + b'\x00\x00'
            spawned += 1
    if 15 in cur.rest:
        data += cur.rest[15].body
    return GameStateMsg(data, sent, len(cur.monsters), spawned)


# ---- streams

@dataclass
class Plan:
    aoi: Aoi = None
    quantize: bool = False
    gamestate: bool = False

    def message(self, prev, s, client, g):
        if self.gamestate:
            return game_state(prev, s, self.aoi, client, g).data
        out = self.aoi.select(s, client, g) if self.aoi else s
        return encode_raw(quantize(out) if self.quantize else out)


def stream_bytes(frames, plan, every=1, comp=None):
    """Per client: every `every`-th frame, the plan's message compressed with that client's previous message as dictionary."""
    comp = comp or _comp()
    scenes = [decode(f) if not isinstance(f, Scene) else f for f in frames]
    clients = max((len(s.monsters) for s in scenes), default=0)
    sizes, prev_msg, prev_scene = [], {}, {}
    for i, s in enumerate(scenes):
        if i % every:
            continue
        for c in range(min(clients, len(s.monsters))):
            msg = plan.message(prev_scene.get(c), s, c, s.g if s.g else i)
            d = prev_msg.get(c)
            sizes.append(len(comp(msg, d) if d else comp(msg)))
            prev_msg[c], prev_scene[c] = msg, s
    return {'messages': len(sizes), 'clients': clients,
            'bytes_per_client_frame': statistics.fmean(sizes) if sizes else 0.0,
            'p95': sorted(sizes)[int(0.95 * (len(sizes) - 1))] if sizes else 0}


def _comp():
    c = scene_bytes.compressors()
    return c.get('zstd') or c['zlib']


def steps(frames, aoi=None, comp=None):
    aoi = aoi or Aoi()
    scenes = [decode(f) if not isinstance(f, Scene) else f for f in frames]
    plans = [('baseline', Plan()), ('area of interest', Plan(aoi)), ('quantized', Plan(aoi, True)), ('game state', Plan(aoi, True, True))]
    rows = []
    for name, plan in plans:
        r = stream_bytes(scenes, plan, 1, comp)
        r['step'] = name
        rows.append(r)
    return rows


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('file')
    ap.add_argument('--hz', type=float, default=30)
    ap.add_argument('--skip', type=int, default=60)
    ap.add_argument('--frames', type=int, default=600, help='records to model after --skip (default 600; every client per record)')
    ap.add_argument('--near', type=float, default=1500)
    ap.add_argument('--far', type=float, default=5000)
    ap.add_argument('--mid-every', type=int, default=4)
    a = ap.parse_args(argv)
    frames = scene_bytes.parse(Path(a.file).read_bytes())[a.skip:a.skip + a.frames]
    if not frames:
        raise SystemExit(f'{a.file}: no records after --skip {a.skip}')
    scenes = [decode(f) for f in frames]
    aoi = Aoi(a.near, a.far, a.mid_every)
    rows = steps(scenes, aoi)
    half = stream_bytes(scenes, Plan(aoi, True, True), 2)
    half['step'] = 'game state, half rate'
    lines = [f'{a.file}: {len(scenes)} records, {rows[0]["clients"]} clients, area of interest near {a.near:g} far {a.far:g} '
             f'(1 in {a.mid_every}), rates at {a.hz:g} Hz',
             f'{"step":<24} {"B/msg":>8} {"p95":>8} {"Mbit/s per client":>18}']
    for r in rows + [half]:
        rate = a.hz / (2 if r is half else 1)
        lines.append(f'{r["step"]:<24} {r["bytes_per_client_frame"]:8.0f} {r["p95"]:8.0f} {r["bytes_per_client_frame"] * rate * 8 / 1e6:18.2f}')
    out = '\n'.join(lines)
    print(out)
    return out


if __name__ == '__main__':
    main(sys.argv[1:])
