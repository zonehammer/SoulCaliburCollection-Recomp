// SoulCalibur Collection Launcher: one window for SoulCalibur IV and V. It edits scc.ini (the same file
// the F1 menu in both games uses) and starts SC4Recomp.exe or SC5Recomp.exe, whichever is installed.
// Drawn like the F1 menu (menu_ui.h); plain Win32, no dependencies.
#ifndef UNICODE
#define UNICODE
#endif
#define NOMINMAX
#include "scc_version.h"
#include "game.h"
#include "keybinds.h"
#include "gpu_info.h"
#include "maintenance.h"
#include "theme.h"
#include "menu_ui.h"
#include "stfs.h"
#include "wine.h"
#include <windows.h>
#include <commdlg.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <commctrl.h>
#include <shellapi.h>
#include <winhttp.h>
#include <xinput.h>
#include <mmsystem.h>
#include <wincodec.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include "pad.h"   // needs the standard headers and NOMINMAX from above

namespace fs = std::filesystem;

namespace
{
    // ---- scc.ini: the lines as they are, values updated in place ----
    struct Ini
    {
        std::vector<std::string> lines;
        std::map<std::string, std::string> values;

        static std::string Trim(const std::string& s)
        {
            size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
            return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
        }

        void Load(const fs::path& path)
        {
            std::ifstream in(path);
            std::string line;
            while (std::getline(in, line))
            {
                lines.push_back(line);
                std::string t = Trim(line);
                size_t eq = t.find('=');
                if (t.empty() || t[0] == '#' || eq == std::string::npos)
                    continue;
                values[Trim(t.substr(0, eq))] = Trim(t.substr(eq + 1));
            }
        }

        std::string GetString(const std::string& key, const std::string& fallback) const
        {
            auto it = values.find(key);
            return it == values.end() || it->second.empty() ? fallback : it->second;
        }

        int Get(const std::string& key, int fallback) const
        {
            auto it = values.find(key);
            return it == values.end() || it->second.empty() ? fallback : std::atoi(it->second.c_str());
        }

        void Set(const std::string& key, int value) { SetString(key, std::to_string(value)); }

        void SetString(const std::string& key, const std::string& v)
        {
            values[key] = v;
            for (auto& line : lines)
            {
                std::string t = Trim(line);
                size_t eq = t.find('=');
                if (!t.empty() && t[0] != '#' && eq != std::string::npos && Trim(t.substr(0, eq)) == key)
                {
                    line = key + " = " + v;
                    return;
                }
            }
            lines.push_back(key + " = " + v);
        }

        bool Save(const fs::path& path) const
        {
            std::ofstream out(path, std::ios::trunc);
            if (!out)
                return false;
            if (lines.empty())
                out << "# SoulCalibur Collection Recomp options (F1 in game opens the settings overlay)\n";
            for (auto& line : lines)
                out << line << "\n";
            return bool(out);
        }
    };

    // ---- Controls ----
    enum : int
    {
        kUltrawide = 100, kResolution, kFullscreen, kShowFps, kFilter, kSharpness, kAntialiasing, kVibration,
        kShaderCache, kPopups, kSkipIntro, kAniso, kSaveBackups, kBrightness, kContrast, kGamma, kSaturation, kScreenFilter, kFilterStrength, kBloom,
        kAsyncShaders, kShaderPreload, kLanguage, kDeadLeft, kDeadRight, kPlayerTwo,
        kStatus, kPlay4, kPlay5, kSaves, kClearShaders, kKeyboard,
        kVsync, kCheckUpdates, kReportBug, kUpdateText, kPrompts,
        kMonitor, kPadTest, kAchievements, kHandheld, kAddDlc, kCheatGod, kCheatOneHit, kCheatClock, kHelp, kTabFirst,   // the sections, in order
        kMenuOpenSaves = 500, kMenuBackup, kMenuImportZip, kMenuImportFolder, kMenuClearShaders, kMenuFreeSpace,

        kKeyFirst = 300,                       // one combo per keybinds action
        kKeysOk = kKeyFirst + scc::keybinds::kActionCount, kKeysReset, kKeysCancel,
    };

    HWND s_window = nullptr, s_keysWindow = nullptr;
    HFONT s_font = nullptr;
    double s_scale = 1.0;
    fs::path s_dir, s_iniPath;
    Ini s_ini;

    // The collection's two games. Each has its folder in game\\ (extracted: the disc's files; hdd: saves,
    // achievements, DLC and shaders) and its own program. Either can be there without the other.
    struct Game
    {
        const wchar_t *name, *shortName, *id, *exe, *title;
        uint32_t titleId;
        fs::path hdd;
        bool files = false, built = false;   // the disc's files are there; the program is
        bool Ready() const { return files && built; }
    };
    Game s_games[2] = {
        { L"SoulCalibur IV", L"IV", L"sc4", L"SC4Recomp.exe", L"4E4D07E0", 0x4E4D07E0 },
        { L"SoulCalibur V", L"V", L"sc5", L"SC5Recomp.exe", L"4E4D083D", 0x4E4D083D },
    };
    fs::path s_gameRoot;   // the folder game, above the launcher's

    void FindGames()
    {
        std::error_code ec;
        s_gameRoot = s_dir / L"game";
        for (fs::path dir = s_dir; !dir.empty(); dir = dir.parent_path())
        {
            if (fs::exists(dir / L"game" / L"sc4" / L"extracted" / L"default.xex", ec) || fs::exists(dir / L"game" / L"sc5" / L"extracted" / L"default.xex", ec))
            {
                s_gameRoot = dir / L"game";
                break;
            }
            if (dir == dir.parent_path())
                break;
        }
        for (Game& g : s_games)
        {
            g.files = fs::exists(s_gameRoot / g.id / L"extracted" / L"default.xex", ec);
            g.built = fs::exists(s_dir / g.exe, ec);
            g.hdd = s_gameRoot / g.id / L"hdd";
        }
    }

    int S(int v) { return int(v * s_scale + 0.5); }

    HWND s_parent = nullptr;   // where Make() puts controls (the main window or the keyboard window)

