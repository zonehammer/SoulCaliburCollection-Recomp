# Building on Linux (Bazzite, Steam Deck, other distros)

The games are Windows programs that run with Proton. **SCCSetup.exe can't build them under Proton or Wine**: it
needs Windows' own tools (`tar.exe` to unpack what it downloads, then Windows builds of Git, CMake, Clang and
Python), which Wine doesn't have. On Linux, `tools/build.py` builds the same programs instead: it builds the
recompiler for Linux and cross-compiles the games for Windows with llvm-mingw. Nothing from Windows is needed.

These steps use a [distrobox](https://distrobox.it), so nothing is installed on the system itself (Bazzite and
SteamOS 3.5+ come with it). The box shares your home folder, so the build ends up where Steam can see it.

## 1. A box with the build tools

Ubuntu 24.04, the system the project's Linux build check uses:

```bash
distrobox create --name scc-build --image docker.io/library/ubuntu:24.04
```

```bash
distrobox enter scc-build
```

```bash
sudo apt update && sudo apt install -y git python3 cmake ninja-build clang xz-utils curl
```

Or Fedora, the base of Bazzite (create and enter it the same way, with `--image docker.io/library/fedora:latest`):

```bash
sudo dnf install -y git python3 cmake ninja-build clang xz tar curl
```

Everything from here on is typed inside the box.

## 2. llvm-mingw, the compiler for the Windows programs

```bash
curl -L https://github.com/mstorsjo/llvm-mingw/releases/download/20261215/llvm-mingw-20261215-ucrt-ubuntu-22.04-x86_64.tar.xz | tar -xJ -C ~
```

`tools/build.py` finds an `llvm-mingw*` folder in your home folder by itself (or pass `--llvm-mingw <folder>`).
The "ubuntu" build runs on Fedora too. 20261215 is the release these steps were checked with; a newer
`llvm-mingw-<date>-ucrt-ubuntu-*-x86_64.tar.xz` from
[its releases](https://github.com/mstorsjo/llvm-mingw/releases) should work as well.

## 3. The source, and the build

```bash
cd ~ && git clone https://github.com/zonehammer/SoulCaliburCollection-Recomp.git
```

```bash
cd ~/SoulCaliburCollection-Recomp && python3 tools/fetch_deps.py
```

Then one `--iso` for each game you have (the order doesn't matter):

```bash
python3 tools/build.py --iso ~/Games/SoulCaliburIV.iso --iso ~/Games/SoulCaliburV.iso
```

- An already extracted disc folder works in place of an ISO. Discs on an SD card or another drive work too:
  `/run/media` and `/mnt` are shared with the box.
- It extracts the discs into `game/sc4` and `game/sc5`, recompiles each `default.xex` and builds everything. The
  first build takes 10-30 minutes a game. It runs one compile job per 2 GB of memory (`--jobs N` to choose).
- Free space, besides the disc images: about 10 GB for IV, 13 GB for V, 18 GB for both.
- Everything it prints is also saved in `build.log`; include it if you report a build problem.

The programs are in `build/windows/runtime`: `SCCLauncher.exe`, `SC4Recomp.exe` and `SC5Recomp.exe`.

### A Games on Demand (GOD) copy instead of a disc image

Turn it back into a disc image first. Joining its `Data0000`, `Data0001`, ... files isn't enough (they have hash
tables between the disc's sectors); `tools/god2iso.py` leaves them out. Give it the GOD's folder (the one named after
the title ID, 4E4D07E0 for IV and 4E4D083D for V) or its header file:

```bash
python3 tools/god2iso.py ~/Games/4E4D07E0 ~/Games/SoulCaliburIV.iso
```

Then build with `--iso ~/Games/SoulCaliburIV.iso`. It needs as much free space as the game (7-8 GB). `build.py`
says if the copy is another version of the game than the supported discs (Status, in the README).

## 4. Steam

Outside the box, in Steam:

1. **Games > Add a Non-Steam Game to My Library > Browse**. Set the file type to **All Files** (Steam shows only
   Linux programs otherwise) and pick `~/SoulCaliburCollection-Recomp/build/windows/runtime/SCCLauncher.exe`.
2. Its **Properties > Compatibility**: tick "Force the use of a specific Steam Play compatibility tool" and pick
   Proton (the newest, or Proton Experimental).
3. Start it from Steam; Game Mode works too. The launcher has a Play button for each game.

Leave the programs where they are: the games find their files by looking for `game/sc4` and `game/sc5` in the folders
above them.

## Updating, and adding the other game

The launcher's **Updates** and add-a-game buttons can't build under Proton (they say so, with these commands).
In the box:

```bash
distrobox enter scc-build
```

```bash
cd ~/SoulCaliburCollection-Recomp && git pull && python3 tools/fetch_deps.py && python3 tools/build.py
```

To add the other game, give its disc: `python3 tools/build.py --iso ~/Games/SoulCaliburV.iso`. Close the games
before building, as the build replaces their programs.

## Good to know

- **Saves and settings** are in the source folder, not in Proton's prefix: saves in `game/sc4/hdd` and
  `game/sc5/hdd`, settings in `build/windows/runtime/scc.ini`. An update keeps them.
- **The launcher's .zip buttons** (backing up saves to a .zip, importing one, and the bug report's zip) use
  PowerShell, which Wine doesn't have. Copy the `hdd` folders instead, and attach `sc4.log` / `sc5.log` (next to the
  programs) to a bug report yourself. Importing saves from a folder works.
- **Without a distrobox**: `python3 tools/setup_linux.py --iso <disc>` runs on the system itself (no root). It
  downloads CMake, Ninja, llvm-mingw and a C++ compiler into `~/scc-recomp/tools` and builds the latest release in
  `~/scc-recomp/scc-recomp`.
