# Hand-over notes

SoulCalibur IV and V, one repository, one runtime built once for each game. Runtime, launcher and tools come from Spec Ops: The
Line 0.1.0, by way of Dead to Rights: Retribution. Both games use Namco's own engine with CRI's sound and film libraries, at a
fixed 60 FPS: a fight moves one step per picture, so there is no frame rate option.

| | SoulCalibur IV (`sc4`) | SoulCalibur V (`sc5`) |
|---|---|---|
| Title ID, media ID | 4E4D07E0, 5C4BB2D4 | 4E4D083D, 165FAD4F |
| Entry, image size | 823C2108, 0x11E0000 | 824BECE0, 0x16A0000 |
| Text lookup (`sc_text.cpp`) | sub_822C7130 | sub_82337478 |
| Camera projection (`sc_wide.cpp`) | sub_82373400 | sub_82490530 |
| A fight is on (0 in menus, story pictures, loading) | stage of the match, 82C34644 (6 loaded, 7 entrance, 1 "Fight!", 2 fighting, 3 K.O., 5 result) | word at 82939988 |
| Player 1's health, float, 240 = full (`sc_cheats.cpp`) | 82C5289C | 82958F5C |
| Player 2's, further on | +0x5A9D0 | +0x5DB10 |
| Round clock | 82C34670 | 82935A1C |
| Final picture pass, pixel shader | 30FE28F03CDE4807 (glow is its texture 2) | 533C56023E787E53 |
| Glow's last step, then the HUD's shader | BE907F5ECB693EBD, EC9B52789DD888F2 | 5416158F189F89BD, 7ABDFEFBCADB4BF9 |
| Photo of a created character | 128x192 | 192x256 |
| Glow added in | the same pass | 366EFFCFACA640A9, texture 0 |

`runtime/src/game.h` has the macros: `GAME_SC` for both, `GAME_SC4` / `GAME_SC5` for one. A hook must be inside its own game's
macro: the same address is another function in the other game.

What each file does
- `sc_text.cpp`: neutral wording. The games look every text up by number through one function; the answer is changed there.
- `sc_wide.cpp`: ultrawide. The camera's shape and its view across are widened together, only while a fight is on, and put back
  after the call. The health bars stay 16:9 through the test beside `FrHudSqueeze` in the Xenia patch (Direct3D 12 only: the Vulkan
  path has no test for full-width layers yet).
- `sc_side.cpp`: IV's side select shows each player's device. Pictures: `launcher/art_side`, `tools/make_device_art.py`.
- `sc_cheats.cpp`: no damage, one-hit K.O., stopped clock.
- `input.cpp`, `SplitPads`: who is player 2.
- `input.cpp`, `SdlThread`: some tools show one controller twice, and the repeat is left out. Two people pressing the same button
  together must not count as that: a repeat presses and lets go within 24 ms, five times running, and stops being one as soon as
  one of the two is used while the other rests.
- IV reads its exposure back from a tiny picture the GPU writes; without the small readback in the Xenia patch every arena is far
  too bright.

Speed, on the processor (28 December 2026, a fight at 720p on an i9-13900K)
- IV's main thread spun in Direct3D's fence wait (sub_823DB090 calling sub_823DFE90) for about 14 of every 16.7 ms. It sleeps now
  (`gpu_wait.cpp`): 173% of a core before, 108% after, same frame rate and pacing. V has the same wait (sub_824D3D18, sub_824DA300)
  but rarely waits long. `SCC_GPU_WAIT=0` is the old way.
- V resolves an empty region about 250 times a second, which wrote two lines each to `xenia_gpu.log` (42 MB in one session). Only
  the first ones are written now.
- What is left is mostly real work: about 84% of a core in IV, 93% in V, over all threads.
- The graphics side was measured and left alone: 0.7 ms a frame in IV and 1.3 in V on an RTX 4090 at 720p. Dead to Rights' fix (only
  sending what really changed) saves 0.01 to 0.02 ms here, because these games' data does change, so it isn't in. Every picture
  they copy is used. Handing finished pictures over without the trip through the console's memory might save about a tenth (an
  estimate), as a deep change in Xenia.
- Not done: a test on a real low-end PC or handheld. On four of the i9's small cores both the old and the new build of IV hold 60 FPS.
- `SCC_PROFILE=<seconds>,<delay>` with `tools/resolve_profile.py`, and `SCC_GPU_WORK_LOG=1`, show where the time goes.

Causes worth knowing
- A value that tells a fight from a menu must be watched through a long fight with moves, K.O.s and a retry, and after quitting to
  the menu. Two that looked right in short fights weren't. `SCC_WIDE_LOG=1` logs its changes, and
  `SCC_DATA_DUMP=<from s>:<every s>:<address>:<size>` records the game's variables to search in.
- Health bars stretched in ultrawide at the start of a round and at a K.O.: the picture is finished by another shader there, so the
  HUD wasn't recognised. The first HUD piece after the glow's last step now counts too, and a frame's shape is settled once, with
  its HUD (`FrIsBorderDraw`, `FrFrameShape`). `SCC_SHAPE_LOG=1` and `SCC_SHAPE_DRAWS=1` show it.