    // Screen filters offered (ids in scc.ini / scc_colour.h).
    constexpr int kFilterIds[] = { 0, 1, 2, 3, 5, 9 };
    inline int FilterIndex(int id)
    {
        for (int i = 0; i < int(std::size(kFilterIds)); i++)
            if (kFilterIds[i] == id)
                return i;
        return 0;
    }
    HWND Make(const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id)
    {
        HWND h_ = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, S(x), S(y), S(w), S(h), s_parent,
                                  reinterpret_cast<HMENU>(intptr_t(id)), GetModuleHandleW(nullptr), nullptr);
        SendMessageW(h_, WM_SETFONT, WPARAM(s_font), TRUE);
        scc::theme::Style(h_);
        return h_;
    }

    HWND Item(int id) { return GetDlgItem(s_window, id); }
    HWND KeyItem(int id) { return GetDlgItem(s_keysWindow, id); }

    std::wstring Wide(const std::string& s) { return std::wstring(s.begin(), s.end()); }

    // ---- Keyboard bindings window ----
    // Each action gets a list of the key names; a binding the list doesn't have
    // (two keys, "Q, F") is shown as an extra item so it survives unchanged.
    void SelectKey(int action, const std::string& value)
    {
        HWND c = KeyItem(kKeyFirst + action);
        SendMessageW(c, CB_RESETCONTENT, 0, 0);
        SendMessageW(c, CB_ADDSTRING, 0, LPARAM(L"NONE"));
        int sel = 0;
        for (int k = 0; k < scc::keybinds::kKeyCount; k++)
        {
            SendMessageW(c, CB_ADDSTRING, 0, LPARAM(Wide(scc::keybinds::kKeys[k].name).c_str()));
            if (value == scc::keybinds::kKeys[k].name)
                sel = k + 1;
        }
        if (sel == 0 && value != "NONE" && !value.empty())
        {
            SendMessageW(c, CB_ADDSTRING, 0, LPARAM(Wide(value).c_str()));
            sel = scc::keybinds::kKeyCount + 1;
        }
        SendMessageW(c, CB_SETCURSEL, WPARAM(sel), 0);
    }

    std::string SelectedKey(int action)
    {
        HWND c = KeyItem(kKeyFirst + action);
        int sel = int(SendMessageW(c, CB_GETCURSEL, 0, 0));
        wchar_t text[64] = {};
        if (sel >= 0)
            SendMessageW(c, CB_GETLBTEXT, WPARAM(sel), LPARAM(text));
        std::string out;
        for (wchar_t* p = text; *p; p++)
            out += char(*p);
        return out.empty() ? "NONE" : out;
    }

    void CloseKeys()
    {
        if (!s_keysWindow)
            return;
        EnableWindow(s_window, TRUE);
        DestroyWindow(s_keysWindow);
        s_keysWindow = nullptr;
        SetForegroundWindow(s_window);
    }

    LRESULT CALLBACK KeysProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        switch (msg)
        {
        case WM_COMMAND:
            switch (LOWORD(wp))
            {
            case kKeysOk:
                for (int i = 0; i < scc::keybinds::kActionCount; i++)
                    s_ini.SetString(std::string("key_") + scc::keybinds::kActions[i].id, SelectedKey(i));
                CloseKeys();
                return 0;
            case kKeysReset:
                for (int i = 0; i < scc::keybinds::kActionCount; i++)
                    SelectKey(i, scc::keybinds::kActions[i].fallback);
                return 0;
            case kKeysCancel:
            case IDCANCEL:
                CloseKeys();
                return 0;
            }
            break;
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN:
        case WM_CTLCOLORLISTBOX:
        case WM_CTLCOLOREDIT:
        {
            LRESULT r = 0;
            scc::theme::CtlColor(msg, wp, lp, r);
            return r;
        }
        case WM_NOTIFY:
        {
            LRESULT r = 0;
            if (scc::theme::Notify(lp, r))
                return r;
            break;
        }
        case WM_CLOSE:
            CloseKeys();
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    void OpenKeys()
    {
        if (s_keysWindow)
            return;
        constexpr int kRows = (scc::keybinds::kActionCount + 1) / 2;
        RECT rc{ 0, 0, S(560), S(kRows * 30 + 64) };
        DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
        AdjustWindowRect(&rc, style, FALSE);
        RECT owner;
        GetWindowRect(s_window, &owner);
        int w = rc.right - rc.left, h = rc.bottom - rc.top;
        s_keysWindow = CreateWindowExW(WS_EX_DLGMODALFRAME, L"SCCLauncherKeys", L"Key bindings", style,
                                       (owner.left + owner.right - w) / 2, (owner.top + owner.bottom - h) / 2, w, h,
                                       s_window, nullptr, GetModuleHandleW(nullptr), nullptr);
        scc::theme::DarkTitleBar(s_keysWindow);
        s_parent = s_keysWindow;
        for (int i = 0; i < scc::keybinds::kActionCount; i++)
        {
            int x = (i % 2) * 280 + 12, y = (i / 2) * 30 + 12;
            Make(L"STATIC", Wide(scc::keybinds::kActions[i].label).c_str(), SS_LEFT, x, y + 3, 120, 18, 0);
            Make(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, x + 124, y, 136, 300, kKeyFirst + i);
            std::string key = std::string("key_") + scc::keybinds::kActions[i].id;
            SelectKey(i, s_ini.GetString(key, scc::keybinds::kActions[i].fallback));
        }
        int by = kRows * 30 + 24;
        Make(L"BUTTON", L"Reset to defaults", BS_PUSHBUTTON | WS_TABSTOP, 12, by, 140, 28, kKeysReset);
        Make(L"BUTTON", L"OK", BS_DEFPUSHBUTTON | WS_TABSTOP, 338, by, 100, 28, kKeysOk);
        Make(L"BUTTON", L"Cancel", BS_PUSHBUTTON | WS_TABSTOP, 448, by, 100, 28, kKeysCancel);
        s_parent = s_window;
        EnableWindow(s_window, FALSE);
        ShowWindow(s_keysWindow, SW_SHOW);
    }

    // ---- The options, a section at a time (menu_ui.h draws them) ----
    struct Section { const wchar_t* name; const wchar_t* help; std::vector<HWND> rows; };
    std::vector<Section> s_sections;
    int s_section = 0;

    void AddSection(const wchar_t* name, const wchar_t* help)
    {
        scc::ui::Make(s_window, scc::ui::Kind::Tab, kTabFirst + int(s_sections.size()), name, 0, 0, 10, 10, help);
        s_sections.push_back({ name, help, {} });
    }
    HWND AddRow(scc::ui::Kind kind, int id, const wchar_t* label, const wchar_t* help)
    {
        auto& rows = s_sections.back().rows;
        HWND h = scc::ui::Make(s_window, kind, id, label, scc::ui::kPanelX, scc::ui::kPanelY + scc::ui::kRowH * float(rows.size()), scc::ui::kRowW, scc::ui::kRowH, help);
        rows.push_back(h);
        return h;
    }
    // A section with more rows than the panel holds: they go closer together.
    void Tighten(const std::vector<HWND>& rows)
    {
        using namespace scc::ui;
        const float pitch = std::min(kRowH, kPanelH / float(rows.size()));
        for (size_t i = 0; i < rows.size(); i++)
        {
            const float y = kPanelY + pitch * float(i);
            SetWindowPos(rows[i], nullptr, K(kPanelX), K(y), K(kPanelX + kRowW) - K(kPanelX), K(y + pitch) - K(y), SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }
    HWND Combo(int id, const wchar_t* label, std::initializer_list<const wchar_t*> items, int selected, const wchar_t* help)
    {
        HWND c = AddRow(scc::ui::Kind::List, id, label, help);
        for (auto* item : items)
            SendMessageW(c, CB_ADDSTRING, 0, LPARAM(item));
        SendMessageW(c, CB_SETCURSEL, WPARAM(selected), 0);
        return c;
    }
    void Check(int id, const wchar_t* label, bool on, const wchar_t* help)
    {
        SendMessageW(AddRow(scc::ui::Kind::Check, id, label, help), BM_SETCHECK, on ? BST_CHECKED : BST_UNCHECKED, 0);
    }
    void Slider(int id, const wchar_t* label, int lo, int hi, int value, const wchar_t* suffix, const wchar_t* help)
    {
        HWND t = AddRow(scc::ui::Kind::Slider, id, label, help);
        scc::ui::Data(t)->suffix = suffix;
        SendMessageW(t, TBM_SETRANGE, TRUE, MAKELPARAM(lo, hi));
        SendMessageW(t, TBM_SETPOS, TRUE, value);
    }
    void Button(int id, const wchar_t* label, const wchar_t* button, const wchar_t* help)
    {
        scc::ui::Data(AddRow(scc::ui::Kind::Button, id, label, help))->button = button;
    }

    // The sections, along the top, as wide as their names.
    void PlaceTabs()
    {
        using namespace scc::ui;
        std::vector<float> wide;
        float all = -kTabGap;
        for (const Section& section : s_sections)
            wide.push_back(Width(Upper(section.name), { 30, true }) / s_k + kTabRoom), all += wide.back() + kTabGap;
        float x = 960 - all / 2;
        for (size_t i = 0; i < wide.size(); i++)
        {
            SetWindowPos(Item(kTabFirst + int(i)), nullptr, K(x), K(kTabY), K(x + wide[i]) - K(x), K(kTabH), SWP_NOZORDER | SWP_NOACTIVATE);
            x += wide[i] + kTabGap;
        }
    }
    void Place(int id, float x, float y, float w, float h)
    {
        using scc::ui::K;
        SetWindowPos(Item(id), nullptr, K(x), K(y), K(x + w) - K(x), K(y + h) - K(y), SWP_NOZORDER | SWP_NOACTIVATE);
    }

    // Opens a section: its options. The first has the two games instead, as large as they fit.
    void ShowSection(int pick)
    {
        using namespace scc::ui;
        const int count = int(s_sections.size());
        s_section = std::clamp(pick, 0, count - 1);
        const bool home = s_section == 0;
        s_sectionHelp = s_sections[size_t(s_section)].help;
        SendMessageW(s_window, WM_SETREDRAW, FALSE, 0);
        for (int i = 0; i < count; i++)
        {
            Data(Item(kTabFirst + i))->on = i == s_section;
            for (HWND row : s_sections[size_t(i)].rows)
                ShowWindow(row, i == s_section ? SW_SHOWNA : SW_HIDE);
        }
        Place(kPlay4, home ? 150.0f : 1180.0f, home ? 776.0f : 948.0f, home ? 780.0f : 330.0f, home ? 150.0f : 76.0f);
        Place(kPlay5, home ? 990.0f : 1530.0f, home ? 776.0f : 948.0f, home ? 780.0f : 330.0f, home ? 150.0f : 76.0f);
        Place(kHelp, home ? 400 : kHelpX, home ? kHomeHelpY : kHelpY, home ? 1120 : kHelpW, kHelpH);
        Place(kUpdateText, 400, home ? 1024 : 990, home ? 1120 : 740, 30);
        Place(kStatus, 400, home ? 990 : 958, home ? 1120 : 740, 30);
        ShowPage(home, s_sections[size_t(s_section)].name);
        SendMessageW(s_window, WM_SETREDRAW, TRUE, 0);
        if (s_help)
            SetWindowTextW(s_help, s_sectionHelp.c_str());
        RedrawWindow(s_window, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_ERASE);
    }

    void PaintBackground()
    {
        scc::ui::PaintPages(std::wstring(SCC_VERSION_SHOWN, SCC_VERSION_SHOWN + std::strlen(SCC_VERSION_SHOWN)));
    }

    std::wstring s_padGuide;   // what the controller's buttons do, while one is connected

    void UpdateStatus()
    {
        for (int i = 0; i < 2; i++)
        {
            const Game& g = s_games[i];
            scc::ui::RowData* d = scc::ui::Data(Item(kPlay4 + i));
            d->there = g.Ready();
            d->button = g.Ready() ? L"Play" : g.files ? L"Not built yet - choose to finish" : L"Not installed - choose to add your disc";
            d->help = g.Ready() ? L"Saves your settings and starts " + std::wstring(g.name) + L"."
                                : L"Adds " + std::wstring(g.name) + L" from your own disc image. The other game isn't needed for it.";
            InvalidateRect(Item(kPlay4 + i), nullptr, FALSE);
        }
        SetWindowTextW(Item(kStatus), s_padGuide.c_str());
    }

    bool Checked(int id) { return SendMessageW(Item(id), BM_GETCHECK, 0, 0) == BST_CHECKED; }
    int Selected(int id) { return int(SendMessageW(Item(id), CB_GETCURSEL, 0, 0)); }
    int Pos(int id) { return int(SendMessageW(Item(id), TBM_GETPOS, 0, 0)); }

    std::string ChosenMonitor(int sel);

    void SaveSettings()
    {
        s_ini.Set("resolution_scale", Selected(kResolution) + 1);
        s_ini.Set("ultrawide", Selected(kUltrawide));
        s_ini.Set("fullscreen", Checked(kFullscreen));
        s_ini.Set("show_fps", Checked(kShowFps));
        s_ini.Set("filter", Selected(kFilter));
        s_ini.Set("sharpness", Pos(kSharpness));
        s_ini.Set("antialiasing", Selected(kAntialiasing));
        s_ini.Set("vsync", Checked(kVsync));
        s_ini.Set("brightness", Pos(kBrightness));
        s_ini.Set("contrast", Pos(kContrast));
        s_ini.Set("gamma", Pos(kGamma));
        s_ini.Set("saturation", Pos(kSaturation));
        s_ini.Set("screen_filter", kFilterIds[std::clamp(Selected(kScreenFilter), 0, int(std::size(kFilterIds)) - 1)]);
        s_ini.Set("screen_filter_strength", Pos(kFilterStrength));
        s_ini.Set("bloom", Pos(kBloom));
        s_ini.Set("god_mode", Checked(kCheatGod));
        s_ini.Set("one_hit_kills", Checked(kCheatOneHit));
        s_ini.Set("stop_clock", Checked(kCheatClock));
        s_ini.Set("player_two", Selected(kPlayerTwo));
        s_ini.Set("button_prompts", Selected(kPrompts));
        s_ini.Set("vibration", Checked(kVibration));
        s_ini.Set("stick_deadzone_left", Pos(kDeadLeft));
        s_ini.Set("stick_deadzone_right", Pos(kDeadRight));
        s_ini.Set("shader_cache", Checked(kShaderCache));
        s_ini.Set("achievement_popups", Checked(kPopups));
        s_ini.Set("skip_intro", Checked(kSkipIntro));
        s_ini.Set("anisotropic_filtering", Checked(kAniso));
        s_ini.Set("save_backups", Checked(kSaveBackups));
        s_ini.Set("async_shaders", Checked(kAsyncShaders));
        s_ini.Set("shader_preload", Checked(kShaderPreload));
        s_ini.Set("language", Selected(kLanguage));
        s_ini.SetString("monitor", ChosenMonitor(Selected(kMonitor)));
        if (!s_ini.Save(s_iniPath))
            MessageBoxW(s_window, L"Could not save scc.ini.", L"SoulCalibur Collection Launcher", MB_ICONERROR);
    }

    bool Start(std::wstring cmd, const fs::path& dir)
    {
        STARTUPINFOW si{ sizeof(si) };
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, dir.c_str(), &si, &pi))
            return false;
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return true;
    }

    void AddGame(const Game& g);

    void Play(int which)
    {
        const Game& g = s_games[which];
        if (!g.Ready())
        {
            AddGame(g);
            return;
        }
        SaveSettings();
        if (!Start(L"\"" + (s_dir / g.exe).wstring() + L"\"", s_dir))
        {
            MessageBoxW(s_window, (L"Could not start " + std::wstring(g.exe) + L".").c_str(), L"SoulCalibur Collection Launcher", MB_ICONERROR);
            return;
        }
        DestroyWindow(s_window);
    }
    // Start on a controller: the game that is chosen, else the one played last (the games write it down),
    // else whichever is there.
    int GameToPlay()
    {
        for (int i = 0; i < 2; i++)
            if (GetFocus() == Item(kPlay4 + i))
                return i;
        const int last = s_ini.GetString("last_game", "sc4") == "sc5";
        return s_games[last].Ready() || !s_games[!last].Ready() ? last : !last;
    }

    // ---- Saves: back up and import ----
    // The saves are game\\<sc4 or sc5>\\hdd\\content\\<title ID>\\00000001 (save packages, each a folder
    // plus a .name file), the achievements hdd\\achievements.ini. Xenia keeps the same
    // <title ID>\\00000001 folder under content\\<profile id>. A backup has both games, each in a folder
    // sc4 or sc5.
    fs::path SaveFolder(const Game& g) { return g.hdd / L"content" / g.title / L"00000001"; }

    bool SameName(const fs::path& p, const wchar_t* name) { return _wcsicmp(p.filename().c_str(), name) == 0; }

    // One of the game's save folders: <title ID>\\00000001 with something in it.
    bool IsSaveDir(const fs::path& dir, const Game& g)
    {
        std::error_code ec;
        return SameName(dir, L"00000001") && SameName(dir.parent_path(), g.title) && fs::is_directory(dir, ec) &&
               !fs::is_empty(dir, ec);
    }

    // PowerShell's Compress-Archive / Expand-Archive, hidden; true when it worked.
    bool PowerShell(const std::wstring& script)
    {
        std::wstring cmd = L"powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -Command \"" + script + L"\"";
        STARTUPINFOW si{ sizeof(si) };
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, s_dir.c_str(), &si,
                            &pi))
            return false;
        WaitForSingleObject(pi.hProcess, 120000);
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return code == 0;
    }

    std::wstring Stamp()
    {
        SYSTEMTIME t;
        GetLocalTime(&t);
        wchar_t text[32];
        std::swprintf(text, 32, L"%04d-%02d-%02d_%02d-%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute);
        return text;
    }

    bool HaveSaves(const Game& g)
    {
        std::error_code ec;
        return fs::exists(SaveFolder(g), ec) && !fs::is_empty(SaveFolder(g), ec);
    }
    bool HaveSaves() { return HaveSaves(s_games[0]) || HaveSaves(s_games[1]); }

    fs::path TempFolder(const wchar_t* name)
    {
        wchar_t tmp[MAX_PATH];
        GetTempPathW(MAX_PATH, tmp);
        std::error_code ec;
        fs::path dir = fs::path(tmp) / (name + Stamp());
        fs::remove_all(dir, ec);
        return dir;
    }

    // Zips both games' saves and achievements to `zip` (not DLC and shaders, which are large).
    bool BackupTo(const fs::path& zip)
    {
        std::error_code ec;
        const fs::path temp = TempFolder(L"scc-save-backup-");
        bool any = false, ok = true;
        for (const Game& g : s_games)
        {
            const fs::path to = temp / g.id;
            if (HaveSaves(g))
            {
                fs::create_directories(to / L"content" / g.title / L"00000001", ec);
                fs::copy(SaveFolder(g), to / L"content" / g.title / L"00000001", fs::copy_options::recursive, ec);
                any = true, ok &= !ec;
            }
            if (fs::exists(g.hdd / L"achievements.ini", ec))
            {
                fs::create_directories(to, ec);
                fs::copy_file(g.hdd / L"achievements.ini", to / L"achievements.ini", ec);
                any = true, ok &= !ec;
            }
        }
        if (any && ok)
        {
            fs::create_directories(zip.parent_path(), ec);
            ok = PowerShell(L"Compress-Archive -Force -Path '" + (temp / L"*").wstring() + L"' -DestinationPath '" + zip.wstring() + L"'") && fs::exists(zip, ec);
        }
        fs::remove_all(temp, ec);
        return any && ok;
    }

    void BackupSaves()
    {
        if (!HaveSaves())
        {
            MessageBoxW(s_window, L"There are no saves yet.", L"SoulCalibur Collection Launcher", MB_ICONINFORMATION);
            return;
        }
        wchar_t file[MAX_PATH] = {};
        std::wstring name = L"SCC-saves-" + Stamp() + L".zip";
        wcsncpy(file, name.c_str(), MAX_PATH - 1);
        wchar_t docs[MAX_PATH] = {};
        SHGetFolderPathW(nullptr, CSIDL_PERSONAL, nullptr, 0, docs);
        OPENFILENAMEW ofn{ sizeof(ofn) };
        ofn.hwndOwner = s_window;
        ofn.lpstrFilter = L"Zip files (*.zip)\0*.zip\0";
        ofn.lpstrFile = file;
        ofn.nMaxFile = MAX_PATH;
        ofn.lpstrInitialDir = docs;
        ofn.lpstrDefExt = L"zip";
        ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
        if (!GetSaveFileNameW(&ofn))
            return;
        if (BackupTo(file))
        {
            std::wstring select = L"/select,\"" + std::wstring(file) + L"\"";
            ShellExecuteW(s_window, L"open", L"explorer.exe", select.c_str(), nullptr, SW_SHOWNORMAL);
            MessageBoxW(s_window, (L"Saves and achievements backed up to\n" + std::wstring(file)).c_str(), L"SoulCalibur Collection Launcher",
                        MB_ICONINFORMATION);
        }
        else
            MessageBoxW(s_window, L"Couldn't make the backup.", L"SoulCalibur Collection Launcher", MB_ICONWARNING);
    }

    // The folder holding the saves in `dir`: the parent of the first save folder
    // found (our backups, Xenia's content folder), searched up to 8 levels down.
    fs::path FindSaveFiles(const fs::path& dir, const Game& g)
    {
        std::error_code ec;
        if (IsSaveDir(dir, g))
            return dir;
        for (fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
             it != end; it.increment(ec))
        {
            if (it.depth() > 8)
            {
                it.disable_recursion_pending();
                continue;
            }
            if (it->is_directory(ec) && IsSaveDir(it->path(), g))
                return it->path();
        }
        return {};
    }

    void ImportSaves(bool fromZip)
    {
        fs::path source;
        if (fromZip)
        {
            wchar_t file[MAX_PATH] = {};
            OPENFILENAMEW ofn{ sizeof(ofn) };
            ofn.hwndOwner = s_window;
            ofn.lpstrFilter = L"Save backups (*.zip)\0*.zip\0";
            ofn.lpstrFile = file;
            ofn.nMaxFile = MAX_PATH;
            ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
            if (!GetOpenFileNameW(&ofn))
                return;
            source = file;
        }
        else
        {
            IFileOpenDialog* dlg = nullptr;
            if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_IFileOpenDialog,
                                        reinterpret_cast<void**>(&dlg))))
                return;
            DWORD opts = 0;
            dlg->GetOptions(&opts);
            dlg->SetOptions(opts | FOS_PICKFOLDERS);
            dlg->SetTitle(L"The folder with your SoulCalibur Collection saves (a save folder, or one above it, e.g. Xenia's content folder)");
            IShellItem* item = nullptr;
            if (SUCCEEDED(dlg->Show(s_window)) && SUCCEEDED(dlg->GetResult(&item)))
            {
                PWSTR path = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)))
                {
                    source = path;
                    CoTaskMemFree(path);
                }
                item->Release();
            }
            dlg->Release();
            if (source.empty())
                return;
        }

        std::error_code ec;
        fs::path temp;
        fs::path from = source;
        if (fromZip)
        {
            temp = TempFolder(L"scc-save-import-");
            if (!PowerShell(L"Expand-Archive -Force -Path '" + source.wstring() + L"' -DestinationPath '" + temp.wstring() + L"'"))
            {
                MessageBoxW(s_window, L"Couldn't open that zip.", L"SoulCalibur Collection Launcher", MB_ICONWARNING);
                return;
            }
            from = temp;
        }
        fs::path saves[2], achievements[2];
        std::wstring found;
        bool replaces = false;
        for (int i = 0; i < 2; i++)
        {
            const Game& g = s_games[i];
            saves[i] = FindSaveFiles(from, g);
            if (saves[i].empty())
                continue;
            found += L"  \u2022 " + std::wstring(g.name) + L"\n";
            replaces |= HaveSaves(g);
            // Our own backup also has the achievements.
            if (fs::exists(from / g.id / L"achievements.ini", ec))
                achievements[i] = from / g.id / L"achievements.ini";
        }
        if (found.empty())
        {
            fs::remove_all(temp, ec);
            MessageBoxW(s_window,
                        L"No SoulCalibur IV or V saves found there (a folder 4E4D07E0\\00000001 or 4E4D083D\\00000001).",
                        L"SoulCalibur Collection Launcher", MB_ICONWARNING);
            return;
        }
        if (MessageBoxW(s_window,
                        (L"Import the saves from\n" + source.wstring() + L"?\n\nFound:\n" + found +
                         L"\nYour current saves of these are replaced. They're backed up first to game\\save-backups. "
                         L"Close the games before importing.")
                            .c_str(),
                        L"SoulCalibur Collection Launcher", MB_YESNO | MB_ICONQUESTION) != IDYES)
        {
            fs::remove_all(temp, ec);
            return;
        }
        if (replaces && !BackupTo(s_gameRoot / L"save-backups" / (L"before-import-" + Stamp() + L".zip")))
        {
            fs::remove_all(temp, ec);
            MessageBoxW(s_window, L"Couldn't back up the current saves, so nothing was imported.", L"SoulCalibur Collection Launcher",
                        MB_ICONWARNING);
            return;
        }
        bool ok = true;
        for (int i = 0; i < 2; i++)
        {
            if (saves[i].empty())
                continue;
            const fs::path target = SaveFolder(s_games[i]);
            fs::remove_all(target, ec);
            fs::create_directories(target, ec);
            fs::copy(saves[i], target, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
            ok &= !ec;
            if (!ec && !achievements[i].empty())
                fs::copy_file(achievements[i], s_games[i].hdd / L"achievements.ini", fs::copy_options::overwrite_existing, ec);
        }
        fs::remove_all(temp, ec);
        MessageBoxW(s_window, ok ? L"Saves imported." : L"Some files couldn't be copied (is the game running?).",
                    L"SoulCalibur Collection Launcher", ok ? MB_ICONINFORMATION : MB_ICONWARNING);
    }

    // ---- Free up space: what only building needed (launcher/maintenance.h) ----
    void FreeSpace()
    {
        fs::path repo = s_dir.parent_path().parent_path();   // <repo>\build\runtime
        std::error_code ec;
        std::vector<scc::maintenance::Part> parts;
        if (fs::exists(repo / L".git", ec) || fs::exists(repo / L"CMakeLists.txt", ec))
        {
            parts.push_back(scc::maintenance::Leftovers(repo));
            parts.push_back(scc::maintenance::Tools(repo));
        }
        parts.push_back(scc::maintenance::Captures(s_dir));
        uint64_t total = 0;
        std::wstring list;
        for (auto& p : parts)
            if (p.bytes)
            {
                total += p.bytes;
                list += L"  \u2022 " + p.what + L": " + scc::maintenance::Size(p.bytes) + L"\n";
            }
        if (!total)
        {
            MessageBoxW(s_window, L"Nothing to clean up.", L"SoulCalibur Collection Launcher", MB_ICONINFORMATION);
            return;
        }
        if (MessageBoxW(s_window,
                        (L"Delete these?\n\n" + list + L"\nThat frees " + scc::maintenance::Size(total) +
                         L". The games keep working, and your saves and settings stay. The next update downloads the "
                         L"tools again and rebuilds from scratch, so it takes as long as the first install.")
                            .c_str(),
                        L"SoulCalibur Collection Launcher - free up space", MB_YESNO | MB_ICONQUESTION) != IDYES)
            return;
        bool ok = true;
        for (auto& p : parts)
            ok &= scc::maintenance::Delete(p);
        MessageBoxW(s_window, ok ? (L"Freed " + scc::maintenance::Size(total) + L".").c_str()
                                 : L"Some files couldn't be deleted (is something using them?).",
                    L"SoulCalibur Collection Launcher", ok ? MB_ICONINFORMATION : MB_ICONWARNING);
    }

    // A small menu under a button.
    int ButtonMenu(int buttonId, std::initializer_list<std::pair<int, const wchar_t*>> items)
    {
        std::vector<scc::ui::MenuItem> list;
        for (auto& [id, text] : items)
            list.push_back({ id, text ? text : L"", false });
        return scc::ui::PickFrom(s_window, list, scc::ui::BelowValue(Item(buttonId)), TPM_LEFTALIGN);
    }

    // ---- DLC ----
    // Downloadable content goes in the game's hdd\\content\\<title ID>\\00000002, one folder per package
    // (named as the package file), with its name for the game's menus beside it (<folder>.name, UTF-16).
    // A game lists that folder when it starts. Packages (LIVE / PIRS / CON files) say which game they are
    // for; they are unpacked there (stfs.h).
    fs::path DlcFolder(const Game& g) { return g.hdd / L"content" / g.title / L"00000002"; }

    void AddDlc()
    {
        std::vector<wchar_t> buffer(32768, L'\0');
        OPENFILENAMEW ofn{ sizeof(ofn) };
        ofn.hwndOwner = s_window;
        ofn.lpstrFilter = L"DLC packages (all files)\0*.*\0";
        ofn.lpstrFile = buffer.data();
        ofn.nMaxFile = DWORD(buffer.size());
        ofn.lpstrTitle = L"Your SoulCalibur Collection DLC packages (from your console's Content folder)";
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_ALLOWMULTISELECT | OFN_EXPLORER;
        if (!GetOpenFileNameW(&ofn))
            return;
        // One file: its full path. Several: the folder, then each name.
        std::vector<fs::path> files;
        fs::path first = buffer.data();
        for (const wchar_t* p = buffer.data() + wcslen(buffer.data()) + 1; *p; p += wcslen(p) + 1)
            files.push_back(first / p);
        if (files.empty())
            files.push_back(first);

        SetCursor(LoadCursorW(nullptr, IDC_WAIT));
        std::wstring added, problems;
        std::error_code ec;
        for (const fs::path& file : files)
        {
            scc::stfs::Reader package(file);
            std::wstring name = file.filename().wstring();
            std::string why;
            const Game* game = nullptr;
            for (const Game& g : s_games)
                if (package.Ok() && package.Info().titleId == g.titleId)
                    game = &g;
            if (!package.Ok())
                why = package.Info().error;
            else if (!game)
            {
                char text[96];
                std::snprintf(text, sizeof text, "it's for another game (title ID %08X)", package.Info().titleId);
                why = text;
            }
            else if (package.Info().contentType == 0x000B0000)
                why = "it's a title update, which the recomp can't use (the games are built from the discs' version)";
            else if (package.Info().contentType != 0x00000002)
            {
                char text[96];
                std::snprintf(text, sizeof text, "it isn't DLC (content type %08X)", package.Info().contentType);
                why = text;
            }
            if (why.empty())
            {
                fs::path to = DlcFolder(*game) / file.filename();
                fs::remove_all(to, ec);
                if (package.ExtractTo(to))
                {
                    std::u16string shown = package.Info().displayName;
                    std::ofstream nameFile(DlcFolder(*game) / (file.filename().wstring() + L".name"), std::ios::binary);
                    for (char16_t c : shown)
                        nameFile.put(char(c & 0xFF)).put(char(c >> 8));
                    std::wstring title(shown.begin(), shown.end());
                    added += L"  \u2022 " + std::wstring(game->name) + L": " + (title.empty() ? name : title) + L"\n";
                    continue;
                }
                why = package.Info().error;
                fs::remove_all(to, ec);
            }
            problems += L"  \u2022 " + name + L": " + std::wstring(why.begin(), why.end()) + L"\n";
        }
        SetCursor(LoadCursorW(nullptr, IDC_ARROW));
        std::wstring text;
        if (!added.empty())
            text += L"Added:\n" + added + L"\nStart the game (or restart it) to use it.";
        if (!problems.empty())
            text += std::wstring(text.empty() ? L"" : L"\n\n") + L"Not added:\n" + problems;
        MessageBoxW(s_window, text.c_str(), L"SoulCalibur Collection Launcher - DLC", added.empty() ? MB_ICONWARNING : MB_ICONINFORMATION);
    }


    void OpenSaves()
    {
        std::error_code ec;
        fs::create_directories(s_gameRoot, ec);
        ShellExecuteW(s_window, L"open", s_gameRoot.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }

    void ClearShaders()
    {
        std::error_code ec;
        if (!fs::exists(s_games[0].hdd / L"shaders", ec) && !fs::exists(s_games[1].hdd / L"shaders", ec))
        {
            MessageBoxW(s_window, L"The shader cache is already empty.", L"SoulCalibur Collection Launcher", MB_ICONINFORMATION);
            return;
        }
        if (MessageBoxW(s_window,
                        L"Delete the shader cache of both games?\n\nIt is rebuilt as you play; effects stutter once more the "
                        L"first time they appear.",
                        L"SoulCalibur Collection Launcher", MB_YESNO | MB_ICONQUESTION) != IDYES)
            return;
        bool ok = true;
        for (const Game& g : s_games)
        {
            fs::remove_all(g.hdd / L"shaders", ec);
            ok &= !ec;
        }
        MessageBoxW(s_window, ok ? L"Shader cache cleared." : L"Some files could not be deleted (is a game running?).",
                    L"SoulCalibur Collection Launcher", ok ? MB_ICONINFORMATION : MB_ICONWARNING);
    }

    // ---- Update check: the latest release on GitHub vs. this build ----
    constexpr UINT kUpdateResult = WM_APP + 1;   // lParam: new std::wstring*

    std::string HttpsGet(const wchar_t* host, const wchar_t* path)
    {
        std::string body;
        HINTERNET session = WinHttpOpen(L"SCC-Launcher", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                        WINHTTP_NO_PROXY_BYPASS, 0);
        if (!session)
            return body;
        WinHttpSetTimeouts(session, 5000, 5000, 5000, 5000);
        HINTERNET connect = WinHttpConnect(session, host, INTERNET_DEFAULT_HTTPS_PORT, 0);
        HINTERNET request = connect ? WinHttpOpenRequest(connect, L"GET", path, nullptr, WINHTTP_NO_REFERER,
                                                         WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                                    : nullptr;
        if (request && WinHttpSendRequest(request, L"Accept: application/vnd.github+json\r\n", DWORD(-1), nullptr, 0,
                                          0, 0) &&
            WinHttpReceiveResponse(request, nullptr))
        {
            DWORD size = 0;
            while (WinHttpQueryDataAvailable(request, &size) && size)
            {
                std::string chunk(size, '\0');
                DWORD read = 0;
                if (!WinHttpReadData(request, chunk.data(), size, &read) || !read)
                    break;
                body.append(chunk.data(), read);
            }
        }
        if (request)
            WinHttpCloseHandle(request);
        if (connect)
            WinHttpCloseHandle(connect);
        WinHttpCloseHandle(session);
        return body;
    }

    // "0.1.0" -> {0, 1, 0}
    std::vector<int> VersionNumbers(const std::string& v)
    {
        std::vector<int> out;
        int n = -1;
        for (char c : v)
        {
            if (c >= '0' && c <= '9')
                n = (n < 0 ? 0 : n * 10) + (c - '0');
            else if (c == '.' && n >= 0)
            {
                out.push_back(n);
                n = -1;
            }
            else if (n >= 0 || !out.empty())
                break;
        }
        if (n >= 0)
            out.push_back(n);
        return out;
    }

    std::atomic<bool> s_updateAvailable{ false };

    // Setup (built with the launcher) updates and builds. It runs from a copy, since the build replaces the
    // programs in this folder, and the launcher closes so its exe can be replaced.
    bool RunSetup(const std::wstring& more)
    {
        fs::path repo = s_dir.parent_path().parent_path();   // <repo>\\build\\runtime
        fs::path setup = s_dir / L"SCCSetup.exe";
        std::error_code ec;
        wchar_t tmp[MAX_PATH];
        GetTempPathW(MAX_PATH, tmp);
        fs::path copy = fs::path(tmp) / L"SCCSetup-update.exe";
        fs::copy_file(setup, copy, fs::copy_options::overwrite_existing, ec);
        std::wstring root = repo.parent_path().wstring();
        if (root.ends_with(L'\\'))   // "H:\\" would swallow the closing quote
            root += L'\\';
        if (ec || !Start(L"\"" + copy.wstring() + L"\" --update \"" + root + L"\" --repo \"" + repo.filename().wstring() + L"\"" + more, tmp))
        {
            MessageBoxW(s_window, L"Couldn't start Setup.", L"SoulCalibur Collection Launcher", MB_ICONWARNING);
            return false;
        }
        DestroyWindow(s_window);
        return true;
    }
    // Under Proton or Wine, Setup can't build (launcher/wine.h): the build is made on Linux, with
    // tools/build.py in the source folder this launcher was built in. Says how; false.
    bool SayLinuxBuild(const std::wstring& what)
    {
        std::error_code ec;
        fs::path source;
        for (fs::path dir = s_dir; !dir.empty(); dir = dir.parent_path())
        {
            if (fs::exists(dir / L"tools" / L"build.py", ec))
            {
                source = dir;
                break;
            }
            if (dir == dir.parent_path())
                break;
        }
        std::wstring folder = source.empty() ? L"<the source folder>" : scc::wine::LinuxPath(source);
        std::wstring text =
            L"Under Proton, " + what + L" from a Linux terminal (in your distrobox, if you built in one):\n\n    cd \"" +
            folder + L"\"\n    git pull\n    python3 tools/fetch_deps.py\n    python3 tools/build.py\n\nTo add a game, "
            L"give its disc image: python3 tools/build.py --iso <disc.iso>. Close the games first; then start the "
            L"launcher again. The steps are in docs/linux.md there.";
        MessageBoxW(s_window, text.c_str(), L"SoulCalibur Collection Launcher", MB_OK | MB_ICONINFORMATION);
        return false;
    }

    // This is a source folder that Setup can build in, else says what to do.
    bool CanBuildHere(const std::wstring& what)
    {
        if (scc::wine::Running())
            return SayLinuxBuild(what);
        std::error_code ec;
        if (fs::exists(s_dir.parent_path().parent_path() / L".git", ec) && fs::exists(s_dir / L"SCCSetup.exe", ec))
            return true;
        MessageBoxW(s_window,
                    L"This copy can't do that itself (it isn't a built source folder with SCCSetup.exe). Download "
                    L"SCCSetup.exe from the GitHub releases page and run it.",
                    L"SoulCalibur Collection Launcher", MB_ICONINFORMATION);
        ShellExecuteW(s_window, L"open", L"https://github.com/zonehammer/SoulCaliburCollection-Recomp/releases/latest", nullptr,
                      nullptr, SW_SHOWNORMAL);
        return false;
    }

    void UpdateNow()
    {
        if (!CanBuildHere(L"updates are built") ||
            MessageBoxW(s_window,
                        L"Update to the latest version?\n\nThe launcher closes, Setup downloads the new code and "
                        L"rebuilds (a few minutes, longer if the tools have to be downloaded again), then the launcher "
                        L"opens again. Your saves and settings stay. Close the games first.",
                        L"SoulCalibur Collection Launcher", MB_YESNO | MB_ICONQUESTION) != IDYES)
            return;
        SaveSettings();
        RunSetup(L"");
    }

    // The other game, later: its disc image goes to Setup, which adds it to this install.
    void AddGame(const Game& g)
    {
        if (!CanBuildHere(L"games are added") ||
            MessageBoxW(s_window,
                        ((g.files ? L"Finish installing " : L"Add ") + std::wstring(g.name) + L"?\n\n" +
                         (g.files ? L"Its files are here already. " : L"Choose your own disc image (.iso) of it next. ") +
                         L"The launcher closes and Setup builds the game, which takes about 10 to 30 minutes. Then the "
                         L"launcher opens again.")
                            .c_str(),
                        L"SoulCalibur Collection Launcher", MB_YESNO | MB_ICONQUESTION) != IDYES)
            return;
        std::wstring more;
        if (!g.files)
        {
            wchar_t file[MAX_PATH] = {};
            std::wstring title = L"Your disc image of " + std::wstring(g.name);
            OPENFILENAMEW ofn{ sizeof(ofn) };
            ofn.hwndOwner = s_window;
            ofn.lpstrFilter = L"Disc images (*.iso)\0*.iso\0All files\0*.*\0";
            ofn.lpstrFile = file;
            ofn.nMaxFile = MAX_PATH;
            ofn.lpstrTitle = title.c_str();
            ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
            if (!GetOpenFileNameW(&ofn))
                return;
            more = L" --" + std::wstring(g.id) + L" \"" + std::wstring(file) + L"\"";
        }
        SaveSettings();
        RunSetup(more);
    }

    void CheckForUpdates()
    {
        if (s_updateAvailable)
        {
            UpdateNow();
            return;
        }
        SetWindowTextW(Item(kUpdateText), L"Checking...");
        EnableWindow(Item(kCheckUpdates), FALSE);
        std::thread([] {
            std::string json = HttpsGet(L"api.github.com", L"/repos/zonehammer/SoulCaliburCollection-Recomp/releases/latest");
            std::wstring* text = new std::wstring;
            size_t at = json.find("\"tag_name\"");
            size_t q1 = at == std::string::npos ? at : json.find('"', json.find(':', at) + 1);
            size_t q2 = q1 == std::string::npos ? q1 : json.find('"', q1 + 1);
            if (q2 == std::string::npos)
                *text = json.find("\"Not Found\"") != std::string::npos ? L"No release published yet."
                                                                          : L"Couldn't reach GitHub (offline?).";
            else
            {
                std::string tag = json.substr(q1 + 1, q2 - q1 - 1);
                std::vector<int> latest = VersionNumbers(tag), mine = VersionNumbers(SCC_VERSION);
                std::wstring wtag(tag.begin(), tag.end());
                if (latest > mine)
                {
                    *text = L"Version " + wtag + L" is out: press Update now to get it (it rebuilds; 2-30 minutes).";
                    s_updateAvailable = true;
                }
                else
                    *text = L"Up to date (latest release " + wtag + L").";
            }
            PostMessageW(s_window, kUpdateResult, 0, LPARAM(text));
        }).detach();
    }

    // ---- Bug report: each game's log, scc.ini, xenia_gpu.log and system info in a zip ----
    std::wstring RegString(const wchar_t* key, const wchar_t* value)
    {
        wchar_t buf[256] = {};
        DWORD size = sizeof(buf);
        if (RegGetValueW(HKEY_LOCAL_MACHINE, key, value, RRF_RT_REG_SZ, nullptr, buf, &size) == ERROR_SUCCESS)
            return buf;
        return L"?";
    }

    void ReportBug()
    {
        std::error_code ec;
        fs::path dir = s_dir / L"bug-report";
        fs::remove_all(dir, ec);
        fs::create_directories(dir, ec);
        for (const wchar_t* name : { L"sc4.log", L"sc5.log", L"scc.ini", L"xenia_gpu.log", L"profile.txt" })
            if (fs::exists(s_dir / name, ec))
                fs::copy_file(s_dir / name, dir / name, fs::copy_options::overwrite_existing, ec);
        {
            std::wofstream info(dir / L"system.txt");
            info << L"SoulCalibur Collection Recomp " << std::wstring(SCC_VERSION, SCC_VERSION + std::strlen(SCC_VERSION)) << L"\n";
            const wchar_t* nt = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
            info << L"Windows: " << RegString(nt, L"ProductName") << L" " << RegString(nt, L"DisplayVersion")
                 << L" build " << RegString(nt, L"CurrentBuild") << L"\n";
            info << L"CPU: " << RegString(L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString")
                 << L"\n";
            DISPLAY_DEVICEW dev{ sizeof(dev) };
            for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &dev, 0); i++)
                if (dev.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP)
                    info << L"GPU: " << dev.DeviceString << L"\n";
            MEMORYSTATUSEX mem{ sizeof(mem) };
            GlobalMemoryStatusEx(&mem);
            info << L"RAM: " << (mem.ullTotalPhys >> 20) << L" MB\n";
            info << L"Screen: " << GetSystemMetrics(SM_CXSCREEN) << L"x" << GetSystemMetrics(SM_CYSCREEN) << L"\n";
        }
        SYSTEMTIME t;
        GetLocalTime(&t);
        wchar_t name[64];
        std::swprintf(name, 64, L"SCC-bug-report-%04d%02d%02d-%02d%02d.zip", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute);
        fs::path zip = s_dir / name;
        std::wstring cmd = L"powershell -NoProfile -NonInteractive -Command \"Compress-Archive -Force -Path '" +
                           (dir / L"*").wstring() + L"' -DestinationPath '" + zip.wstring() + L"'\"";
        STARTUPINFOW si{ sizeof(si) };
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi{};
        bool ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                                 s_dir.c_str(), &si, &pi);
        if (ok)
        {
            WaitForSingleObject(pi.hProcess, 30000);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
        if (!ok || !fs::exists(zip, ec))
        {
            MessageBoxW(s_window, (L"Couldn't make the zip. The files are in:\n" + dir.wstring()).c_str(),
                        L"SoulCalibur Collection Launcher", MB_ICONWARNING);
            ShellExecuteW(s_window, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            return;
        }
        fs::remove_all(dir, ec);
        std::wstring select = L"/select,\"" + zip.wstring() + L"\"";
        ShellExecuteW(s_window, L"open", L"explorer.exe", select.c_str(), nullptr, SW_SHOWNORMAL);
        if (MessageBoxW(s_window,
                        (std::wstring(L"Saved ") + name +
                         L" (logs, settings and system info - nothing else).\n\nOpen the GitHub issue page to "
                         L"report the bug? Attach the zip and describe what happened.")
                            .c_str(),
                        L"SoulCalibur Collection Launcher", MB_YESNO | MB_ICONINFORMATION) == IDYES)
            ShellExecuteW(s_window, L"open", L"https://github.com/zonehammer/SoulCaliburCollection-Recomp/issues/new", nullptr, nullptr,
                          SW_SHOWNORMAL);
    }

    // ---- Monitor choice (scc.ini monitor = \\.\DISPLAYn; empty = the main display) ----
    std::vector<std::wstring> s_monitors;   // device names, in the combo's order after "Main display"

    void FillMonitors(HWND combo, const std::string& chosen)
    {
        struct Ctx { HWND combo; const std::string* chosen; int sel; };
        Ctx c{ combo, &chosen, 0 };
        SendMessageW(combo, CB_ADDSTRING, 0, LPARAM(L"Main display"));
        s_monitors.clear();
        EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR m, HDC, LPRECT, LPARAM p) -> BOOL {
            auto* c = reinterpret_cast<Ctx*>(p);
            MONITORINFOEXW info{};
            info.cbSize = sizeof(info);
            if (!GetMonitorInfoW(m, &info)) return TRUE;
            DEVMODEW mode{};
            mode.dmSize = sizeof(mode);
            EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode);
            std::wstring name = info.szDevice;
            std::wstring shortName = name.substr(name.find_last_of(L'\\') + 1);   // DISPLAY2
            wchar_t text[160];
            std::swprintf(text, 160, L"%ls: %ldx%ld, %lu Hz%ls", shortName.c_str(), info.rcMonitor.right - info.rcMonitor.left,
                          info.rcMonitor.bottom - info.rcMonitor.top, mode.dmDisplayFrequency,
                          (info.dwFlags & MONITORINFOF_PRIMARY) ? L" (main)" : L"");
            SendMessageW(c->combo, CB_ADDSTRING, 0, LPARAM(text));
            s_monitors.push_back(name);
            std::wstring want(c->chosen->begin(), c->chosen->end());
            if (!want.empty() && _wcsicmp(want.c_str(), name.c_str()) == 0)
                c->sel = int(s_monitors.size());
            return TRUE;
        }, reinterpret_cast<LPARAM>(&c));
        SendMessageW(combo, CB_SETCURSEL, WPARAM(c.sel), 0);
    }

    std::string ChosenMonitor(int sel)
    {
        if (sel <= 0 || size_t(sel) > s_monitors.size()) return {};
        const std::wstring& w = s_monitors[size_t(sel) - 1];
        return std::string(w.begin(), w.end());   // \\.\DISPLAYn: ASCII
    }

    // ---- Small tool windows: achievements, controller test ----
    HWND s_toolWindow = nullptr;

    HWND OpenTool(const wchar_t* cls, const wchar_t* title, int w, int h)
    {
        if (s_toolWindow)
            DestroyWindow(s_toolWindow);
        RECT rc{ 0, 0, S(w), S(h) };
        DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
        AdjustWindowRect(&rc, style, FALSE);
        RECT owner;
        GetWindowRect(s_window, &owner);
        int ww = rc.right - rc.left, hh = rc.bottom - rc.top;
        s_toolWindow = CreateWindowExW(0, cls, title, style, (owner.left + owner.right - ww) / 2,
                                       (owner.top + owner.bottom - hh) / 2, ww, hh, s_window, nullptr,
                                       GetModuleHandleW(nullptr), nullptr);
        scc::theme::DarkTitleBar(s_toolWindow);
        return s_toolWindow;
    }

    std::wstring FromUtf8(const std::string& s)
    {
        if (s.empty()) return {};
        int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
        std::wstring w(size_t(std::max(n, 0)), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
        return w;
    }

    // The game writes <hdd>/achievements_list.txt (tab-separated: id, gamerscore,
    // unlocked, unlock time, secret, name, description).
    void OpenAchievements(const Game& g)
    {
        std::ifstream in(g.hdd / "achievements_list.txt");
        if (!in)
        {
            MessageBoxW(s_window, (L"No achievements list yet: start " + std::wstring(g.name) + L" once and it is written.").c_str(), L"SoulCalibur Collection Launcher",
                        MB_ICONINFORMATION);
            return;
        }
        struct Row { std::wstring name, desc, when; int points; bool unlocked; };
        std::vector<Row> rows;
        int got = 0, total = 0, pts = 0, totalPts = 0;
        std::string line;
        while (std::getline(in, line))
        {
            if (line.empty() || line[0] == '#') continue;
            std::vector<std::string> f;
            size_t a = 0;
            for (size_t b; (b = line.find('\t', a)) != std::string::npos; a = b + 1)
                f.push_back(line.substr(a, b - a));
            f.push_back(line.substr(a));
            if (f.size() < 7) continue;
            Row r;
            r.points = std::atoi(f[1].c_str());
            r.unlocked = f[2] == "1";
            r.name = FromUtf8(f[5]);
            r.desc = FromUtf8(f[6]);
            if (!f[6].empty() && f[6].back() == '\r') r.desc.pop_back();
            unsigned long long t = std::strtoull(f[3].c_str(), nullptr, 10);
            if (r.unlocked && t)
            {
                // A FILETIME (100 ns since 1601) or a Unix time.
                FILETIME ft;
                ULARGE_INTEGER u;
                u.QuadPart = t > 100000000000ull ? t : t * 10000000ull + 116444736000000000ull;
                ft.dwLowDateTime = u.LowPart;
                ft.dwHighDateTime = u.HighPart;
                SYSTEMTIME st, local;
                FileTimeToSystemTime(&ft, &st);
                SystemTimeToTzSpecificLocalTime(nullptr, &st, &local);
                wchar_t d[64];
                std::swprintf(d, 64, L"%04d-%02d-%02d", local.wYear, local.wMonth, local.wDay);
                r.when = d;
            }
            else if (r.unlocked)
                r.when = L"yes";
            total++;
            totalPts += r.points;
            if (r.unlocked) { got++; pts += r.points; }
            rows.push_back(std::move(r));
        }
        std::stable_sort(rows.begin(), rows.end(), [](const Row& x, const Row& y) { return x.unlocked > y.unlocked; });
        wchar_t title[128];
        std::swprintf(title, 128, L"%ls achievements: %d of %d, %d of %d G", g.name, got, total, pts, totalPts);
        HWND w = OpenTool(L"SCCLauncherTool", title, 640, 420);
        HWND list = CreateWindowExW(0, WC_LISTVIEWW, L"", WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_NOSORTHEADER,
                                    S(8), S(8), S(624), S(404), w, nullptr, GetModuleHandleW(nullptr), nullptr);
        SendMessageW(list, WM_SETFONT, WPARAM(s_font), TRUE);
        ListView_SetExtendedListViewStyle(list, LVS_EX_FULLROWSELECT);
        scc::theme::Style(list);
        const struct { const wchar_t* name; int width; } cols[] = {
            { L"Achievement", 170 }, { L"Description", 300 }, { L"G", 40 }, { L"Unlocked", 90 },
        };
        for (int i = 0; i < 4; i++)
        {
            LVCOLUMNW c{};
            c.mask = LVCF_TEXT | LVCF_WIDTH;
            c.pszText = const_cast<wchar_t*>(cols[i].name);
            c.cx = S(cols[i].width);
            ListView_InsertColumn(list, i, &c);
        }
        for (size_t i = 0; i < rows.size(); i++)
        {
            LVITEMW item{};
            item.mask = LVIF_TEXT;
            item.iItem = int(i);
            item.pszText = rows[i].name.data();
            ListView_InsertItem(list, &item);
            ListView_SetItemText(list, int(i), 1, rows[i].desc.data());
            std::wstring p = std::to_wstring(rows[i].points);
            ListView_SetItemText(list, int(i), 2, p.data());
            ListView_SetItemText(list, int(i), 3, rows[i].when.data());
        }
        ShowWindow(w, SW_SHOW);
    }

    // Controller test: XInput pads (Xbox and compatible) and other game
    // controllers (DirectInput / WinMM: PlayStation pads and the like), live.
    typedef DWORD(WINAPI* XInputGetStateFn)(DWORD, XINPUT_STATE*);
    XInputGetStateFn s_xinput = nullptr;
    constexpr UINT_PTR kPadTimer = 1;
    constexpr int kPadText = 900;

    std::wstring PadReport()
    {
        std::wstring out;
        bool any = false;
        if (s_xinput)
            for (DWORD i = 0; i < 4; i++)
            {
                XINPUT_STATE st{};
                if (s_xinput(i, &st) != ERROR_SUCCESS) continue;
                any = true;
                const XINPUT_GAMEPAD& g = st.Gamepad;
                static const struct { WORD bit; const wchar_t* name; } buttons[] = {
                    { XINPUT_GAMEPAD_A, L"A" }, { XINPUT_GAMEPAD_B, L"B" }, { XINPUT_GAMEPAD_X, L"X" },
                    { XINPUT_GAMEPAD_Y, L"Y" }, { XINPUT_GAMEPAD_LEFT_SHOULDER, L"LB" },
                    { XINPUT_GAMEPAD_RIGHT_SHOULDER, L"RB" }, { XINPUT_GAMEPAD_BACK, L"Back" },
                    { XINPUT_GAMEPAD_START, L"Start" }, { XINPUT_GAMEPAD_LEFT_THUMB, L"L-stick" },
                    { XINPUT_GAMEPAD_RIGHT_THUMB, L"R-stick" }, { XINPUT_GAMEPAD_DPAD_UP, L"Up" },
                    { XINPUT_GAMEPAD_DPAD_DOWN, L"Down" }, { XINPUT_GAMEPAD_DPAD_LEFT, L"Left" },
                    { XINPUT_GAMEPAD_DPAD_RIGHT, L"Right" },
                };
                std::wstring pressed;
                for (auto& b : buttons)
                    if (g.wButtons & b.bit) pressed += std::wstring(pressed.empty() ? L"" : L" ") + b.name;
                wchar_t line[400];
                std::swprintf(line, 400,
                              L"Controller %lu\r\n   Left stick %+5.2f %+5.2f    Right stick %+5.2f %+5.2f\r\n"
                              L"   Triggers  LT %3d%%  RT %3d%%\r\n   Buttons: %ls\r\n\r\n",
                              i + 1, g.sThumbLX / 32767.0, g.sThumbLY / 32767.0, g.sThumbRX / 32767.0,
                              g.sThumbRY / 32767.0, g.bLeftTrigger * 100 / 255, g.bRightTrigger * 100 / 255,
                              pressed.empty() ? L"-" : pressed.c_str());
                out += line;
            }
        // Other controllers (WinMM also lists XInput pads: skip ones with the XInput name).
        UINT n = joyGetNumDevs();
        for (UINT i = 0; i < n && i < 16; i++)
        {
            JOYINFOEX ji{ sizeof(ji) };
            ji.dwFlags = JOY_RETURNALL;
            if (joyGetPosEx(i, &ji) != JOYERR_NOERROR) continue;
            JOYCAPSW caps{};
            joyGetDevCapsW(i, &caps, sizeof(caps));
            std::wstring name = caps.szPname;
            if (name.find(L"XINPUT") != std::wstring::npos || name.find(L"Xbox") != std::wstring::npos) continue;
            any = true;
            std::wstring pressed;
            for (int b = 0; b < 32; b++)
                if (ji.dwButtons & (1u << b)) pressed += (pressed.empty() ? L"" : L" ") + std::to_wstring(b + 1);
            auto axis = [](DWORD v, UINT lo, UINT hi) { return hi > lo ? (int(v) - int(lo)) * 2.0 / (hi - lo) - 1.0 : 0.0; };
            wchar_t line[400];
            std::swprintf(line, 400,
                          L"%ls (game controller %u)\r\n   Axes X %+5.2f  Y %+5.2f  Z %+5.2f  R %+5.2f\r\n"
                          L"   Buttons: %ls\r\n\r\n",
                          name.empty() ? L"Controller" : name.c_str(), i + 1, axis(ji.dwXpos, caps.wXmin, caps.wXmax),
                          axis(ji.dwYpos, caps.wYmin, caps.wYmax), axis(ji.dwZpos, caps.wZmin, caps.wZmax),
                          axis(ji.dwRpos, caps.wRmin, caps.wRmax), pressed.empty() ? L"-" : pressed.c_str());
            out += line;
        }
        if (!any)
            out = L"No controller found. Connect one (USB or Bluetooth) - it shows up here within a second.";
        else
            out += L"The game reads PlayStation and other controllers through SDL, with the A B X Y layout.";
        return out;
    }

    LRESULT CALLBACK ToolProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        switch (msg)
        {
        case WM_TIMER:
            if (wp == kPadTimer)
            {
                std::wstring text = PadReport();
                wchar_t old[2048] = {};
                GetDlgItemTextW(hwnd, kPadText, old, 2048);
                if (text != old)
                    SetDlgItemTextW(hwnd, kPadText, text.c_str());
            }
            return 0;
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN:
        case WM_CTLCOLORLISTBOX:
        case WM_CTLCOLOREDIT:
        {
            LRESULT r = 0;
            scc::theme::CtlColor(msg, wp, lp, r);
            return r;
        }
        case WM_NOTIFY:
        {
            LRESULT r = 0;
            if (scc::theme::Notify(lp, r))
                return r;
            break;
        }
        case WM_DESTROY:
            KillTimer(hwnd, kPadTimer);
            if (hwnd == s_toolWindow) s_toolWindow = nullptr;
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    void OpenPadTest()
    {
        if (!s_xinput)
            if (HMODULE x = LoadLibraryW(L"xinput1_4.dll"); x || (x = LoadLibraryW(L"xinput9_1_0.dll")))
                s_xinput = reinterpret_cast<XInputGetStateFn>(reinterpret_cast<void*>(GetProcAddress(x, "XInputGetState")));
        HWND w = OpenTool(L"SCCLauncherTool", L"Controller test", 460, 300);
        HWND t = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFT, S(12), S(10), S(436), S(280), w,
                                 reinterpret_cast<HMENU>(intptr_t(kPadText)), GetModuleHandleW(nullptr), nullptr);
        HFONT mono = CreateFontW(-S(13), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY,
                                 FIXED_PITCH, L"Consolas");
        SendMessageW(t, WM_SETFONT, WPARAM(mono), TRUE);
        SetWindowTextW(t, PadReport().c_str());
        SetTimer(w, kPadTimer, 50, nullptr);
        ShowWindow(w, SW_SHOW);
    }

    void BuildControls()
    {
        const Ini& ini = s_ini;
        auto clampIni = [&](const char* key, int def, int lo, int hi) {
            return std::min(std::max(ini.Get(key, def), lo), hi);
        };
        using scc::ui::Kind;
        AddSection(L"Play", L"Two games, one set of settings. Each has its own saves and achievements.");

        AddSection(L"General", L"Language, button pictures and saves, for both games.");
        Combo(kLanguage, L"Language", { L"Automatic (Windows)", L"English", L"Japanese", L"Deutsch", L"Fran\u00E7ais", L"Espa\u00F1ol", L"Italiano", L"Korean" }, clampIni("language", 0, 0, 7),
              L"Text in the menus and subtitles. A game whose disc lacks the language shows English.");
        Combo(kPrompts, L"Button pictures", { L"Automatic", L"A B X Y", L"PlayStation", L"Keyboard" }, clampIni("button_prompts", 0, 0, 3),
              L"The buttons shown in the games and the F1 menu. Automatic follows what you play with.");
        Check(kShowFps, L"FPS counter", ini.Get("show_fps", 0) != 0, L"Shows the frame rate while you play.");
        Check(kSkipIntro, L"Skip the startup logos", ini.Get("skip_intro", 1) != 0, L"Straight to the title screen once a game has loaded.");
        Check(kPopups, L"Achievement pop-ups", ini.Get("achievement_popups", 1) != 0, L"Shows a pop-up when you unlock an achievement.");
        Check(kSaveBackups, L"Back up saves at start", ini.Get("save_backups", 1) != 0,
              L"Each start copies that game's saves and achievements to its save-backups folder; the last 10 are kept.");
        Button(kSaves, L"Saves", L"Manage", L"Open the saves' folder, back them up, or import them from a backup, Xenia or another PC.");
        Button(kClearShaders, L"Clean up", L"Choose", L"Free up disk space, or clear the shader cache.");
        Button(kAddDlc, L"DLC", L"Add", L"Installs your own downloadable content for either game, from the package files on your console's drive.");

        AddSection(L"Display", L"Window, resolution, the picture's shape and V-Sync.");
        FillMonitors(AddRow(Kind::List, kMonitor, L"Monitor", L"The screen the games open on."), ini.GetString("monitor", ""));
        Check(kFullscreen, L"Fullscreen", ini.Get("fullscreen", 0) != 0, L"Fills the screen. F11 does the same in a game.");
        Combo(kResolution, L"Resolution", { L"720p (original)", L"1440p", L"2160p (4K)" }, clampIni("resolution_scale", 1, 1, 3) - 1,
              L"The games render at this resolution.");
        Combo(kUltrawide, L"Picture shape", { L"16:9 (original)", L"Automatic", L"21:9", L"32:9" }, clampIni("ultrawide", 1, 0, 3),
              L"Fights show more at the sides on wider screens. The health bars and menus stay in the middle.");
        Check(kVsync, L"V-Sync", ini.Get("vsync", 0) != 0, L"No tearing. Turn off for G-Sync / FreeSync.");

        AddSection(L"Graphics", L"Anti-aliasing, scaling and the colours of the picture.");
        Combo(kAntialiasing, L"Anti-aliasing", { L"Off", L"FXAA", L"FXAA (extreme)", L"SMAA (sharper)" }, clampIni("antialiasing", 0, 0, 3),
              L"Smooths jagged edges. SMAA keeps the picture sharpest.");
        Combo(kFilter, L"Scaling", { L"Bilinear", L"AMD CAS (sharpen)", L"AMD FSR (upscale)", L"NVIDIA NIS (upscale)" }, clampIni("filter", 0, 0, 3),
              L"How the image is scaled to the window or screen.");
        Slider(kSharpness, L"NIS sharpness", 0, 100, ini.Get("sharpness", 50), L"%", L"How much NVIDIA NIS sharpens the picture. Only used with that scaling.");
        Slider(kBrightness, L"Brightness", -50, 50, clampIni("brightness", 0, -50, 50), L"", L"0 is the games' own.");
        Slider(kContrast, L"Contrast", 50, 150, clampIni("contrast", 100, 50, 150), L"%", L"100% is the games' own.");
        Slider(kGamma, L"Gamma", 50, 150, clampIni("gamma", 100, 50, 150), L"%", L"100% is the games' own.");
        Slider(kSaturation, L"Colour", 0, 200, clampIni("saturation", 100, 0, 200), L"%", L"100% is the games' own. 0% is black and white.");
        Check(kAniso, L"16x texture filtering", ini.Get("anisotropic_filtering", 1) != 0, L"Sharper floors and walls seen at an angle; costs very little.");

        AddSection(L"Effects", L"The games' own glow, and looks laid over the picture.");
        Slider(kBloom, L"Glow", 0, 100, clampIni("bloom", 100, 0, 100), L"%", L"The glow round bright things. 100% is the games' own.");
        Combo(kScreenFilter, L"Screen filter", { L"Off", L"Film Grit (film grain)", L"Cold Front (drained, red kept)", L"Comic Ink", L"Arcade (CRT)",
                                                 L"Vivid (rich colour)" }, FilterIndex(clampIni("screen_filter", 0, 0, 9)),
              L"A look laid over the final picture.");
        Slider(kFilterStrength, L"Filter strength", 0, 100, clampIni("screen_filter_strength", 100, 0, 100), L"%", L"How strong the screen filter is.");

        AddSection(L"Performance", L"Shader loading. Both games run at 60 FPS, the speed they were made for.");
        Check(kShaderCache, L"Shader cache", ini.Get("shader_cache", 1) != 0, L"Keeps shaders between runs: less stutter after the first time.");
        Check(kAsyncShaders, L"Don't wait for shaders", ini.Get("async_shaders", 1) != 0,
              L"Less stutter the first time something is drawn; an object may appear a moment late instead.");
        Check(kShaderPreload, L"Build shaders first", ini.Get("shader_preload", 0) != 0, L"Builds all cached shaders before the game starts. Slower to start, smoother to play.");

        AddSection(L"Controls", L"Controllers, the keyboard, and who plays player 2.");
        Combo(kPlayerTwo, L"Player 2 on this PC", { L"Nobody", L"The second controller", L"The keyboard" }, clampIni("player_two", 1, 0, 2),
              L"Nobody: every controller plays as player 1. The keyboard: player 1 has a controller, player 2 the keys.");
        Check(kVibration, L"Vibration", ini.Get("vibration", 1) != 0, L"Controller rumble.");
        Slider(kDeadLeft, L"Left stick dead zone", 0, 50, clampIni("stick_deadzone_left", 0, 0, 50), L"%", L"Turn it up if your fighter moves by themselves. 0 is the games' own.");
        Slider(kDeadRight, L"Right stick dead zone", 0, 50, clampIni("stick_deadzone_right", 0, 0, 50), L"%", L"The same for the right stick. 0 is the games' own.");
        Button(kKeyboard, L"Key bindings", L"Change", L"Which key does what.");
        Button(kPadTest, L"Controller test", L"Open", L"Shows what the games see from your controllers.");

        // Cheats (sc_cheats.cpp, as the F1 menu's Cheats page).
        AddSection(L"Cheats", L"All off unless you turn them on. They work at once, in the middle of a fight too.");
        Check(kCheatGod, L"No damage", ini.Get("god_mode", 0) != 0, L"Player 1 loses no health.");
        Check(kCheatOneHit, L"One-hit K.O.", ini.Get("one_hit_kills", 0) != 0, L"Any hit of player 1's wins the round.");
        Check(kCheatClock, L"Stop the clock", ini.Get("stop_clock", 0) != 0, L"A round never runs out of time.");

        AddSection(L"Help", L"Updates, bug reports and your achievements.");
        Button(kCheckUpdates, L"Updates", L"Check", L"Looks for a new release on GitHub.");
        Button(kReportBug, L"Report a bug", L"Open", L"Gathers the logs and opens the bug report page.");
        Button(kAchievements, L"Achievements", L"Show", L"What you have unlocked so far.");

        for (int i = 0; i < 2; i++)
        {
            HWND play = scc::ui::Make(s_window, Kind::Play, kPlay4 + i, s_games[i].name, 0, 0, 10, 10);
            scc::ui::Data(play)->game = i;
            scc::ui::Data(play)->small_ = s_games[i].shortName;
        }
        scc::ui::Make(s_window, Kind::Foot, kHandheld, L"Handheld preset", 60, 962, 270, 48,
                      L"For handheld PCs (Ryzen Z1 Extreme and similar): 720p upscaled with AMD FSR, FXAA, V-Sync on, shaders built before play.");
        scc::ui::Make(s_window, Kind::Help, kHelp, L"", scc::ui::kHelpX, scc::ui::kHelpY, scc::ui::kHelpW, scc::ui::kHelpH);
        scc::ui::Make(s_window, Kind::Note, kUpdateText, L"", 420, 1030, 900, 30);
        scc::ui::Make(s_window, Kind::Note, kStatus, L"", 420, 996, 900, 30);
        for (const Section& section : s_sections)
            if (!section.rows.empty())
                Tighten(section.rows);
        PlaceTabs();
        for (int i = int(s_sections.size()); i-- > 0;)   // the sections come first for Tab and the arrow keys
            SetWindowPos(Item(kTabFirst + i), HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        UpdateStatus();
        ShowSection(0);
    }

    // The controller (pad.h): what this window does with the buttons.
    void StartPad()
    {
        launcher_pad::Host pad;
        pad.window = s_window;
        pad.testText = kPadText;
        pad.tabEnter = VK_DOWN;
        pad.lit = [] { return scc::ui::s_lit; };
        pad.tab = [] { return Item(kTabFirst + s_section); };
        pad.section = [](int by) {
            const int count = int(s_sections.size());
            ShowSection((s_section + by + count) % count);
            SetFocus(Item(kTabFirst + s_section));
        };
        pad.play = [] {
            PostMessageW(s_window, WM_COMMAND, WPARAM(kPlay4 + GameToPlay()), 0);
        };
        pad.menuAt = [] {
            HWND row = GetFocus();
            const bool ours = row && GetParent(row) == s_window;
            scc::ui::RowData* d = ours ? scc::ui::Data(row) : nullptr;
            return d && d->kind == scc::ui::Kind::List ? d->value : 0;
        };
        pad.changed = [](bool connected, bool playstation) {
            s_padGuide = launcher_pad::Guide(connected, playstation);
            UpdateStatus();
        };
        launcher_pad::Start(std::move(pad));
    }

    LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        switch (msg)
        {
        case WM_COMMAND:
            switch (LOWORD(wp))
            {
            case kPlay4: Play(0); return 0;
            case kPlay5: Play(1); return 0;
            case kTabFirst ... kTabFirst + 15: ShowSection(LOWORD(wp) - kTabFirst); return 0;
            case kHandheld:
                // Handheld PCs (Ryzen Z1 Extreme class): 720p + FSR, FXAA, shaders built first.
                SendMessageW(Item(kResolution), CB_SETCURSEL, 0, 0);
                SendMessageW(Item(kFilter), CB_SETCURSEL, 2, 0);
                SendMessageW(Item(kAntialiasing), CB_SETCURSEL, 1, 0);
                SendMessageW(Item(kAsyncShaders), BM_SETCHECK, BST_CHECKED, 0);
                SendMessageW(Item(kShaderPreload), BM_SETCHECK, BST_CHECKED, 0);
                SendMessageW(Item(kShaderCache), BM_SETCHECK, BST_CHECKED, 0);
                SendMessageW(Item(kVsync), BM_SETCHECK, BST_CHECKED, 0);   // even frame pacing on 120 Hz screens
                s_ini.Set("gpu_wait", 1);
                SaveSettings();
                MessageBoxW(s_window, L"Handheld settings applied: 720p upscaled with AMD FSR, FXAA, V-Sync on "
                                                  L"(even frame pacing on 60 and 120 Hz screens), shaders built before play.",
                            L"Handheld preset", MB_OK | MB_ICONINFORMATION);
                return 0;
            case kSaves:
                switch (ButtonMenu(kSaves, { { kMenuOpenSaves, L"Open the saves folder" },
                                             { 0, nullptr },
                                             { kMenuBackup, L"Back up saves and achievements..." },
                                             { kMenuImportZip, L"Import saves from a backup (.zip)..." },
                                             { kMenuImportFolder, L"Import saves from a folder (Xenia, another PC)..." } }))
                {
                case kMenuOpenSaves: OpenSaves(); break;
                case kMenuBackup: BackupSaves(); break;
                case kMenuImportZip: ImportSaves(true); break;
                case kMenuImportFolder: ImportSaves(false); break;
                }
                return 0;
            case kClearShaders:
                switch (ButtonMenu(kClearShaders, { { kMenuFreeSpace, L"Free up disk space..." },
                                                    { kMenuClearShaders, L"Clear the shader cache..." } }))
                {
                case kMenuFreeSpace: FreeSpace(); break;
                case kMenuClearShaders: ClearShaders(); break;
                }
                return 0;
            case kAddDlc: AddDlc(); return 0;
            case kKeyboard: OpenKeys(); return 0;
            case kCheckUpdates: CheckForUpdates(); return 0;
            case kReportBug: ReportBug(); return 0;
            case kPadTest: OpenPadTest(); return 0;
            case kAchievements:
                switch (ButtonMenu(kAchievements, { { 1, L"SoulCalibur IV" }, { 2, L"SoulCalibur V" } }))
                {
                case 1: OpenAchievements(s_games[0]); break;
                case 2: OpenAchievements(s_games[1]); break;
                }
                return 0;
            case IDCANCEL: DestroyWindow(hwnd); return 0;
            }
            break;
        case WM_MEASUREITEM:
        case WM_DRAWITEM:
            if (scc::ui::MenuMessage(msg, lp))
                return TRUE;
            break;
        case WM_ERASEBKGND: return 1;
        case WM_PAINT:
        {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            if (scc::ui::s_wall)
                BitBlt(dc, 0, 0, scc::ui::s_wall->w, scc::ui::s_wall->h, scc::ui::s_wall->dc, 0, 0, SRCCOPY);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case kUpdateResult:
        {
            std::unique_ptr<std::wstring> text(reinterpret_cast<std::wstring*>(lp));
            SetWindowTextW(Item(kUpdateText), text->c_str());
            EnableWindow(Item(kCheckUpdates), TRUE);
            if (s_updateAvailable)
                {
                scc::ui::Data(Item(kCheckUpdates))->button = L"Update now";
                InvalidateRect(Item(kCheckUpdates), nullptr, FALSE);
            }
            return 0;
        }
        case WM_CLOSE:
            SaveSettings();   // keep changes even without playing
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show)
{
    SetProcessDPIAware();
    INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_STANDARD_CLASSES | ICC_BAR_CLASSES | ICC_LISTVIEW_CLASSES };
    InitCommonControlsEx(&icc);

    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    s_dir = fs::path(self).parent_path();
    s_iniPath = s_dir / "scc.ini";
    FindGames();
    // First start (no scc.ini yet): resolution and anti-aliasing to suit the
    // graphics card, rather than the same for every PC.
    std::wstring firstStartNote;
    if (!fs::exists(s_iniPath))
    {
        scc::gpu_info::Info gpu = scc::gpu_info::Query();
        scc::gpu_info::Recommended r = scc::gpu_info::Recommend(gpu);
        s_ini.Set("resolution_scale", r.scale);
        s_ini.Set("antialiasing", r.aa);
        s_ini.Set("filter", r.filter);
        if (gpu.found)
            firstStartNote = L"Settings picked for " + Wide(gpu.name) + L" (" + Wide(r.tier) +
                             L"); change them here any time.";
    }
    s_ini.Load(s_iniPath);

    // The smaller windows need up to 640 x 490 at 100%.
    const scc::theme::Screen screen = scc::theme::FitScreen(640, 490);
    s_scale = screen.fit;
    s_font = screen.font;

    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = WndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = scc::theme::BgBrush();
    wc.lpszClassName = L"SCCLauncher";
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
    RegisterClassExW(&wc);
    WNDCLASSEXW kc = wc;
    kc.lpfnWndProc = KeysProc;
    kc.lpszClassName = L"SCCLauncherKeys";
    RegisterClassExW(&kc);
    WNDCLASSEXW tc = wc;
    tc.lpfnWndProc = ToolProc;
    tc.lpszClassName = L"SCCLauncherTool";
    RegisterClassExW(&tc);

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    scc::ui::Register(instance);
    // 1080 x 608 at 100%; smaller on screens too short for it.
    scc::ui::s_k = float(std::min({ 0.5625 * screen.scale, screen.h / 1080.0, screen.w / 1920.0 }));
    PaintBackground();
    RECT rc{ 0, 0, scc::ui::K(1920), scc::ui::K(1080) };
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    AdjustWindowRect(&rc, style, FALSE);
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    std::wstring title = L"SoulCalibur Collection Recompiled " + std::wstring(SCC_VERSION_SHOWN, SCC_VERSION_SHOWN + std::strlen(SCC_VERSION_SHOWN));
    s_window = CreateWindowExW(0, wc.lpszClassName, title.c_str(), style,
                               (GetSystemMetrics(SM_CXSCREEN) - w) / 2, (GetSystemMetrics(SM_CYSCREEN) - h) / 2, w, h,
                               nullptr, nullptr, instance, nullptr);
    scc::theme::DarkTitleBar(s_window);
    s_parent = s_window;
    BuildControls();
    if (!firstStartNote.empty())
        SetWindowTextW(Item(kUpdateText), firstStartNote.c_str());
    ShowWindow(s_window, show);
    SetFocus(Item(kPlay4 + GameToPlay()));

    // --snapshot <file.png>: save a picture of the window and exit (CI checks the look).
    {
        int argc = 0;
        wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        for (int i = 1; argv && i + 1 < argc; i++)
            if (!wcscmp(argv[i], L"--snapshot"))
            {
                if (i + 2 < argc)   // --snapshot <file.png> <section>
                    ShowSection(_wtoi(argv[i + 2]));
                if (i + 3 < argc && size_t(_wtoi(argv[i + 3])) < s_sections[size_t(s_section)].rows.size())   // ... <chosen row>
                    scc::ui::Light(s_sections[size_t(s_section)].rows[size_t(_wtoi(argv[i + 3]))]);
                UpdateWindow(s_window);
                MSG pending;
                for (int n = 0; n < 50 && PeekMessageW(&pending, nullptr, 0, 0, PM_REMOVE); n++)
                {
                    TranslateMessage(&pending);
                    DispatchMessageW(&pending);
                }
                int code = scc::theme::SaveSnapshot(s_window, argv[i + 1]) ? 0 : 1;
                LocalFree(argv);
                return code;
            }
        LocalFree(argv);
    }

    StartPad();
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0))
    {
        if (!(s_keysWindow && IsDialogMessageW(s_keysWindow, &msg)) && !IsDialogMessageW(s_window, &msg))
        {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    launcher_pad::Stop();
    return 0;
}
