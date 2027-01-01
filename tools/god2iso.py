#!/usr/bin/env python3
"""Turn a Games on Demand (GOD) copy of an Xbox 360 game back into a disc image (XISO).

    python3 tools/god2iso.py <GOD> <out.iso>

<GOD> is the GOD's header file (named like 5C4BB2D4, in <title ID>/00007000/, next to its
5C4BB2D4.data folder), or a folder holding it: the title ID folder, 00007000 or the .data folder.
The image holds the disc's game partition, like any XISO: tools/build.py --iso takes it.

Joining Data0000, Data0001, ... isn't enough: the disc's sectors are stored with hash tables
between them (0x1000 bytes at the start of each file, and 0x1000 before every 0x198 sectors).
This leaves the tables out and puts each sector back where the disc had it, as Xenia reads a GOD
(thirdparty/xenia/src/xenia/vfs/devices/stfs_container_device.cc, BlockToOffsetSVOD). Python 3
only; nothing else is needed.
"""
import argparse
import os
import shutil
import struct
import sys

SECTOR = 0x800                      # a disc sector
HASH = 0x1000                       # a hash table
SECTORS_PER_TABLE = 0x198           # disc sectors after each level-0 table
TABLES_PER_FILE = 0xCB
FILE_SIZE = HASH + TABLES_PER_FILE * (HASH + SECTORS_PER_TABLE * SECTOR)   # a full DataNNNN: 0xA290000
MAGIC = b"MICROSOFT*XBOX*MEDIA"
DESCRIPTOR = 32 * SECTOR            # where an XISO keeps its volume descriptor


def fail(msg):
    sys.exit(f"god2iso: {msg}")


def find_header(path):
    """The GOD header file for a path given to us (the file itself, or a folder above or beside it)."""
    path = os.path.abspath(path)
    if os.path.isfile(path):
        return path
    if not os.path.isdir(path):
        fail(f"{path} doesn't exist.")
    if path.endswith(".data") and os.path.isfile(path[:-5]):
        return path[:-5]
    found = []
    for root, dirs, files in os.walk(path):
        if root[len(path):].count(os.sep) >= 3:
            dirs[:] = []
        found += [os.path.join(root, f) for f in files if os.path.isdir(os.path.join(root, f + ".data"))]
    if not found:
        fail(f"no GOD in {path}: looked for a file with a <same name>.data folder next to it.")
    if len(found) > 1:
        fail("more than one GOD here; give the header file of the one you want:\n  " + "\n  ".join(sorted(found)))
    return found[0]


def read_header(header):
    with open(header, "rb") as f:
        h = f.read(0x1000)
    if len(h) < 0x600 or h[:4] not in (b"LIVE", b"PIRS", b"CON "):
        fail(f"{header} isn't a GOD header (no LIVE / PIRS / CON at its start).")
    be32 = lambda at: struct.unpack_from(">I", h, at)[0]
    name = h[0x411:0x511].decode("utf-16-be", errors="replace").split("\0")[0].strip()
    return {
        "content_type": be32(0x344),
        "media_id": be32(0x354),
        "title_id": be32(0x360),
        "egdf": bool(h[0x391] & 0x40),               # SVOD features: enhanced GDF layout
        "start_block": h[0x395] | h[0x396] << 8 | h[0x397] << 16,
        "data_file_count": be32(0x39D),
        "volume_type": be32(0x3A9),                  # 1: SVOD, what a GOD is
        "name": name,
    }


def data_files(header):
    folder = header + ".data"
    names = sorted(n for n in os.listdir(folder) if n.lower().startswith("data") and n[4:].isdigit())
    if not names:
        fail(f"{folder} has no Data0000 file.")
    for i, n in enumerate(names):
        if int(n[4:]) != i:
            fail(f"{folder} is missing Data{i:04d}: the copy is incomplete.")
    return [os.path.join(folder, n) for n in names]


