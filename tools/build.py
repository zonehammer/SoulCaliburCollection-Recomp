#!/usr/bin/env python3
"""One-command build of the SoulCalibur Collection Recomp: SoulCalibur IV, SoulCalibur V or both.

    python tools/build.py --iso "D:/SoulCalibur IV.iso" --iso "D:/SoulCalibur V.iso"   # first time, both
    python tools/build.py --iso "D:/SoulCalibur V.iso"                                 # or only one of them
    python tools/build.py                                                              # later rebuilds

The games don't need each other. Every game whose disc is extracted is built; --games sc4 builds
only that one. Adding the other game later: run it again with --iso.

On Linux (Steam Deck, Bazzite, ...) it builds the Windows game, to run with
Proton: the recompiler is built for Linux (with clang, or $CC / $CXX), the
game is cross-compiled with llvm-mingw (--llvm-mingw, $LLVM_MINGW or on PATH).
tools/setup_linux.py downloads everything and runs this.

Everything it prints is also saved in build.log.

Steps (each skipped when already done):
  1. check the toolchain (Clang, CMake, Ninja, Git)
  2. fetch the submodules (XenonRecomp; Xenia's GPU code for the renderer)
  3. extract the discs into game/sc4/extracted and game/sc5/extracted
  4. configure CMake
  5. recompile each default.xex into generated/ppc_sc4, ppc_sc5 (again whenever config/ changes)
  6. build SC4Recomp.exe, SC5Recomp.exe and SCCLauncher.exe in build/runtime

Windows without Visual Studio: install Python and Git, then
    pip install cmake ninja
and unzip llvm-mingw (https://github.com/mstorsjo/llvm-mingw/releases, the
"ucrt-x86_64" zip), adding its bin folder to PATH. --toolchain clang-cl uses
Visual Studio's Clang instead (run from a VS developer prompt).
"""
import argparse
import os
import shutil
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(REPO, "build")
GAMES = {"sc4": "SoulCalibur IV", "sc5": "SoulCalibur V"}
PATCH = os.path.join(REPO, "patches", "xenonrecomp-scc.patch")


def step(msg):
    print(f"\n==> {msg}", flush=True)


def run(cmd, **kw):
    print("   $ " + " ".join(f'"{c}"' if " " in c else c for c in cmd), flush=True)
    r = subprocess.run(cmd, cwd=kw.pop("cwd", REPO), **kw)
    if r.returncode != 0:
        sys.exit(f"\nFAILED (exit code {r.returncode}): {' '.join(cmd)}")


def find_llvm_mingw():
    """Locate an unzipped llvm-mingw when clang++ isn't on PATH (Windows)."""
    import glob
    roots = [os.path.join(os.path.dirname(REPO), "tools", "Clang"),    # Setup's download
             os.environ.get("SystemDrive", "C:") + "\\", os.path.expanduser("~"),
             os.path.join(os.path.expanduser("~"), "Downloads"), os.path.join(os.path.expanduser("~"), "Desktop"),
             os.path.dirname(REPO), REPO]
    roots += [f"{d}:\\" for d in "CDEFGH"]
    for root in roots:
        for pattern in ("llvm-mingw*/bin/clang++.exe", "llvm-mingw*/llvm-mingw*/bin/clang++.exe"):
            hits = sorted(glob.glob(os.path.join(root, pattern)))
            if hits:
                return os.path.dirname(hits[-1])
    return None


def is_msvc_clang(cxx):
    """Is this the official LLVM Clang, which borrows Visual Studio's libraries?"""
    r = subprocess.run([cxx, "-dumpmachine"], capture_output=True, text=True)
    return "msvc" in r.stdout


