<p align="center"><img src="docs/banner.png" alt="SoulCalibur Collection Recompiled, native PC port" width="100%"></p>

<h1 align="center">SoulCalibur Collection Recompiled</h1>

<p align="center">Native Windows ports of <b>SoulCalibur IV</b> and <b>SoulCalibur V</b> (Xbox 360) in one release, built from your own discs.<br>Install both, or just the one you have.</p>

<p align="center">
  <a href="https://github.com/zonehammer/SoulCaliburCollection-Recomp/releases/latest"><img src="https://img.shields.io/github/v/release/zonehammer/SoulCaliburCollection-Recomp?label=release&color=c8781e" alt="Latest release"></a>
  <a href="https://github.com/zonehammer/SoulCaliburCollection-Recomp/actions/workflows/windows.yml"><img src="https://img.shields.io/github/actions/workflow/status/zonehammer/SoulCaliburCollection-Recomp/windows.yml?branch=main&label=build" alt="Build status"></a>
  <img src="https://img.shields.io/badge/Windows-10%20%7C%2011-3c3c40" alt="Windows 10 and 11">
  <a href="LICENSE"><img src="https://img.shields.io/badge/licence-MIT-8a929c" alt="MIT licence"></a>
</p>

<p align="center">
  <a href="https://github.com/zonehammer/SoulCaliburCollection-Recomp/releases/latest"><b>Download</b></a> ·
  <a href="#screenshots">Screenshots</a> ·
  <a href="#features">Features</a> ·
  <a href="#installing-windows-1011-64-bit">Installing</a> ·
  <a href="https://github.com/zonehammer/SoulCaliburCollection-Recomp/issues">Report a problem</a>
</p>

> [!IMPORTANT]
> **This repository contains no game data.** You need your own copy of SoulCalibur IV, SoulCalibur V or
> both for Xbox 360. Setup extracts your discs and builds the games on your PC.

## Screenshots

The launcher:

| | |
|:---:|:---:|
| <img src="docs/screenshots/launcher-play.jpg" alt="Launcher, Play page with both games"> | <img src="docs/screenshots/launcher-general.jpg" alt="Launcher, General page"> |
| <img src="docs/screenshots/launcher-display.jpg" alt="Launcher, Display page"> | <img src="docs/screenshots/launcher-graphics.jpg" alt="Launcher, Graphics page"> |

The games, and the F1 menu over them:

| SoulCalibur IV | SoulCalibur V |
|:---:|:---:|
| <img src="docs/screenshots/sc4-fight.jpg" alt="A fight in SoulCalibur IV"> | <img src="docs/screenshots/sc5-fight.jpg" alt="A fight in SoulCalibur V"> |
| <img src="docs/screenshots/sc4-menu.jpg" alt="The F1 menu in SoulCalibur IV"> | <img src="docs/screenshots/sc5-menu.jpg" alt="The F1 menu in SoulCalibur V"> |

At 21:9:

<img src="docs/screenshots/ultrawide.jpg" alt="A fight at 21:9">

## Features

| | |
|---|---|
| **IV, V or both** | One Setup, one launcher, one set of settings. Each game works without the other and has its own saves and achievements. The second can be added later from the launcher |
| **Resolution** | 720p, 1440p or 4K, at the games' own 60 FPS |
| **Ultrawide** | Fights at 21:9 and 32:9 show more at the sides, nothing is stretched. Health bars and menus stay in the middle; menus and story scenes are 16:9 |
| **Two players** | A second controller plays player 2, or player 2 uses the keyboard |
| **Button pictures** | A B X Y, PlayStation or keyboard, drawn in the style of each game's own; they follow what you are using, or you pick. On IV's side select each player sees their own device |
| **Picture** | FXAA and SMAA, AMD FSR and CAS, NVIDIA NIS, 16x texture filtering, brightness, contrast, gamma, colour, the strength of the games' glow, and screen filters |
| **Controls** | Controllers with adjustable stick dead zones, vibration and a controller test; every key can be changed |
| **Cheats** | No damage, one-hit K.O. and a stopped clock, all off unless you turn them on |
| **Handheld preset** | One button: 720p with upscaling, V-Sync and shaders built before play |
| **Launcher and F1 menu** | Both work with a controller (Back + Start opens the F1 menu); the F1 menu is ember in IV and ice in V |
| **Saves** | Backed up when you start a game; import from Xenia or another PC |
| **Languages** | English, French, German, Italian, Spanish and Japanese (what the discs have) |

## Status

