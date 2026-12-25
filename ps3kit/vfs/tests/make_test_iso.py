#!/usr/bin/env python3
"""A small ISO 9660 image for test_iso_vfs: a PS3-like tree, optional Joliet
names, and one file stored as two extents (the multi-extent form a file over
4 GiB uses), so the reader's paths are all exercised without a real disc.

    make_test_iso.py out.iso [--no-joliet]

The tree (contents are deterministic, see content()):
    PS3_DISC.SFB
    PS3_GAME/PARAM.SFO
    PS3_GAME/USRDIR/EBOOT.BIN
    PS3_GAME/USRDIR/data/Level01.psarc     (two extents, Joliet: mixed case)
    PS3_GAME/USRDIR/data/empty.bin         (0 bytes)
    PS3_GAME/USRDIR/movies/                 (empty directory)
"""
import struct
import sys

SECTOR = 2048


def content(name, size):
    seed = sum(name.encode()) & 0xFF
    return bytes((seed + i * 7 + (i >> 11)) & 0xFF for i in range(size))


TREE = {
    "PS3_DISC.SFB": 1000,
    "PS3_GAME": {
        "PARAM.SFO": 1500,
        "USRDIR": {
            "EBOOT.BIN": 5000,
            "data": {"Level01.psarc": 3 * SECTOR + 123, "empty.bin": 0},
            "movies": {},
        },
    },
}
SPLIT = "Level01.psarc"           # stored as two extents


def both16(v):
    return struct.pack("<H", v) + struct.pack(">H", v)


def both32(v):
    return struct.pack("<I", v) + struct.pack(">I", v)


def dir_record(ident, lba, size, flags):
    rec = bytearray(33 + len(ident))
    rec[0] = len(rec) + (len(rec) & 1)
    rec[2:10] = both32(lba)
    rec[10:18] = both32(size)
    rec[18:25] = bytes([126, 1, 1, 0, 0, 0, 0])
    rec[25] = flags
    rec[28:32] = both16(1)
    rec[32] = len(ident)
    rec[33:] = ident
    if len(rec) & 1:
        rec += b"\0"
    return bytes(rec)


def iso_name(name, is_dir, joliet):
    if joliet:
        return name.encode("utf-16-be")
    n = name.upper()
    return n.encode() if is_dir else (n + ";1").encode()


def build(joliet):
    out = bytearray(SECTOR * 32)            # system area + descriptors, grown below
    next_lba = [32]
    files = []                               # (path, size, lba)

    def alloc(nbytes):
        lba = next_lba[0]
        next_lba[0] += max(1, (nbytes + SECTOR - 1) // SECTOR)
        return lba

    def place(path, size):
        lba = alloc(size)
        files.append((path, size, lba))
        return lba

    # File data first, then directories (each a single sector).
    def assign(node, path):
        info = {}
        for name, v in node.items():
            p = path + "/" + name
            if isinstance(v, dict):
                info[name] = ("dir", assign(v, p))
            else:
                info[name] = ("file", v, place(p, v))
        return info

    layout = assign(TREE, "")

    def write_dirs(info, parent_lba, joliet_names):
        lba = alloc(SECTOR)
        children = {}
        for name, v in info.items():
            if v[0] == "dir":
                children[name] = write_dirs(v[1], lba, joliet_names)
        recs = [dir_record(b"\0", lba, SECTOR, 2), dir_record(b"\1", parent_lba or lba, SECTOR, 2)]
        for name in sorted(info):
            v = info[name]
            if v[0] == "dir":
                recs.append(dir_record(iso_name(name, True, joliet_names), children[name], SECTOR, 2))
            elif name == SPLIT:
                first = 2 * SECTOR
                recs.append(dir_record(iso_name(name, False, joliet_names), v[2], first, 0x80))
                recs.append(dir_record(iso_name(name, False, joliet_names), v[2] + 2, v[1] - first, 0))
            else:
                recs.append(dir_record(iso_name(name, False, joliet_names), v[2], v[1], 0))
        blob = b"".join(recs)
        assert len(blob) <= SECTOR
        dirs.append((lba, blob))
        return lba

    dirs = []
    root = write_dirs(layout, 0, False)
    jroot = write_dirs(layout, 0, True) if joliet else None

    total = next_lba[0]
    img = bytearray(total * SECTOR)

    def vd(kind, root_lba, esc=b""):
        d = bytearray(SECTOR)
        d[0] = kind
        d[1:6] = b"CD001"
        d[6] = 1
        d[8:40] = b" " * 32
        d[40:72] = b"TESTDISC".ljust(32)
        d[80:88] = both32(total)
        d[88:88 + len(esc)] = esc
        d[120:124] = both16(1)
        d[124:128] = both16(1)
        d[128:132] = both16(SECTOR)
        d[156:190] = dir_record(b"\0", root_lba, SECTOR, 2)
        d[881] = 1
        return d

    sec = 16
    img[sec * SECTOR:(sec + 1) * SECTOR] = vd(1, root); sec += 1
    if joliet:
        img[sec * SECTOR:(sec + 1) * SECTOR] = vd(2, jroot, b"%/E"); sec += 1
    term = bytearray(SECTOR); term[0] = 255; term[1:6] = b"CD001"; term[6] = 1
    img[sec * SECTOR:(sec + 1) * SECTOR] = term
    for path, size, lba in files:
        name = path.rsplit("/", 1)[1]
        img[lba * SECTOR:lba * SECTOR + size] = content(name, size)
    for lba, blob in dirs:
        img[lba * SECTOR:lba * SECTOR + len(blob)] = blob
    return bytes(img)


if __name__ == "__main__":
    out = sys.argv[1]
    with open(out, "wb") as f:
        f.write(build("--no-joliet" not in sys.argv))