def download_llvm_mingw(dest):
    """The latest llvm-mingw, unpacked into dest. Returns its bin folder."""
    import json
    import re
    import urllib.request
    import zipfile
    api = "https://api.github.com/repos/mstorsjo/llvm-mingw/releases/latest"
    tmp = dest + ".part"
    archive = dest + ".zip"
    headers = {"User-Agent": "build.py"}
    if os.environ.get("GH_TOKEN"):   # GitHub's own builds: its computers share the limit for nameless requests
        headers["Authorization"] = "Bearer " + os.environ["GH_TOKEN"]
    try:
        with urllib.request.urlopen(urllib.request.Request(api, headers=headers), timeout=60) as r:
            assets = json.load(r)["assets"]
        url = next(a["browser_download_url"] for a in assets
                   if re.fullmatch(r"llvm-mingw-[0-9]+-ucrt-x86_64\.zip", a["name"]))
        print(f"   downloading {url}", flush=True)
        with urllib.request.urlopen(url, timeout=60) as r, open(archive, "wb") as f:
            shutil.copyfileobj(r, f, 1 << 20)
        print("   unpacking", flush=True)
        shutil.rmtree(tmp, ignore_errors=True)
        with zipfile.ZipFile(archive) as z:
            z.extractall(tmp)
        shutil.rmtree(dest, ignore_errors=True)
        os.rename(tmp, dest)
    except Exception as e:
        shutil.rmtree(tmp, ignore_errors=True)
        sys.exit(f"\nCouldn't download llvm-mingw ({e}).\nCheck the internet connection and try again.")
    finally:
        if os.path.exists(archive):
            os.remove(archive)
    return find_llvm_mingw()


def replace_msvc_clang():
    """Put llvm-mingw first on PATH when the Clang there is the official LLVM.

    That one borrows Visual Studio's libraries: without them it can't link, and with them
    Xenia's code doesn't build under clang++ (renderdoc_app.h: "Unknown platform")."""
    if not is_msvc_clang("clang++"):
        return
    print(f"   {shutil.which('clang++')} is the official LLVM, which can't build this: using llvm-mingw instead", flush=True)
    found = find_llvm_mingw()
    tools = os.path.join(os.path.dirname(REPO), "tools")    # Setup's downloads
    if not found:
        os.makedirs(tools, exist_ok=True)
        found = download_llvm_mingw(os.path.join(tools, "Clang"))
    if not found:
        sys.exit("\nUnzip llvm-mingw (https://github.com/mstorsjo/llvm-mingw/releases, *-ucrt-x86_64.zip) to C:\\\n"
                 "and run this again.")
    print(f"   llvm-mingw: {found}")
    os.environ["PATH"] = found + os.pathsep + os.environ["PATH"]
    # CMake remembers the compiler of an earlier (failed) try: start over if it was another one.
    cache = os.path.join(BUILD, "CMakeCache.txt")
    if os.path.exists(cache):
        with open(cache, encoding="utf-8", errors="replace") as f:
            same = found.replace("\\", "/").lower() + "/" in f.read().lower()
        if not same:
            os.remove(cache)
            shutil.rmtree(os.path.join(BUILD, "CMakeFiles"), ignore_errors=True)


def need(tool, hint):
    if not shutil.which(tool):
        sys.exit(f"\n'{tool}' was not found on PATH.\n{hint}")


def game_xex(game):
    return os.path.join(REPO, "game", game, "extracted", "default.xex")


def generated(game, *more):
    return os.path.join(REPO, "generated", "ppc_" + game, *more)


def check_discs(args):
    """A wrong disc is said before anything is downloaded."""
    if args.iso:
        step("Your disc images")
        for source in args.iso:
            if not os.path.exists(source):
                sys.exit(f"\n{source} doesn't exist. Check the path (in quotes if it has spaces).")
        run([sys.executable, os.path.join(REPO, "tools", "prepare_game.py"), "--check"] + args.iso)


def prepare_games(args):
    """Extract the discs given with --iso. Returns the games to build."""
    step("Game files")
    for source in args.iso or []:
        run([sys.executable, os.path.join(REPO, "tools", "prepare_game.py"), source])
    have = [g for g in GAMES if os.path.exists(game_xex(g))]
    if not have:
        sys.exit("\nNo game found. Pass your disc image once (or both, with --iso twice):\n"
                 '    python tools/build.py --iso "path/to/disc.iso"')
    games = [g for g in args.games.split(",") if g] if args.games else have
    for g in games:
        if g not in GAMES:
            sys.exit(f"\n--games {g}: choose from {', '.join(GAMES)}")
        if g not in have:
            sys.exit(f"\n{GAMES[g]} isn't extracted yet. Pass its disc image with --iso.")
    for g in GAMES:
        print(f"   {GAMES[g]}: " + ("building it" if g in games else "there, not asked for" if g in have else "not installed"))
    return games


