#!/usr/bin/env python3
"""Extract your SoulCalibur IV or SoulCalibur V disc into game/sc4/extracted or game/sc5/extracted.

Usage:  python tools/prepare_game.py "path/to/disc.iso" [more discs ...]
        python tools/prepare_game.py "path/to/an already extracted disc folder"

Which game it is comes from the disc itself (the title ID in default.xex), so the order and the
file names don't matter. A folder is copied (it must contain default.xex, at the top or one or two
levels down). Resumable: re-running skips files that are already complete.
"""
import os, shutil, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import xdvdfs_extract as xd

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
# id, name, title ID, media ID and entry point of the disc the config is for, something its disc has
GAMES = {
    0x4E4D07E0: ("sc4", "SoulCalibur IV", 0x5C4BB2D4, 0x823C2108, "bgm.afs"),
    0x4E4D083D: ("sc5", "SoulCalibur V", 0x165FAD4F, 0x824BECE0, "demo.cpk"),
}


def out_folder(game):
    return os.path.join(REPO, "game", game, "extracted")


def identify(xex):
    """The game a default.xex belongs to: (id, name, wanted file). Stops for anything else."""
    if xex[:4] != b"XEX2":
        sys.exit("WRONG DISC: its default.xex is not an Xbox 360 program.")
    n, = struct.unpack_from(">I", xex, 20)
    hdr = {k: v for k, v in (struct.unpack_from(">II", xex, 24 + i * 8) for i in range(n))}
    media, = struct.unpack_from(">I", xex, hdr[0x40006])
    title, = struct.unpack_from(">I", xex, hdr[0x40006] + 12)
    entry = hdr[0x10100]
    if title not in GAMES:
        sys.exit(f"WRONG DISC: title ID {title:08X} is neither SoulCalibur IV (4E4D07E0) nor SoulCalibur V (4E4D083D).")
    game, name, want_media, want_entry, want = GAMES[title]
    if entry != want_entry:
        sys.exit(f"WRONG DISC: this is {name}, but another version of the disc (media ID {media:08X}, entry {entry:08X}).\n"
                 f"Only the one with media ID {want_media:08X} is supported so far.")
    if media != want_media:
        print(f"Note: {name} with media ID {media:08X} instead of {want_media:08X}; its program looks the same.")
    return game, name, want


def find_xex_folder(folder):
    """The folder holding default.xex: the one given, or one or two levels down."""
    for root, dirs, files in os.walk(folder):
        if root[len(folder):].count(os.sep) > 2:
            dirs[:] = []
            continue
        if any(f.lower() == "default.xex" for f in files):
            return root
    return None


def lower_xex(rel):
    return "default.xex" if rel.lower() == "default.xex" else rel   # looked up in lower case


def progress(done, total, name):
    print(f"\r  {done * 100 // max(total, 1):3d}%  {name[:60]:60}", end="", flush=True)


CHECK_ONLY = False   # --check: only say which game it is


def copy_folder(src):
    src = find_xex_folder(os.path.abspath(src))
    if not src:
        sys.exit("No default.xex in that folder (or one or two levels below it). Choose the folder of your "
                 "extracted disc: the one with default.xex")
    xex = next(f for f in os.listdir(src) if f.lower() == "default.xex")
    game, name, want = identify(open(os.path.join(src, xex), "rb").read(0x10000))
    if CHECK_ONLY:
        print(f"   {name}")
        return
    out = out_folder(game)
    if os.path.abspath(src) == os.path.abspath(out):
        print(f"   {name}: already in place")
        return
    files = []
    for root, _, names in os.walk(src):
        for n in names:
            full = os.path.join(root, n)
            files.append((os.path.relpath(full, src), os.path.getsize(full)))
    total = sum(n for _, n in files)
    print(f"{name}: copying {len(files)} files, {total / 1e9:.2f} GB, from {src}")
    done = 0
    for rel, n in sorted(files, key=lambda x: x[0].lower() == "default.xex"):   # default.xex last: with it there, all is there
        dst = os.path.join(out, lower_xex(rel))
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        if not (os.path.exists(dst) and os.path.getsize(dst) == n):
            tmp = dst + ".part"
            shutil.copyfile(os.path.join(src, rel), tmp)
            os.replace(tmp, dst)
        done += n
        progress(done, total, rel)
    print()
    if not os.path.exists(os.path.join(out, want)):
        print(f"WARNING: {want} is missing: the extracted disc may be incomplete.")
    print(f"OK: {name} copied to {out}")


def extract_iso(iso):
    f = open(iso, "rb")
    base = xd.find_partition(f)
    f.seek(base + 32 * xd.SECTOR + 20)
    root_sec, root_size = struct.unpack("<II", f.read(8))
    entries = []
    xd.walk(f, base, root_sec, root_size, "", entries)
    files = [e for e in entries if e[0] == "f"]
    xex = next((e for e in files if e[1].lower() == "default.xex"), None)
    if not xex:
        sys.exit("WRONG DISC: there's no default.xex on it.")
    f.seek(base + xex[2] * xd.SECTOR)
    game, name, _ = identify(f.read(min(xex[3], 0x10000)))
    if CHECK_ONLY:
        print(f"   {name}")
        return
    out = out_folder(game)
    total = sum(e[3] for e in files)
    print(f"{name}: {len(files)} files, {total / 1e9:.2f} GB")

    done = 0
    for t, p, s, n in sorted(entries, key=lambda e: (e is xex, e[2])):   # in disc order; default.xex last
        dst = os.path.join(out, lower_xex(p))
        if t == "d":
            os.makedirs(dst, exist_ok=True)
            continue
        os.makedirs(os.path.dirname(dst) or out, exist_ok=True)
        if not (os.path.exists(dst) and os.path.getsize(dst) == n):
            f.seek(base + s * xd.SECTOR)
            tmp = dst + ".part"
            with open(tmp, "wb") as o:
                left = n
                while left:
                    chunk = f.read(min(left, 8 << 20))
                    if not chunk:
                        sys.exit(f"short read: {p}")
                    o.write(chunk)
                    left -= len(chunk)
            os.replace(tmp, dst)
        done += n
        progress(done, total, p)
    print()

    bad = [p for t, p, s, n in files if os.path.getsize(os.path.join(out, lower_xex(p))) != n]
    if bad:
        sys.exit(f"{len(bad)} files have the wrong size, e.g. {bad[:3]}")
    print(f"OK: {name} extracted to {out}")


def main():
    global CHECK_ONLY
    sources = [a for a in sys.argv[1:] if a != "--check"]
    CHECK_ONLY = len(sources) < len(sys.argv) - 1
    if not sources:
        sys.exit(__doc__)
    for source in sources:
        if os.path.isdir(source):
            copy_folder(source)
        else:
            extract_iso(source)


if __name__ == "__main__":
    main()
