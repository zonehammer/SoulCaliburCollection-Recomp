#!/usr/bin/env python3
"""Makes a ready-to-run SoulCalibur Collection Recompiled folder (no Python, CMake or compiler needed to play).

    python tools/package.py                       # dist/scc-recomp-<version>, without the discs' files
    python tools/package.py --with-game           # also copies them (about 4.3 GB for IV, 7 GB for V)
    python tools/package.py --with-saves --zip    # also copies saves/achievements/shader cache, and zips it

Every game that is built goes in. Layout of the folder:
    scc-recomp-<version>/
      SCCLauncher.exe                 settings and a Play button for each game (start here)
      SC4Recomp.exe, SC5Recomp.exe    the games
      README.txt, THIRD-PARTY-NOTICES.txt
      game/sc4, game/sc5              extracted (the disc's files) and hdd (saves, achievements, shaders)

The programs contain code translated from your copies of the games, so the package is for your
own machines: don't share it publicly, and never commit it (dist/ is git-ignored).
"""
import argparse
import os
import shutil
import sys
import zipfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

NOTICES = [
    ("Xenia (GPU and audio emulation, BSD licence)", "thirdparty/xenia/LICENSE"),
    ("XenonRecomp (MIT licence)", "thirdparty/XenonRecomp/LICENSE.md"),
    ("SDL2 (controllers, zlib licence)", "thirdparty/xenia/third_party/SDL2/LICENSE.txt"),
    ("Dear ImGui (overlay, MIT licence)", "thirdparty/xenia/third_party/imgui/LICENSE.txt"),
    ("FFmpeg (XMA audio decoding, LGPL 2.1)", "thirdparty/xenia/third_party/FFmpeg/COPYING.LGPLv2.1"),
]

SMAA_NOTICE = """SMAA (anti-aliasing shader and lookup textures, MIT licence)
Copyright (C) 2013 Jorge Jimenez, Jose I. Echevarria, Belen Masia, Fernando Navarro,
Diego Gutierrez. Permission is hereby granted, free of charge, to any person obtaining
a copy of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights to use,
copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the
Software. THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND.
"""

NIS_NOTICE = """NVIDIA Image Scaling SDK v1.0.3 (scaling shader, MIT licence)
Copyright (c) 2022 NVIDIA CORPORATION. All rights reserved.
Permission is hereby granted, free of charge, to any person obtaining a copy of this
software and associated documentation files (the "Software"), to deal in the Software
without restriction, including without limitation the rights to use, copy, modify,
merge, publish, distribute, sublicense, and/or sell copies of the Software, and to
permit persons to whom the Software is furnished to do so, subject to the following
conditions: The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software. THE SOFTWARE IS PROVIDED "AS IS",
WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED.
"""

README = """SoulCalibur Collection Recompiled
=================================

SoulCalibur IV and V recompiled to run natively on Windows 10/11 (64-bit).

Each game needs the files of your own disc in its folder, so that this file exists:
    game\\sc4\\extracted\\default.xex    (SoulCalibur IV)
    game\\sc5\\extracted\\default.xex    (SoulCalibur V)
Either works without the other. Then start SCCLauncher.exe.

Needs a DirectX 12 graphics card (Vulkan 1.1 is the fallback) and an up-to-date driver.

F1 (Back + Start on a controller)   settings, key bindings, achievements, quit
F11                                 fullscreen
F12                                 screenshot

Settings are in scc.ini, next to the launcher. game\\sc4\\hdd and game\\sc5\\hdd hold each game's
saves, achievements and shader cache. If graphics look wrong after a driver update, delete the
folder shaders there. sc4.log and sc5.log record what happened; Report a bug in the launcher
gathers them.

This package contains code translated from your copies of the games: it is for your own use.
Don't share it publicly.
"""

GAMES = {"sc4": "SoulCalibur IV", "sc5": "SoulCalibur V"}
RUNTIME = os.path.join(REPO, "build", "runtime")