def recompile(games, build, jobs, configure):
    """default.xex -> C++ for each game whose config, disc or recompiler patch changed."""
    changed = False
    for g in games:
        step(f"Recompiling {GAMES[g]}")
        stamp, fp = generated(g, ".config-stamp"), config_fingerprint(g)
        current = open(stamp).read().strip() if os.path.exists(stamp) else None
        if current == fp and os.path.exists(generated(g, "ppc_func_mapping.cpp")):
            print(f"   generated/ppc_{g} is up to date with config/")
            continue
        run(["cmake", "--build", build, "--target", "recompile_" + g] + jobs)
        with open(stamp, "w") as f:
            f.write(fp)
        changed = True
    if changed:
        run(configure)  # pick up the generated sources


def config_fingerprint(game):
    h = 0
    files = [os.path.join(REPO, "config", game.upper() + end) for end in ("_config.toml", "_switch_tables.toml")]
    for f in files + [PATCH]:
        with open(f, "rb") as fp:
            for b in fp.read():
                h = (h * 131 + b) & 0xFFFFFFFFFFFF
    return f"{h:012x}"


def with_log():
    """Run this script again with its output shown here and saved in build.log. Returns the exit code."""
    env = dict(os.environ, SCC_BUILD_LOGGED="1", PYTHONUNBUFFERED="1")
    # A disc or folder name with letters the PC's code page lacks stopped the script when it was printed.
    env.setdefault("PYTHONIOENCODING", ":backslashreplace")
    # On a drive without owners (exFAT) or in a folder made by another account, Git refuses to work
    # ("dubious ownership"). For this build only.
    if "GIT_CONFIG_COUNT" not in env:
        env.update(GIT_CONFIG_COUNT="1", GIT_CONFIG_KEY_0="safe.directory", GIT_CONFIG_VALUE_0="*")
    p = subprocess.Popen([sys.executable, os.path.abspath(__file__)] + sys.argv[1:], env=env,
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    with open(os.path.join(REPO, "build.log"), "wb") as log:
        try:
            while True:
                chunk = p.stdout.read1(65536)
                if not chunk:
                    break
                log.write(chunk)
                log.flush()
                sys.stdout.buffer.write(chunk)
                sys.stdout.buffer.flush()
        except KeyboardInterrupt:
            p.terminate()
    return p.wait()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--iso", action="append", help="a SoulCalibur IV or V disc image, or the folder of an already extracted "
                                                   "disc (only needed the first time; give it twice for both games)")
    ap.add_argument("--games", help="which to build: sc4, sc5 or sc4,sc5 (default: every game that is extracted)")
    ap.add_argument("--toolchain", choices=["auto", "mingw", "clang-cl"], default="auto",
                    help="auto: clang/clang++ (llvm-mingw on Windows); clang-cl: Visual Studio's Clang")
    ap.add_argument("--jobs", type=int, default=0, help="parallel compile jobs (default: all cores)")
    ap.add_argument("--recompile-only", action="store_true",
                    help="stop once the recompiled code is written in generated (to check the recompiler's output before the long build)")
    ap.add_argument("--debug", action="store_true", help="RelWithDebInfo build (debug symbols)")
    ap.add_argument("--llvm-mingw", help="(Linux) llvm-mingw folder, for the Windows build that runs under Proton")
    ap.add_argument("--host-xenonrecomp", help="(Linux) a XenonRecomp already built for this machine")
    args = ap.parse_args()
    if os.name != "nt":
        return main_linux(args)

    step("Checking tools")
    need("git", "Install Git: https://git-scm.com")
    need("cmake", "Install CMake: pip install cmake")
    need("ninja", "Install Ninja: pip install ninja")
    if args.toolchain == "clang-cl":
        cc = cxx = "clang-cl"
        need("clang-cl", "Run this from an 'x64 Native Tools Command Prompt for VS 2022' with the Clang component installed.")
    else:
        cc, cxx = "clang", "clang++"
        if not shutil.which("clang++") and os.name == "nt":
            found = find_llvm_mingw()
            if found:
                print(f"   clang++ not on PATH; using llvm-mingw found at {found}")
                os.environ["PATH"] = found + os.pathsep + os.environ["PATH"]
        need("clang++", "Install a Clang toolchain. On Windows without Visual Studio: unzip llvm-mingw\n"
                        "(https://github.com/mstorsjo/llvm-mingw/releases, *-ucrt-x86_64.zip) to C:\\ (e.g. C:\\llvm-mingw)\n"
                        "and build.py will find it, or add its bin folder (the one containing clang++.exe) to PATH.")
        replace_msvc_clang()
    subprocess.run([cxx, "--version"])

    check_discs(args)
    step("Submodules (XenonRecomp, Xenia's GPU code and its libraries)")
    have = os.path.exists(os.path.join(REPO, "thirdparty", "XenonRecomp", "thirdparty", "simde", "x86", "sse.h")) and \
        os.path.exists(os.path.join(REPO, "thirdparty", "xenia", "third_party", "SPIRV-Tools", "include")) and \
        os.path.exists(os.path.join(REPO, "thirdparty", "xenia", "third_party", "FFmpeg", "libavcodec", "avcodec.h")) and \
        os.path.exists(os.path.join(REPO, "thirdparty", "xenia", "third_party", "SDL2", "include", "SDL.h")) and \
        os.path.exists(os.path.join(REPO, "thirdparty", "SDL2", ".fr-tag")) and \
        "release-2.30.11" in open(os.path.join(REPO, "thirdparty", "SDL2", ".fr-tag")).read()
    if not have:
        run([sys.executable, os.path.join(REPO, "tools", "fetch_deps.py")])
    else:
        print("   present")

    games = prepare_games(args)

    build_type = "RelWithDebInfo" if args.debug else "Release"
    configure = ["cmake", "-S", REPO, "-B", BUILD, "-G", "Ninja", f"-DCMAKE_BUILD_TYPE={build_type}", "-DSCC_GAMES=" + ";".join(games),
                 f"-DCMAKE_C_COMPILER={cc}", f"-DCMAKE_CXX_COMPILER={cxx}"]
    jobs = ["-j", str(args.jobs)] if args.jobs else []

    step("Configuring")
    run(configure)

    recompile(games, BUILD, jobs, configure)

    if args.recompile_only:
        print("\nDone: the recompiled code is written in generated. Nothing else was built (--recompile-only).")
        return

    step("Building (the first build compiles ~250 MB of generated C++ and takes a while)")
    run(["cmake", "--build", BUILD] + jobs)

    out = os.path.join(BUILD, "runtime")
    print("\nDone: " + os.path.join(out, "SCCLauncher.exe"))
    for g in games:
        print(f"   {GAMES[g]}: {os.path.join(out, g.upper() + 'Recomp.exe')}")