**Version 0.1.1.** It corrects the colours of SoulCalibur V's characters and makes Setup sturdier. Both games start, and fights play from the first round to the K.O., alone and with
two players. Please [report](https://github.com/zonehammer/SoulCaliburCollection-Recomp/issues) what you find.

Not tested yet: the story modes, Tower of Lost Souls, Legendary Souls and character creation from start to finish, every arena
in ultrawide, a real ultrawide monitor, DLC, handheld PCs and Linux. Online play isn't supported.

These discs are supported. Setup says so if yours is another version:

| | Title ID | Media ID |
|---|---|---|
| SoulCalibur IV (World: En, Ja, Fr, De, Es, It) | 4E4D07E0 | 5C4BB2D4 |
| SoulCalibur V (World) | 4E4D083D | 165FAD4F |

## Installing (Windows 10/11, 64-bit)

You need your own disc image of either game or both, or the folder of an already extracted disc. Free space, besides
the disc images: about 10 GB for IV, 13 GB for V, 18 GB for both.

1. Download **SCCSetup.exe** from the
   [latest release](https://github.com/zonehammer/SoulCaliburCollection-Recomp/releases/latest).
2. Run it, choose the disc image of each game you have (leave the other empty) and a folder to install to, and press
   **Install**. It downloads the build tools it needs (Git, CMake, Ninja, Clang, Python),
   gets this source code, extracts your discs and builds the games on your PC. The first build
   takes a while (10-30 minutes a game).
3. Start **SoulCalibur Collection Recompiled** from the desktop shortcut and pick a game. While playing, F1
   (or Back + Start on a controller) opens the settings.

On Linux (Bazzite, Steam Deck), Setup doesn't work under Proton: see [docs/linux.md](docs/linux.md).

### Adding the other game

Choose it in the launcher and pick its disc image. Or run Setup again with the same folder.

### Updating

**Help**, **Updates** in the launcher gets and builds new releases; your saves and settings stay.

## Building by hand

1. Install [Python 3](https://www.python.org/downloads/) (tick "Add python.exe to PATH"),
   [Git for Windows](https://git-scm.com), CMake and Ninja (`pip install cmake ninja`) and
   the latest **llvm-mingw** release (`llvm-mingw-<date>-ucrt-x86_64.zip` from
   [github.com/mstorsjo/llvm-mingw/releases](https://github.com/mstorsjo/llvm-mingw/releases)),
   unzipped with its `bin` folder on your `PATH`.
2. Build, with one `--iso` for each game you have:

   ```bat
   git clone https://github.com/zonehammer/SoulCaliburCollection-Recomp.git
   cd SoulCaliburCollection-Recomp
   python tools\build.py --iso "D:\path\to\SoulCalibur IV.iso" --iso "D:\path\to\SoulCalibur V.iso"
   ```

   This extracts the discs into `game\sc4` and `game\sc5`, recompiles each `default.xex` into
   `generated\ppc_sc4` and `generated\ppc_sc5` and builds everything. Later, `python tools\build.py` is enough.
3. Run `build\runtime\SCCLauncher.exe`, or a game directly: `SC4Recomp.exe`, `SC5Recomp.exe`. Problems: include
   `sc4.log` or `sc5.log` (next to them).

On Linux (Bazzite, Steam Deck, other distros), SCCSetup.exe can't build under Proton or Wine. Build in a terminal
instead (in a distrobox, or not), then play with Proton: [docs/linux.md](docs/linux.md).

## How it works

The games are made native by **static recompilation**: their PowerPC code is translated to C++ and compiled
for x64, then run on a small runtime that plays the part of the console.

1. `tools/prepare_game.py` sees which game a disc is and extracts it.
2. A patched XenonRecomp translates `default.xex` into C++, guided by `config/SC4_*.toml` and `config/SC5_*.toml`.
3. `runtime/` is built once for each game. It provides what the console did: guest memory, threads and
   synchronisation, files, input, achievements and the kernel/XAM functions.
4. The GPU commands the games submit run through Xenia's command processor and shader
   translator; the games' own sound mix is played with XAudio2.

## Credits

- [XenonRecomp](https://github.com/hedge-dev/XenonRecomp) (hedge-dev): the recompiler.
- [Xenia Canary](https://github.com/xenia-canary/xenia-canary): the resolve readback /
  downscale and the reference for host occlusion queries.
- [FNC Reborn](https://github.com/whompay/FNCReborn): fixes carried over from Fight Night
  (vector multiply-add rounding, EDRAM ranges).
- [Xenia](https://github.com/xenia-project/xenia): GPU and audio emulation, and the
  reference for the console's behaviour.
- [SDL2](https://www.libsdl.org/), [Dear ImGui](https://github.com/ocornut/imgui),
  [FFmpeg](https://ffmpeg.org/), [NVIDIA Image Scaling](https://github.com/NVIDIAGameWorks/NVIDIAImageScaling).

It is built on the runtime, launcher and tools of the earlier recomps:
[Spec Ops: The Line](https://github.com/zonehammer/SpecOpsTheLine-Recomp),
[Dead to Rights: Retribution](https://github.com/zonehammer/DeadToRightsR-Recomp),
[Afro Samurai](https://github.com/zonehammer/AfroSamurai-Recomp),
[Blades of Time](https://github.com/zonehammer/BladesOfTime-Recomp),
[Viking: Battle for Asgard](https://github.com/zonehammer/VickingsBFA-Recomp),
[Quantum Theory](https://github.com/zonehammer/QuantumTheory-Recomp),
[Dynasty Warriors: Gundam 3](https://github.com/zonehammer/DWGundam3-Recomp),
[Lost Planet 2](https://github.com/zonehammer/LostPlanet2-Recomp),
[Stranglehold](https://github.com/zonehammer/Stranglehold-recomp),
[Fracture](https://github.com/zonehammer/Fracture-recomp),
[Dark Sector](https://github.com/zonehammer/darksector-recomp),
[Fight Night Champion](https://github.com/zonehammer/fightnight-recomp),
[Conan](https://github.com/zonehammer/conan-recomp) and
[WET](https://github.com/zonehammer/wet-recomp).

## Legal

The project's own code is released under the [MIT licence](LICENSE); the third-party projects keep their own
licences. It contains no game code or assets, and the icons, launcher background and banner aren't taken from the
games' files; the screenshots show the running games. It is intended for people who own legitimate copies of SoulCalibur IV
and V. It is not affiliated with or endorsed by the games' developer or publisher. SoulCalibur is a trademark of its
respective owner.

<p align="center">
  Enjoying this port? You can help fuel the next one.<br><br>
  <a href="https://ko-fi.com/zonehammer"><img src="docs/ko-fi-small.svg" alt="Support me on Ko-fi" width="230"></a>
</p>