def copy_tree(src, dst):
    count = 0
    for root, _, files in os.walk(src):
        rel = os.path.relpath(root, src)
        os.makedirs(os.path.join(dst, rel), exist_ok=True)
        for name in files:
            shutil.copy2(os.path.join(root, name), os.path.join(dst, rel, name))
            count += 1
            if count % 500 == 0:
                print(f"   {count} files...", flush=True)
    return count


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    with open(os.path.join(REPO, "VERSION")) as v:
        version = v.read().strip()
    ap.add_argument("--out", default=os.path.join(REPO, "dist", "scc-recomp-" + version), help="output folder")
    ap.add_argument("--with-game", action="store_true", help="copy the discs' extracted files into the package")
    ap.add_argument("--with-saves", action="store_true",
                    help="copy each game's hdd (saves, achievements, shader cache) into the package")
    ap.add_argument("--zip", action="store_true", help="also make <out>.zip")
    args = ap.parse_args()

    games = [g for g in GAMES if os.path.exists(os.path.join(RUNTIME, g.upper() + "Recomp.exe"))]
    if not games:
        sys.exit("No game is built - run python tools/build.py first.")
    out = os.path.abspath(args.out)
    print(f"== Packaging {', '.join(GAMES[g] for g in games)}\n   into {out}")
    os.makedirs(out, exist_ok=True)
    for name in ["SCCLauncher.exe"] + [g.upper() + "Recomp.exe" for g in games]:
        shutil.copy2(os.path.join(RUNTIME, name), os.path.join(out, name))
    for g in games:
        for part, wanted in (("extracted", args.with_game), ("hdd", args.with_saves)):
            src, dst = os.path.join(REPO, "game", g, part), os.path.join(out, "game", g, part)
            os.makedirs(dst, exist_ok=True)
            if wanted and os.path.isdir(src):
                print(f"== Copying {GAMES[g]}, {part}")
                print(f"   {copy_tree(src, dst)} files")

    with open(os.path.join(out, "README.txt"), "w", newline="\r\n") as f:
        f.write(README)
    with open(os.path.join(out, "THIRD-PARTY-NOTICES.txt"), "w", newline="\r\n", encoding="utf-8") as f:
        f.write("The games' programs include the following libraries.\n\n")
        for title, path in NOTICES:
            full = os.path.join(REPO, path)
            f.write("=" * 78 + "\n" + title + "\n" + "=" * 78 + "\n")
            if os.path.exists(full):
                with open(full, encoding="utf-8", errors="replace") as lic:
                    f.write(lic.read().strip() + "\n\n")
            else:
                f.write(f"(see {path} in the source tree)\n\n")
        f.write("=" * 78 + "\n" + NIS_NOTICE)
        f.write("=" * 78 + "\n" + SMAA_NOTICE)
        f.write("\nFFmpeg is used under the LGPL 2.1; its source is in the Xenia submodule\n"
                "(thirdparty/xenia/third_party/FFmpeg) of the source tree.\n")

    ini = os.path.join(RUNTIME, "scc.ini")
    if os.path.exists(ini) and not os.path.exists(os.path.join(out, "scc.ini")):
        shutil.copy2(ini, os.path.join(out, "scc.ini"))   # your current settings as the starting point

    if args.zip:
        zip_path = out.rstrip("\\/") + ".zip"
        print(f"== Zipping to {zip_path}")
        with zipfile.ZipFile(zip_path, "w", zipfile.ZIP_DEFLATED, allowZip64=True) as z:
            for root, _, files in os.walk(out):
                for name in files:
                    full = os.path.join(root, name)
                    rel = os.path.relpath(full, os.path.dirname(out))
                    z.write(full, rel)
        print(f"   {os.path.getsize(zip_path) / (1 << 20):.0f} MB")

    print("\n== Done: " + out + "\n   Start SCCLauncher.exe there.")
    for g in games:
        if not os.path.exists(os.path.join(out, "game", g, "extracted", "default.xex")):
            print(f"   {GAMES[g]} still needs its extracted disc in game\\{g}\\extracted (or run again with --with-game).")


if __name__ == "__main__":
    sys.exit(main())