def find_llvm_mingw_linux(arg):
    """llvm-mingw for cross-compiling: the argument, $LLVM_MINGW, PATH, or tools/ next to the repository."""
    import glob
    cands = [arg, os.environ.get("LLVM_MINGW")]
    on_path = shutil.which("x86_64-w64-mingw32-clang++")
    if on_path:
        cands.append(os.path.dirname(os.path.dirname(os.path.realpath(on_path))))
    for root in (os.path.join(os.path.dirname(REPO), "tools"), os.path.join(REPO, "tools"), os.path.expanduser("~")):
        cands += sorted(glob.glob(os.path.join(root, "llvm-mingw*")), reverse=True)
        cands += sorted(glob.glob(os.path.join(root, "*", "llvm-mingw*")), reverse=True)
    for c in cands:
        if c and os.path.exists(os.path.join(c, "bin", "x86_64-w64-mingw32-clang++")):
            return os.path.abspath(c)
    return None


def default_jobs():
    """All cores, but no more than one job per 2 GB of memory (the generated files are big)."""
    cores = os.cpu_count() or 4
    try:
        with open("/proc/meminfo") as f:
            kb = int(next(l for l in f if l.startswith("MemTotal")).split()[1])
        return max(1, min(cores, kb // (2 * 1024 * 1024)))
    except Exception:
        return cores


def main_linux(args):
    step("Checking tools")
    need("git", "Install Git with your package manager.")
    need("cmake", "Install CMake (pip install --user cmake, or tools/setup_linux.py downloads it).")
    need("ninja", "Install Ninja (pip install --user ninja, or tools/setup_linux.py downloads it).")
    mingw = find_llvm_mingw_linux(args.llvm_mingw)
    if not mingw:
        sys.exit("\nllvm-mingw not found. Download the Linux build (llvm-mingw-<date>-ucrt-ubuntu-*-x86_64.tar.xz from\n"
                 "https://github.com/mstorsjo/llvm-mingw/releases) and unpack it in your home folder (found there by\n"
                 "itself) or pass --llvm-mingw <folder>; docs/linux.md has the command. Or run tools/setup_linux.py,\n"
                 "which does all of this.")
    print(f"   llvm-mingw: {mingw}")
    host_cc = os.environ.get("CC") or "clang"
    host_cxx = os.environ.get("CXX") or "clang++"
    host_recomp = args.host_xenonrecomp or os.environ.get("SCC_HOST_XENONRECOMP")
    if not host_recomp:
        need(host_cxx.split()[0], "Building the recompiler needs a C++ compiler for this machine: install clang\n"
                                  "(or set CC / CXX), or let tools/setup_linux.py set one up.")
    jobs_n = args.jobs or default_jobs()
    jobs = ["-j", str(jobs_n)]
    print(f"   {jobs_n} parallel jobs")

    check_discs(args)
    step("Submodules (XenonRecomp, Xenia's GPU code and its libraries)")
    have = os.path.exists(os.path.join(REPO, "thirdparty", "XenonRecomp", "thirdparty", "simde", "x86", "sse.h")) and \
        os.path.exists(os.path.join(REPO, "thirdparty", "xenia", "third_party", "SDL2", "include", "SDL.h")) and \
        os.path.exists(os.path.join(REPO, "thirdparty", "SDL2", ".fr-tag")) and \
        "release-2.30.11" in open(os.path.join(REPO, "thirdparty", "SDL2", ".fr-tag")).read()
    if not have:
        run([sys.executable, os.path.join(REPO, "tools", "fetch_deps.py")])
    else:
        print("   present")

    games = prepare_games(args)

    if not host_recomp:
        step("Building the recompiler for this machine")
        host_build = os.path.join(BUILD, "host")
        configure = (["cmake", "-S", REPO, "-B", host_build, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
                      f"-DCMAKE_C_COMPILER={host_cc}", f"-DCMAKE_CXX_COMPILER={host_cxx}", "-DSCC_HOST_TOOLS_ONLY=ON"]
                     + [f"-DCMAKE_{k}={os.environ[k]}" for k in ("AR", "RANLIB") if os.environ.get(k)])
        build = ["cmake", "--build", host_build, "--target", "XenonRecomp"]
        run(configure)
        print("   $ " + " ".join(build + jobs), flush=True)
        if subprocess.run(build + jobs, cwd=REPO).returncode != 0:
            # Once more from a clean folder (a precompiled header left by an
            # earlier attempt or another compiler breaks the build), one file
            # at a time so any error is the last thing printed.
            print("\n   Building the recompiler again from scratch, one file at a time:\n", flush=True)
            shutil.rmtree(host_build, ignore_errors=True)
            run(configure)
            run(build + ["-j", "1"])
        host_recomp = os.path.join(host_build, "thirdparty", "XenonRecomp", "XenonRecomp", "XenonRecomp")

    build_type = "RelWithDebInfo" if args.debug else "Release"
    win_build = os.path.join(BUILD, "windows")
    configure = ["cmake", "-S", REPO, "-B", win_build, "-G", "Ninja", f"-DCMAKE_BUILD_TYPE={build_type}", "-DSCC_GAMES=" + ";".join(games),
                 f"-DCMAKE_TOOLCHAIN_FILE={os.path.join(REPO, 'cmake', 'mingw-cross.cmake')}",
                 f"-DLLVM_MINGW={mingw}", f"-DSCC_HOST_XENONRECOMP={os.path.abspath(host_recomp)}"]
    step("Configuring the Windows build")
    run(configure)

    recompile(games, win_build, jobs, configure)

    if args.recompile_only:
        print("\nDone: the recompiled code is written in generated. Nothing else was built (--recompile-only).")
        return

    step("Building (the first build compiles ~250 MB of generated C++ and takes a while)")
    run(["cmake", "--build", win_build, "--target"] + [g.upper() + "Recomp" for g in games] + ["SCCLauncher"] + jobs)

    out = os.path.join(win_build, "runtime")
    print(f"\nDone: {os.path.join(out, 'SCCLauncher.exe')}\n"
          "Add SCCLauncher.exe to Steam (Games > Add a Non-Steam Game), then in its Properties > Compatibility\n"
          "tick \"Force the use of a specific Steam Play compatibility tool\" and pick Proton.")


if __name__ == "__main__":
    if os.environ.get("SCC_BUILD_LOGGED"):
        main()
    else:
        sys.exit(with_log())
