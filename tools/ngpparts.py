#!/usr/bin/env python3
# ABOUTME: Helpers to copy parts between the game's monster files (.NGP image, its .PTR pointer lists, .TEX textures, .RTX palettes),
# ABOUTME: shared by tools/ngpgraft.py: a node's subtree, the .PTR lists, and appending another file's texture and palette packets.
"""Pieces of the game's monster files, for tools that copy parts from one monster's files into another's.

Formats in docs/FORMATOS.md. Only the standard library; reads files the caller gives (the user's disc), writes nothing.
"""
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import tex  # noqa: E402


def read_ptr(path):
    """A .PTR's three lists (offsets in the .NGP image): pointer words, texId halfwords, TEX0 doublewords."""
    with open(path, "rb") as f:
        raw = f.read()
    o, out = 0, []
    for _ in range(3):
        n = struct.unpack_from("<I", raw, o)[0]
        out.append(list(struct.unpack_from("<%dI" % n, raw, o + 4)))
        o += 4 + 4 * n
    return out


def kids_of(img, n):
    """A node's children, by the layouts dbsTraverse walks."""
    u32, u16, u8 = img.u32, img.u16, img.u8
    op = u32(n) & 63
    # (where the children start, how many): read only for the node's own type, a node near the image's end is short
    lay = {1: (0x20, lambda: u16(n + 8)), 3: (0x1C, lambda: u32(n + 8)), 4: (0x50, lambda: u32(n + 8)), 30: (0x2C, lambda: u32(n + 8)),
           6: (0xC, lambda: u8(n + 0xB)), 35: (0xC, lambda: u32(n + 4)), 25: (0x2C, lambda: u32(n + 0x28)), 17: (0xCC, lambda: u32(n + 4)),
           38: (0x60, lambda: u32(n + 4))}
    out = []
    if op in lay:
        off, count = lay[op]
        out = [u32(n + off + 4 * k) for k in range(min(count(), 4096))]
    elif op == 2:
        out = [u32(n + 0x28 + 16 * i) for i in range(min(u32(n + 4), 16))]
    elif op == 8:
        out = [u32(n + 4), u32(n + 8)]
    elif op == 23:
        out = [u32(n + 4)]
    elif op == 39:
        out = [u32(n + 0xC)]
    return [c & 0x0FFFFFFF for c in out if img.ok(c & 0x0FFFFFFF)]


def subtree(img, root):
    """Every node under `root` (itself first), each once, in depth-first order."""
    seen, order, st = set(), [], [root]
    while st:
        n = st.pop()
        if n in seen:
            continue
        seen.add(n)
        order.append(n)
        st.extend(reversed(kids_of(img, n)))
    return order


def pad16(b):
    b.extend(b"\0" * (-len(b) & 15))


def build_tex(dst_tex, src_tex, new_ids):
    """`dst_tex` (a .TEX path) with `src_tex`'s packets appended: `new_ids` is {texId in the source: texId in the result}, in order;
    each goes in the size bin of its block size."""
    jd, _ = tex.read_file(dst_tex)
    cd, _ = tex.read_file(src_tex)
    jp, cp = tex.parse(jd), tex.parse(cd)
    sizes = [list(s) for s in jp["sizes"]]
    out = bytearray(jd[:jp["packets"][-1].end])
    last = jp["packets"][-1]
    by_id = {p.texId: p for p in cp["packets"]}
    cblk = {i: s[1] for i, s in enumerate(cp["sizes"])}
    pkts = []
    for old in new_ids:
        p = by_id[old]
        blk = cblk[p.bin]
        b = next((i for i, s in enumerate(sizes) if s[1] == blk), None)
        if b is None:
            b = len(sizes)
            sizes.append([0, blk])
        sizes[b][0] += 1
        pk = bytearray(cd[p.off:p.end])
        struct.pack_into("<H", pk, 8, new_ids[old])
        bits = struct.unpack_from("<I", pk, 0xC)[0]
        bits = (bits & ~(31 << 27)) | (b << 27)
        struct.pack_into("<I", pk, 0xC, bits)
        pkts.append(pk)
    if 8 + 8 * len(sizes) > jp["headerQw"] * 16:
        raise ValueError(".TEX header has no room for %d size bins" % len(sizes))
    # link the last packet to the first new one, and each new one to the next; the last keeps size 0
    struct.pack_into("<I", out, last.off, ((last.end - last.off) >> 4) * 4)
    for i, pk in enumerate(pkts):
        struct.pack_into("<I", pk, 0, 0 if i == len(pkts) - 1 else (len(pk) >> 4) * 4)
        out += pk
    struct.pack_into("<I", out, 0, len(sizes))
    for i, (cnt, blk) in enumerate(sizes):
        struct.pack_into("<II", out, 8 + 8 * i, cnt, blk)
    return bytes(out)


def build_rtx(dst_rtx, src_rtx, cbps):
    """`dst_rtx` (a .RTX path) with the palettes of `src_rtx` at the CBPs `cbps` appended; returns (file bytes, {old CBP: new CBP})."""
    jd, _ = tex.read_file(dst_rtx)
    cd, _ = tex.read_file(src_rtx)
    jp, cp = tex.parse(jd), tex.parse(cd)
    last = jp["packets"][-1]
    out = bytearray(jd[:last.end])
    nxt = 0
    for p in jp["packets"]:
        nxt = max(nxt, p.tbp + max(1, (p.w * p.h * 4) // 256))
    pals = {p.tbp: p for p in cp["packets"] if p.is_palette()}
    remap, pk_list = {}, []
    for old in sorted(cbps):
        p = pals[old]
        pk = bytearray(cd[p.off:p.end])
        remap[old] = nxt
        struct.pack_into("<H", pk, 0xA, nxt)
        nxt += max(1, (p.w * p.h * 4) // 256)
        pk_list.append(pk)
    struct.pack_into("<I", out, last.off, ((last.end - last.off) >> 4) * 4)
    for i, pk in enumerate(pk_list):
        struct.pack_into("<I", pk, 0, 0 if i == len(pk_list) - 1 else (len(pk) >> 4) * 4)
        out += pk
    return bytes(out), remap


def iso_source(iso_path, work):
    """A source(rel) that copies a file out of the ISO into `work` (once) and returns its path; None when it is not there."""
    from iso9660 import Iso

    def source(rel):
        out = os.path.join(work, *rel.split("/"))
        if not os.path.exists(out):
            os.makedirs(os.path.dirname(out), exist_ok=True)
            iso = Iso(iso_path)
            try:
                iso.extract(rel, out)
            except (KeyError, OSError, ValueError):
                return None
            finally:
                iso.close()
        return out
    return source


def source_from_args(argv, work):
    """(source(rel), None) for a tool's --disc <dir> (an extracted disc) or --iso <path> (default: the ISO sh tools/setup_runtime.sh
    recorded in runtime/.wotm_iso), extracting into `work`; (None, why) when there is neither."""
    def arg(k):
        return argv[argv.index(k) + 1] if k in argv and argv.index(k) + 1 < len(argv) else None
    if arg("--disc"):
        disc = arg("--disc")
        return (lambda rel: os.path.join(disc, *rel.split("/"))), None
    iso = arg("--iso")
    recorded = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "runtime", ".wotm_iso")
    if not iso and os.path.exists(recorded):
        with open(recorded) as f:
            iso = f.read().strip()
    if not iso or not os.path.exists(iso):
        return None, "no ISO (pass --iso <path> or --disc <dir>; sh tools/setup_runtime.sh records yours)"
    return iso_source(iso, work), None