- Health bars stretched for a whole fight in IV's volcano arena (Tower, floor 1): its heat haze replaces the glow's last step. The
  blur before it, 298014AEC174AA43, is the same everywhere and counts too now. V kept its last step in the arenas tried.
- Crackling in V: CRI decodes the music itself every 17 ms, only just ahead. The output took frames in bursts and it ran dry about
  twice a second. The mixing is now called evenly, steered by the output's queue (`AudioThreadMain` in `kernel/misc.cpp`).
  `SCC_AUDIO_BURSTS=1` is the old way; `SCC_AUDIO_DUMP=<file>` records the mix, `SCC_XMA_CSV=<file>` the times.
- Black photos of created characters in both games: drawn by the GPU and read by the game. Only pictures of that size and format are
  handed back (`scc_photo` in the Xenia patch). Photos saved before the fix stay black until they are taken again.
- Reconfiguring CMake puts the Xenia patch back: regenerate `patches/xenia-scc.patch` right after any edit there.
- After a new hook, add it to `ci/stub_ppc` (configure a second build folder with `-DSCC_CI_STUB=ON` to check).
- The health values stay as they were after a fight, so they can't tell whether one is on.

Folders: `game/<sc4|sc5>/extracted` and `hdd` (saves, achievements, DLC, shaders), `generated/ppc_<game>`, `config/SC4_*`, `SC5_*`.
`scc.ini` is shared, the logs are `sc4.log` and `sc5.log`.

Launcher and F1 menu
- One set of settings for both games. `launcher.cpp` finds which games are there; a missing one's card starts Setup with
  `--update <folder> --repo <name> --sc4 | --sc5 <disc>`.
- Pictures in `launcher/art` come from `tools/make_menu_art.py` and the project's artwork (`docs/banner.png`); nothing is from the games.
- `launcher/gameart.h` draws the letters at run time with Palatino Linotype and Bahnschrift, which Windows has. No font is shipped.
- The same look is written twice: `launcher/menu_ui.h` (GDI+) and `runtime/src/gpu/xenia_bridge.cpp` (ImGui).
- `SCCLauncher.exe --snapshot <file.png> <section> <row>` pictures a page.

Tests: `SCC_AUTOPRESS` with `SCC_AUTOPRESS_DELAY`, `SCC_P2_PRESS` for player 2; `SCC_PADS=<pad 1>|<pad 2>` for two virtual controllers
that take the real ones' path (with `player_two = 2` the second is the keyboard); `SCC_PAD_LOG=1` logs what the game gets; `SCC_TEST_VOLUME=5` plays quietly (percent);
`SCC_DUMP_FRAMES`; `SCC_SIDE_DEVICES=<p1><p2>`; `SCC_TEXT_LIST`. Off switches: `SCC_NO_SIDE_PICTURES=1`, `SCC_NO_TEXT_PATCH=1`.

Not checked: story modes and the other modes from start to finish, arenas in ultrawide beyond a few in each game (scenery may pop in at the
sides), a real ultrawide monitor (32:9 was checked in pictures: IV's story, versus, Arcade, Tower and Training, V's story and versus), two real controllers at once, a real keyboard as player 2 in a fight, V's one-hit K.O. to the
end of a round, DLC, sound by ear, handhelds, Linux.

## V's painted textures

V colours its fighters' textures on the GPU (07B54000 and 07F54000 are the scratch pictures) and packs them into DXT blocks there, with pixel shaders 0C5EDB4005FA1717 and 460BC7DE11AF2384, as 16:16:16:16 float pixels.

- The sizes from 128 pixels up are packed on the GPU. The smallest ones the game makes itself, from the scratch picture read back from memory (`scc_readback_paint`). Without that they hold black and white filler, seen when a fighter is further away. Off: `SCC_NO_PAINT_READBACK=1`.
- The console's 16-bit floats have no infinities and go to 131008. Direct3D cut block values 7C00 to 7FFF (and FC00 up) off at 7BFF, which spoiled greys and whites. The two shaders now write their bits through a 16-bit UNorm view (`FrPacksBlocks`). Off: `SCC_NO_EXACT_BLOCKS=1`.
- `SCC_RESOLVE_LOG=1` lists the paint jobs; `SCC_DUMP_BLOCKS=1` with `SCC_DUMP_RESOLVES=<folder>` saves the packed ones.

## Installs that fail

Tested causes, all handled by Setup from 0.1.1: an old CMake, Python or other tool on the PC; the Microsoft Store's python.exe placeholder first on PATH; GitHub's limit of 60 questions an hour for one address (known versions are used then); a drive or folder Git distrusts ("dubious ownership"); disc or folder names outside the PC's code page; a file that isn't a disc image. Not a cause: memory (about 110 MB for the largest generated file) and Git's line ending setting. A failed install leaves `setup.log` in the install folder, and Setup offers to show it.
