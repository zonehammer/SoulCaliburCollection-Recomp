// Which game this runtime is built for. The runtime started as the WET recomp
// and was carried over to Conan, Fight Night Champion, Dark Sector, Fracture,
// then Stranglehold (JWSH), then Lost Planet 2 (LP2), then Dynasty Warriors: Gundam 3 (DWG3),
// then Quantum Theory (QT), then Viking: Battle for Asgard (VBFA), then Blades of Time (BLADES), then Afro Samurai (AFRO), then Dead to Rights: Retribution (DTR), then Spec Ops: The Line (SOTL), then SoulCalibur IV and V (SC4, SC5); each game's hooks (guest functions overridden by address, its
// globals) are compiled only for that game: an override at another game's
// address would replace an unrelated function.
#pragma once
#define GAME_WET 0
#define GAME_CONAN 0
#define GAME_FNC 0
#define GAME_DS 0
#define GAME_FR 0
#define GAME_JWSH 0
#define GAME_LP2 0
#define GAME_DWG3 0
#define GAME_QT 0
#define GAME_VBFA 0
#define GAME_AFRO 0
#define GAME_DTR 0
#define GAME_SOTL 0

// The collection: this program is one of its games (CMake builds one per game, SC4Recomp and SC5Recomp).
// GAME_SC is what both share; GAME_SC4 and GAME_SC5 are for one game's own addresses and look.
#define GAME_SC 1
#ifndef GAME_SC4
#define GAME_SC4 0
#endif
#ifndef GAME_SC5
#define GAME_SC5 0
#endif
#if GAME_SC4 + GAME_SC5 != 1 && !defined(SC_LAUNCHER)   // the launcher is for both
#error "Build for one game: GAME_SC4=1 or GAME_SC5=1 (runtime/CMakeLists.txt sets it)"
#endif
#define SC_GAME_ID (GAME_SC4 ? "sc4" : "sc5")                         // folders, log, texts in the log
#define SC_GAME_NAME (GAME_SC4 ? "SoulCalibur IV" : "SoulCalibur V")
#define SC_GAME_EXE (GAME_SC4 ? "SC4Recomp.exe" : "SC5Recomp.exe")
#define SC_TITLE_ID (GAME_SC4 ? 0x4E4D07E0u : 0x4E4D083Du)
#define SC_TITLE_ID_TEXT (GAME_SC4 ? "4E4D07E0" : "4E4D083D")
