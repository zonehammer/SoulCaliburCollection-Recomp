# Hand-over notes

SoulCalibur Collection, European disc (En, De, It), title ID 54540843, media ID 26721823, image base 0x82000000, Unreal
Engine 3. Runtime, launcher and tools come from Dead to Rights: Retribution 0.2.0, by way of Afro Samurai 0.2.0.

| Functions hooked | File | Why |
|---|---|---|
| sub_8232D6B0 | scc_script.cpp | FindFunctionChecked: every event the engine sends to scripts and levels. Title screen fix, cheats, mouse aim, test commands |
| sub_823AA248 | scc_movies.cpp | startup logos |
| sub_823A9530, sub_823A9BF8, sub_82C6F3C0 | scc_movies.cpp | PlayMovie, StopMovie and the levels' film step: a film asked for while another plays is played after it |
| sub_8264C2C8 | scc_camera.cpp | GetFOVAngle: field of view, view while aiming, ultrawide |
| sub_82BD90C8 | scc_camera.cpp | the matrix the markers go by (it builds its own from the game's angle) |
| sub_826496A8, sub_8286C700 | scc_effects.cpp | CalcSceneView and the new view: effect strengths, wider picture |
| sub_824D4640 | scc_effects.cpp | camera shake |

The head of each file says how it works and where the values are. The button prompts need no hook: prompts.cpp and
scc_prompt_icons.h draw them into the game's own textures as they load.

Causes worth knowing
- **Title screen without "Press Start"**, about every second start: the title level opens in two rounds and loads faster than
  its own four second fade (scc_script.cpp).
- **The Edge stayed black from the chapter list**: its film is asked for before the loading film ends, and was dropped.
- Text and settings are in `SRGame\CookedXenon\Coalesced_*.bin`. The game knows the files' sizes, so a changed copy must be
  exactly as long (scc_words.cpp).
- One-hit kills raise the damage done. Lowering the enemies' health made the epilogue's soldiers attack.
- The game's angle is 70 degrees in play, 60 aiming, 65 in story scenes.
- Ultrawide: the HUD is narrowed as its draws go by (`FrNarrowHud` in the Xenia patch, by vertex shader and matrix). Pieces
  that touch a side of the picture are left alone. Films, the title and loading pictures are shown 16:9.
- Reconfiguring CMake puts the Xenia patch back: regenerate `patches/xenia-scc.patch` after any edit there.
- After a new hook, add it to `ci/stub_ppc` (configure a second build folder with `-DSCC_CI_STUB=ON` to check).

Unreal's objects: name +0x2C, outer +0x28, class +0x34. Class or struct: parent +0x3C, first field +0x44. Field: next +0x40,
place in the object +0x58, a boolean's mask +0x78. ProcessEvent is at +252 of the function table. `scc_script.h` finds
fields by name, so few places are written down.

Launcher and F1 menu
- Pictures in `launcher/art` come from `tools/make_menu_art.py` and the project's artwork; nothing is from the game.
- `launcher/gameart.h` draws the letters at run time with Bahnschrift, which Windows has. No font is shipped. Without it:
  Arial, narrowed.
- The same look is written twice: `launcher/menu_ui.h` (GDI+) and `runtime/src/gpu/xenia_bridge.cpp` (ImGui).

Tests: `SCC_AUTOPRESS` with `SCC_AUTOPRESS_DELAY`; `SCC_COMMANDS="12:open TheLine_P?mission=SP_Desert01_p?GAME=SRAssets.YGameInfo_SP_Content"`
gives the game a console command after so many seconds (that one opens a level); `SCC_TEST_VOLUME=5` plays quietly (percent);
`SCC_DUMP_FRAMES`, `SCC_CAMERA_LOG=1`, `SCC_EFFECTS_LOG=1`, `SCC_TRACE_MOVIES=1`, `SCC_TRACE_SCRIPT=<name>`.
Fixes that can be turned off: `SCC_NO_TITLE_FIX=1`, `SCC_NO_MOVIE_RETRY=1`, `SCC_NO_DATA_PATCH=1`.

Button pictures follow the device in use; with both in use at once the one that has the lead keeps it until it has rested for half a
second (`NoteDevice` in `input.cpp`; test step `DEVICE:0`, `1` or `2` for both).

Played by the user: the opening into chapter 4 in one session of 54 minutes; Resume Game goes on from there.

Not checked: chapters 4 to 15 from start to finish, 32:9 and a real ultrawide monitor, markers over enemies (their place is
calculated, one came up in a test at 16:9 only), squad god mode saving somebody, DLC, multiplayer, sound by ear, handhelds, Linux.