def read_at(path, at, size):
    with open(path, "rb") as f:
        f.seek(at)
        return f.read(size)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("god", help="the GOD's header file, or a folder holding it")
    ap.add_argument("out", help="the disc image to write (.iso)")
    ap.add_argument("--force", action="store_true", help="replace the image if it exists")
    args = ap.parse_args()

    header = find_header(args.god)
    info = read_header(header)
    files = data_files(header)
    print(f"GOD:      {header}")
    print(f"Game:     {info['name'] or '(no name)'}, title ID {info['title_id']:08X}, media ID {info['media_id']:08X}")
    if info["volume_type"] != 1:
        fail("this package isn't a GOD (its volume isn't SVOD): an STFS tool reads it, not this.")
    if info["content_type"] != 0x7000:
        print(f"Note:     content type {info['content_type']:08X}, not 00007000 (Games on Demand); trying anyway.")
    if info["data_file_count"] not in (0, len(files)):
        print(f"Note:     the header says {info['data_file_count']} data files, the folder has {len(files)}.")

    # Where the disc's sectors start, as Xenia finds out: with the enhanced GDF layout the volume
    # descriptor comes right after the first two hash tables and block numbers are shifted by 2,
    # otherwise the copy starts at the partition's first sector (descriptor 0x10000 further on).
    first = files[0]
    if info["egdf"]:
        if read_at(first, 0x2000, 20) != MAGIC:
            fail("the header says enhanced GDF layout, but Data0000 has no disc volume where that puts it.")
        base, magic_at = 2 * info["start_block"] - 2, 0
    elif read_at(first, 0x12000, 20) == MAGIC:
        base, magic_at = 2 * info["start_block"], DESCRIPTOR
    elif read_at(first, 0xD000, 20) == MAGIC:
        fail("this is a single-file SVOD package, not a GOD of a disc; it isn't supported.")
    else:
        fail("no disc volume found in Data0000: is this a Games on Demand copy of a disc?")
    if base < 0 or base * SECTOR + magic_at != DESCRIPTOR:
        fail(f"unexpected layout (start block {info['start_block']}, enhanced GDF {info['egdf']}): the volume "
             "descriptor wouldn't land where a disc has it. Please report this with the numbers.")

    sizes = [os.path.getsize(f) for f in files]
    for i, size in enumerate(sizes[:-1]):
        if size != FILE_SIZE:
            fail(f"Data{i:04d} is {size} bytes, not {FILE_SIZE}: the copy is incomplete or damaged.")
    tables = lambda size: -(-max(size - HASH, 0) // (HASH + SECTORS_PER_TABLE * SECTOR))
    total = sum(size - HASH - tables(size) * HASH for size in sizes)
    out = os.path.abspath(args.out)
    if os.path.exists(out) and not args.force:
        fail(f"{out} exists; pass --force to replace it.")
    need = base * SECTOR + total
    free = shutil.disk_usage(os.path.dirname(out) or ".").free
    if free < need:
        fail(f"{need / 2**30:.1f} GB is needed for the image, {free / 2**30:.1f} GB is free there.")

    print(f"Writing:  {out} ({need / 2**30:.2f} GB, from {len(files)} data files)")
    done, shown = 0, -1
    with open(out, "wb") as o:
        o.truncate(base * SECTOR)           # sectors the GOD left out (before the descriptor): zeros
        o.seek(base * SECTOR)
        for i, path in enumerate(files):
            with open(path, "rb") as d:
                d.seek(HASH)                # the level-1 hash table
                while True:
                    if len(d.read(HASH)) < HASH:   # a level-0 table, or the end
                        break
                    chunk = d.read(SECTORS_PER_TABLE * SECTOR)
                    if not chunk:
                        break
                    o.write(chunk)
                    done += len(chunk)
                    if done * 100 // max(total, 1) != shown:
                        shown = done * 100 // max(total, 1)
                        print(f"\r          {shown:3d}%", end="", flush=True)
                    if len(chunk) < SECTORS_PER_TABLE * SECTOR:
                        break
        print()

    # The image reads as a disc: its descriptor is in place and the root folder inside it.
    with open(out, "rb") as f:
        f.seek(DESCRIPTOR)
        desc = f.read(SECTOR)
    root, root_size = struct.unpack_from("<II", desc, 20)
    if desc[:20] != MAGIC or desc[0x7EC:0x800] != MAGIC or root * SECTOR + root_size > need:
        fail(f"{out} was written, but doesn't read as a disc image. Please report this.")
    print(f"Done:     {out}")
    print(f"Next:     python3 tools/build.py --iso \"{out}\"")


if __name__ == "__main__":
    main()
