// SoulCalibur Collection Setup: one window that turns your disc images of SoulCalibur IV and V into a
// playable build. One disc is enough: each game is installed without the other, and the second can be
// added later (run Setup again, or choose the game in the launcher).
//
// Pick the ISOs (or already extracted disc folders) and a folder, press Install. Setup then
//   1. gets the tools: Git, CMake, Ninja, Clang (llvm-mingw) and Python - the
//      ones already installed are used, the rest are downloaded (latest
//      releases, from GitHub and nuget.org) into <folder>\tools,
//   2. clones (or updates) github.com/zonehammer/SoulCaliburCollection-Recomp into <folder>\scc-recomp
//      and checks out the latest release,
//   3. runs tools\build.py --iso <ISO or folder> there, --iso once for each new disc (extract or copy,
//      recompile, build),
//   4. adds a desktop shortcut to the launcher, and if asked, deletes what only
//      the build needed (launcher/maintenance.h) and the disc images.
// Running it again updates and rebuilds (a disc is only needed the first time).
// The launcher runs it as: SCCSetup.exe --update <folder> --repo <name of the copy in it>
// [--sc4 <disc>] [--sc5 <disc>], for its Update button and for adding a game.
//
// Without a window, for scripted installs (nothing changes when these aren't given):
//   --prepare --game=<ISO or extracted folder> [--game=<the other game's>] --out <folder>
//       the same install, no window and no questions: prints "progress 0.42 Text"
//       lines, builds this Setup's own release (not the latest), and exits 0 when the
//       games are built (or already were, for this version), else 1 with the reason last.
//   --play <folder> [sc4 | sc5] [arguments...]
//       starts that game (the arguments go to it) and returns its exit code; 3 if it
//       isn't built. Without sc4 or sc5: the one that is there, or the launcher if both are.
//
// Setup itself contains nothing from the game, so it can be shared; the build
// it makes can't (it contains code translated from the player's disc).
#ifndef UNICODE
#define UNICODE
#endif
#define NOMINMAX
#include "scc_version.h"
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <winhttp.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <regex>
#include <string>
#include <thread>
#include <vector>

#include "maintenance.h"
#include "theme.h"
#include "wine.h"

namespace fs = std::filesystem;

namespace
{
    constexpr wchar_t kTitle[] = L"SoulCalibur Collection Recompiled Setup";
    constexpr char kRepoUrl[] = "https://github.com/zonehammer/SoulCaliburCollection-Recomp.git";

    enum
    {
        kIso = 100, kIso5, kIsoBrowse, kIsoBrowse5, kDir, kDirBrowse, kInstall, kStatus, kProgress, kLog, kShortcut, kPlay,
        kFromIso, kFromFolder, kCleanup, kDeleteIso, kDetails, kSourceGroup, kSourceNote, kFree
    };

    // The two games. A disc for one that is there already isn't needed.
    struct Game { const wchar_t *name, *id, *exe; int field, browse, room; };   // room: GB, extracted
    const Game kGames[2] = { { L"SoulCalibur IV", L"sc4", L"SC4Recomp.exe", kIso, kIsoBrowse, 5 },
                             { L"SoulCalibur V", L"sc5", L"SC5Recomp.exe", kIso5, kIsoBrowse5, 8 } };
    std::wstring s_repoName = L"scc-recomp";   // --repo: the copy the launcher runs from
    fs::path RepoOf(const fs::path& root) { return root / s_repoName; }
    bool HaveGame(const fs::path& repo, int i)
    {
        std::error_code ec;
        return fs::exists(repo / L"game" / kGames[i].id / L"extracted" / L"default.xex", ec);
    }

    HWND s_window;
    HFONT s_font, s_titleFont;
    bool s_updateMode = false;          // --update: started by the launcher's Update button
    bool s_headless = false;            // --prepare: no window, progress lines on stdout
    HANDLE s_stdout = INVALID_HANDLE_VALUE;
    double s_stageBase = 0, s_stageSpan = 0, s_shown = -1;   // --prepare's progress (0-1)
    std::wstring s_stageText;
    bool s_showLog = false;
    std::thread s_worker;
    std::atomic<bool> s_busy{ false }, s_cancel{ false };
    HANDLE s_job;                       // the running tool (kill on cancel)
    std::mutex s_logLock;
    std::ofstream s_logFile;
    fs::path s_installed;               // the launcher, once built

    constexpr UINT WM_APP_LOG = WM_APP + 1, WM_APP_STATUS = WM_APP + 2, WM_APP_PROGRESS = WM_APP + 3,
                   WM_APP_DONE = WM_APP + 4;

    HWND Item(int id) { return GetDlgItem(s_window, id); }

    std::wstring Widen(const std::string& s)
    {
        if (s.empty()) return {};
        int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), int(s.size()), nullptr, 0);
        if (n <= 0)   // not UTF-8 (console output in the ANSI code page)
        {
            n = MultiByteToWideChar(CP_ACP, 0, s.data(), int(s.size()), nullptr, 0);
            std::wstring w(n, L'\0');
            MultiByteToWideChar(CP_ACP, 0, s.data(), int(s.size()), w.data(), n);
            return w;
        }
        std::wstring w(n, L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
        return w;
    }

    std::string Narrow(const std::wstring& w)
    {
        if (w.empty()) return {};
        int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
        std::string s(n, '\0');
        WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
        return s;
    }

    // ---- Messages to the window (from the worker) ----

    // --prepare: a line to stdout (UTF-8).
    void Print(const std::wstring& line)
    {
        if (s_stdout == INVALID_HANDLE_VALUE || !s_stdout)
            return;
        std::string text = Narrow(line) + "\n";
        DWORD written;
        WriteFile(s_stdout, text.data(), DWORD(text.size()), &written, nullptr);
    }

    // --prepare: "progress <0-1> <text>", never going backwards.
    void PrintProgress(double withinStage)
    {
        double p = std::clamp(s_stageBase + s_stageSpan * std::clamp(withinStage, 0.0, 1.0), 0.0, 1.0);
        if (p < s_shown + 0.005 && withinStage > 0)
            return;
        s_shown = std::max(s_shown, p);
        wchar_t text[32];
        std::swprintf(text, 32, L"progress %.3f ", s_shown);
        Print(text + s_stageText);
    }

    // --prepare: the part of the whole a stage covers.
    void Stage(double base, double span) { s_stageBase = base; s_stageSpan = span; }

    void Post(UINT msg, const std::wstring& text, WPARAM w = 0)
    {
        if (s_headless)
        {
            if (msg == WM_APP_LOG)
                Print(text);
            else if (msg == WM_APP_STATUS)
            {
                s_stageText = text;
                PrintProgress(0);
            }
            return;
        }
        PostMessageW(s_window, msg, w, reinterpret_cast<LPARAM>(new std::wstring(text)));
    }

    void Log(const std::wstring& line)
    {
        {
            std::lock_guard lock(s_logLock);
            if (s_logFile)
                s_logFile << Narrow(line) << "\n" << std::flush;
        }
        Post(WM_APP_LOG, line);
    }
    void Status(const std::wstring& s) { Log(L"== " + s); Post(WM_APP_STATUS, s); }
    void Progress(int percent)   // -1 = busy
    {
        if (s_headless)
        {
            if (percent >= 0)
                PrintProgress(percent / 100.0);
            return;
        }
        PostMessageW(s_window, WM_APP_PROGRESS, WPARAM(percent), 0);
    }

    struct Failed { std::wstring why; };
    [[noreturn]] void Fail(const std::wstring& why) { throw Failed{ why }; }
    void CheckCancel() { if (s_cancel) Fail(L"Cancelled."); }

    // ---- HTTP ----

    // GET a URL (redirects followed); to a string, or to a file with progress.
    bool Get(const std::wstring& url, std::string* body, const fs::path* file, const wchar_t* what = nullptr)
    {
        URL_COMPONENTS uc{ sizeof(uc) };
        wchar_t host[256] = {}, path[2048] = {};
        uc.lpszHostName = host; uc.dwHostNameLength = 256;
        uc.lpszUrlPath = path; uc.dwUrlPathLength = 2048;
        wchar_t extra[2048] = {};
        uc.lpszExtraInfo = extra; uc.dwExtraInfoLength = 2048;
        if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc))
            return false;
        std::wstring fullPath = std::wstring(path) + extra;
        HINTERNET session = WinHttpOpen(L"SCC-Setup", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                        WINHTTP_NO_PROXY_BYPASS, 0);
        if (!session) return false;
        WinHttpSetTimeouts(session, 15000, 15000, 30000, 60000);
        HINTERNET connect = WinHttpConnect(session, host, uc.nPort, 0);
        HINTERNET request = connect ? WinHttpOpenRequest(connect, L"GET", fullPath.c_str(), nullptr, WINHTTP_NO_REFERER,
                                                         WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                         uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)
                                    : nullptr;
        bool ok = false;
        if (request && WinHttpSendRequest(request, L"User-Agent: SCC-Setup\r\n", DWORD(-1), nullptr, 0, 0, 0) &&
            WinHttpReceiveResponse(request, nullptr))
        {
            DWORD status = 0, len = sizeof(status);
            WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &len,
                                nullptr);
            uint64_t total = 0;
            wchar_t lenText[32] = {};
            DWORD lenSize = sizeof(lenText);
            if (WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_LENGTH, nullptr, lenText, &lenSize, nullptr))
                total = _wcstoui64(lenText, nullptr, 10);
            std::ofstream out;
            if (file)
                out.open(*file, std::ios::binary);
            ok = status == 200 && (!file || out);
            uint64_t got = 0;
            int lastPercent = -2;
            DWORD size = 0;
            std::vector<char> chunk;
            while (ok && WinHttpQueryDataAvailable(request, &size) && size)
            {
                if (s_cancel) { ok = false; break; }
                chunk.resize(size);
                DWORD read = 0;
                if (!WinHttpReadData(request, chunk.data(), size, &read) || !read)
                    break;
                if (body) body->append(chunk.data(), read);
                if (file) out.write(chunk.data(), read);
                got += read;
                int percent = total ? int(got * 100 / total) : -1;
                if (what && percent != lastPercent)
                {
                    lastPercent = percent;
                    Progress(percent);
                    wchar_t text[256];
                    std::swprintf(text, 256, L"Downloading %ls: %.0f MB%ls", what, got / 1048576.0,
                                  total ? (L" of " + std::to_wstring(int(total / 1048576)) + L" MB").c_str() : L"");
                    Post(WM_APP_STATUS, text);
                }
            }
            ok = ok && (!total || got == total);
        }
        if (request) WinHttpCloseHandle(request);
        if (connect) WinHttpCloseHandle(connect);
        WinHttpCloseHandle(session);
        return ok;
    }

    // ---- Running tools ----

    // Run a command line, each output line to the log (and to `onLine`).
    DWORD Run(const std::wstring& cmd, const fs::path& dir, const std::function<void(const std::string&)>& onLine = {})
    {
        Log(L"$ " + cmd);
        SECURITY_ATTRIBUTES sa{ sizeof(sa), nullptr, TRUE };
        HANDLE readPipe, writePipe;
        if (!CreatePipe(&readPipe, &writePipe, &sa, 0))
            Fail(L"Couldn't create a pipe.");
        SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);
        STARTUPINFOW si{ sizeof(si) };
        si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        si.hStdOutput = si.hStdError = writePipe;
        si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
        PROCESS_INFORMATION pi{};
        std::wstring line = cmd;
        BOOL started = CreateProcessW(nullptr, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED,
                                      nullptr, dir.empty() ? nullptr : dir.c_str(), &si, &pi);
        CloseHandle(writePipe);
        if (!started)
        {
            CloseHandle(readPipe);
            Fail(L"Couldn't start: " + cmd);
        }
        AssignProcessToJobObject(s_job, pi.hProcess);
        ResumeThread(pi.hThread);
        std::string pending;
        char buf[4096];
        DWORD n;
        while (ReadFile(readPipe, buf, sizeof(buf), &n, nullptr) && n)
        {
            pending.append(buf, n);
            size_t p;
            while ((p = pending.find_first_of("\r\n")) != std::string::npos)
            {
                std::string l = pending.substr(0, p);
                pending.erase(0, p + 1);
                if (l.empty()) continue;
                if (onLine) onLine(l);
                // Progress lines ("\r 42% ...") replace each other: only log whole lines.
                if (l.find('%') == std::string::npos || l.rfind("  ", 0) != 0)
                    Log(Widen(l));
            }
        }
        if (!pending.empty())
        {
            if (onLine) onLine(pending);
            Log(Widen(pending));
        }
        CloseHandle(readPipe);
        WaitForSingleObject(pi.hProcess, INFINITE);
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        CheckCancel();
        return code;
    }

    std::wstring Quote(const fs::path& p) { return L"\"" + p.wstring() + L"\""; }

    // ---- Tools ----

    // A program on PATH (not the Microsoft Store's python.exe placeholder).
    fs::path OnPath(const wchar_t* exe)
    {
        std::wstring path(32768, L'\0');
        path.resize(GetEnvironmentVariableW(L"PATH", path.data(), DWORD(path.size())));
        size_t a = 0;
        while (a <= path.size())
        {
            size_t b = path.find(L';', a);
            if (b == std::wstring::npos) b = path.size();
            fs::path dir = path.substr(a, b - a);
            a = b + 1;
            if (dir.empty() || dir.wstring().find(L"WindowsApps") != std::wstring::npos) continue;
            std::error_code ec;
            if (fs::exists(dir / exe, ec)) return dir / exe;
        }
        return {};
    }

    void AddToPath(const fs::path& dir)
    {
        std::wstring path(32768, L'\0');
        path.resize(GetEnvironmentVariableW(L"PATH", path.data(), DWORD(path.size())));
        SetEnvironmentVariableW(L"PATH", (dir.wstring() + L";" + path).c_str());
    }

    // The first file matching name under dir (a few levels down).
    fs::path FindUnder(const fs::path& dir, const wchar_t* name)
    {
        std::error_code ec;
        for (fs::recursive_directory_iterator it(dir, ec), end; it != end; it.increment(ec))
        {
            if (it.depth() > 3) { it.disable_recursion_pending(); continue; }
            if (!it->is_directory(ec) && it->path().filename() == name) return it->path();
        }
        return {};
    }

    // Latest GitHub release asset whose name matches `pattern`.
    std::wstring LatestAsset(const char* repo, const char* pattern)
    {
        std::string json;
        std::wstring api = L"https://api.github.com/repos/" + Widen(repo) + L"/releases/latest";
        if (!Get(api, &json, nullptr))
            Fail(L"Couldn't reach GitHub to find " + Widen(repo) + L". Check the internet connection.");
        std::regex url("\"browser_download_url\"\\s*:\\s*\"([^\"]+)\"");
        std::regex want(pattern, std::regex::icase);
        for (std::sregex_iterator it(json.begin(), json.end(), url), end; it != end; ++it)
        {
            std::string u = (*it)[1];
            std::string name = u.substr(u.find_last_of('/') + 1);
            if (std::regex_match(name, want)) return Widen(u);
        }
        Fail(L"No download of " + Widen(repo) + L" matched what Setup expects.");
    }

    // The latest release's tag (v0.2.75), or empty if GitHub can't be reached.
    std::wstring LatestReleaseTag()
    {
        std::string json;
        if (!Get(L"https://api.github.com/repos/zonehammer/SoulCaliburCollection-Recomp/releases/latest", &json, nullptr))
            return {};
        std::smatch m;
        std::regex tag("\"tag_name\"\\s*:\\s*\"([^\"]+)\"");
        return std::regex_search(json, m, tag) ? Widen(m[1]) : std::wstring();
    }

    // A git command's output (first line), and whether it succeeded.
    bool GitOutput(const fs::path& repo, const std::wstring& args, std::string& out)
    {
        out.clear();
        DWORD code = Run(L"git -C " + Quote(repo) + L" " + args, repo, [&](const std::string& line) {
            if (out.empty()) out = line;
        });
        return code == 0;
    }

    // Python from nuget.org (a full, portable Python; the newest 3.12).
    std::wstring PythonPackage()
    {
        std::string json;
        if (!Get(L"https://api.nuget.org/v3-flatcontainer/python/index.json", &json, nullptr))
            Fail(L"Couldn't reach nuget.org for Python. Check the internet connection.");
        std::regex ver("\"(3\\.12\\.[0-9]+)\"");
        std::string best;
        int bestPatch = -1;
        for (std::sregex_iterator it(json.begin(), json.end(), ver), end; it != end; ++it)
        {
            std::string v = (*it)[1];
            int patch = std::atoi(v.c_str() + 5);
            if (patch > bestPatch) { bestPatch = patch; best = v; }
        }
        if (best.empty()) Fail(L"No Python 3.12 package on nuget.org.");
        return Widen("https://api.nuget.org/v3-flatcontainer/python/" + best + "/python." + best + ".nupkg");
    }

    struct Tool
    {
        const wchar_t* label;
        const wchar_t* exe;                         // what must end up on PATH
        std::function<std::wstring()> url;          // where to get it
        const wchar_t* fallback;                    // a known one, when the newest can't be looked up
        int major, minor;                           // the oldest one of the PC's own that will do
    };

    // Is this program, already on the PC, new enough? One that doesn't answer isn't used.
    bool NewEnough(const Tool& t, const fs::path& exe)
    {
        int major = 0, minor = 0;
        bool known = false;
        try
        {
            const DWORD code = Run(Quote(exe) + L" --version", {}, [&](const std::string& line) {
                std::smatch m;
                if (!known && std::regex_search(line, m, std::regex("([0-9]+)\\.([0-9]+)")))
                {
                    major = std::stoi(m[1]);
                    minor = std::stoi(m[2]);
                    known = true;
                }
            });
            if (code != 0)
                known = false;
        }
        catch (const Failed&)
        {
            CheckCancel();
            known = false;
        }
        return known && (major > t.major || (major == t.major && minor >= t.minor));
    }

    void EnsureTool(const Tool& t, const fs::path& toolsDir)
    {
        CheckCancel();
        if (fs::path found = OnPath(t.exe); !found.empty())
        {
            if (NewEnough(t, found))
            {
                Log(std::wstring(t.label) + L": using " + found.wstring());
                if (!_wcsicmp(t.exe, L"python.exe"))
                    AddToPath(found.parent_path());   // before the Microsoft Store's python.exe placeholder
                return;
            }
            Log(std::wstring(t.label) + L": " + found.wstring() + L" is too old or doesn't work, getting a new one");
        }
        fs::path dir = toolsDir / t.label;
        fs::path exe = FindUnder(dir, t.exe);
        if (exe.empty())
        {
            // GitHub answers only 60 questions an hour for one internet address, which may be shared.
            std::wstring url;
            try { url = t.url(); }
            catch (const Failed& f)
            {
                Log(f.why + L" Using a known version instead.");
                url = t.fallback;
            }
            Log(std::wstring(t.label) + L": downloading " + url);
            std::error_code ec;
            fs::remove_all(dir, ec);
            fs::create_directories(dir, ec);
            fs::path zip = toolsDir / (std::wstring(t.label) + L".zip");
            for (int attempt = 1; !Get(url, nullptr, &zip, t.label); attempt++)
            {
                CheckCancel();
                if (attempt == 3)
                    Fail(std::wstring(L"Couldn't download ") + t.label + L" from " + url +
                         L". Check the internet connection, then press Install again: it goes on from here.");
                Log(L"The download was interrupted, trying again.");
                Sleep(3000);
            }
            Status(std::wstring(L"Unpacking ") + t.label);
            Progress(-1);
            wchar_t sys[MAX_PATH];
            GetSystemDirectoryW(sys, MAX_PATH);
            if (Run(Quote(fs::path(sys) / L"tar.exe") + L" -xf " + Quote(zip) + L" -C " + Quote(dir), {}) != 0)
                Fail(std::wstring(L"Couldn't unpack ") + t.label + L" (Windows 10 1803 or later is needed).");
            fs::remove(zip, ec);
            exe = FindUnder(dir, t.exe);
            if (exe.empty()) Fail(std::wstring(t.label) + L" didn't contain " + t.exe + L".");
        }
        Log(std::wstring(t.label) + L": " + exe.wstring());
        AddToPath(exe.parent_path());
    }

    // ---- Shortcut ----

    void MakeShortcut(const fs::path& target)
    {
        wchar_t desktop[MAX_PATH];
        if (FAILED(SHGetFolderPathW(nullptr, CSIDL_DESKTOPDIRECTORY, nullptr, 0, desktop)))
            return;
        IShellLinkW* link = nullptr;
        if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW,
                                    reinterpret_cast<void**>(&link))))
            return;
        link->SetPath(target.c_str());
        link->SetWorkingDirectory(target.parent_path().c_str());
        link->SetDescription(L"SoulCalibur Collection Recompiled");
        IPersistFile* file = nullptr;
        if (SUCCEEDED(link->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&file))))
        {
            file->Save((fs::path(desktop) / L"SoulCalibur Collection Recompiled.lnk").c_str(), TRUE);
            file->Release();
        }
        link->Release();
    }

    // ---- The install ----

    struct Choices
    {
        fs::path source[2];     // ISO or extracted folder of each game; empty: not now, or there already
        fs::path root;
        bool shortcut = true, cleanup = false, deleteIso = false;
    };

    // --prepare: which version the build in a folder was made by (written once it
    // has finished; removed before a build starts).
    fs::path BuiltMarker(const fs::path& repo) { return repo / L"build" / L"built-by-setup.txt"; }

    bool s_installOk = false;   // the last Install's result

    void Install(Choices c)
    {
        const fs::path& root = c.root;
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        bool ok = false;
        std::wstring message;
        try
        {
            std::error_code ec;
            {
                // The recompiler and some build tools open files by names in the PC's own code page.
                const std::wstring name = root.wstring();
                BOOL lost = FALSE;
                WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, name.c_str(), -1, nullptr, 0, nullptr, &lost);
                if (lost)
                    Fail(L"The install folder has letters in its name that the build tools can't read: " + name +
                         L"\n\nChoose one with plain letters, such as C:\\scc-recomp. (The disc images can stay where they are.)");
            }
            fs::create_directories(root, ec);
            if (!fs::is_directory(root, ec)) Fail(L"Couldn't create " + root.wstring());
            {
                std::lock_guard lock(s_logLock);
                s_logFile.open(root / "setup.log", std::ios::app);
            }
            Log(L"SoulCalibur Collection Recompiled Setup, installing to " + root.wstring());
            fs::path repo = RepoOf(root);
            bool had[2] = {};
            uint64_t need = 5ull << 30;   // the code, the tools and the build
            for (int i = 0; i < 2; i++)
            {
                had[i] = HaveGame(repo, i);
                if (c.source[i].empty())
                    continue;
                if (!fs::exists(c.source[i], ec))
                    Fail(L"There's nothing at " + c.source[i].wstring() + L". Choose your disc of " + kGames[i].name + L" again.");
                if (!had[i])
                    need += uint64_t(kGames[i].room) << 30;
            }
            if (!had[0] && !had[1] && c.source[0].empty() && c.source[1].empty())
                Fail(L"Choose your disc image (.iso) or extracted disc folder of SoulCalibur IV, SoulCalibur V or both first.");
            ULARGE_INTEGER freeBytes{};
            GetDiskFreeSpaceExW(root.c_str(), &freeBytes, nullptr, nullptr);
            if (s_headless && freeBytes.QuadPart && freeBytes.QuadPart < need)
                Log(L"Only " + std::to_wstring(freeBytes.QuadPart >> 30) + L" GB free on this drive; about " +
                    std::to_wstring(need >> 30) + L" GB is needed. Trying anyway.");
            else if (freeBytes.QuadPart && freeBytes.QuadPart < need &&
                MessageBoxW(s_window,
                            (L"The drive has " + std::to_wstring(freeBytes.QuadPart >> 30) + L" GB free; about " +
                             std::to_wstring(need >> 30) + L" GB is needed. Continue anyway?").c_str(),
                            kTitle, MB_YESNO | MB_ICONWARNING) != IDYES)
                Fail(L"Not enough disk space.");

            // For the tools started from here: names in any language can be printed, and Git works on
            // drives without owners (exFAT) and in folders made by another account.
            SetEnvironmentVariableW(L"PYTHONIOENCODING", L"utf-8");
            SetEnvironmentVariableW(L"GIT_CONFIG_COUNT", L"1");
            SetEnvironmentVariableW(L"GIT_CONFIG_KEY_0", L"safe.directory");
            SetEnvironmentVariableW(L"GIT_CONFIG_VALUE_0", L"*");

            // 1. Tools
            Stage(0, 0.15);
            Status(L"Checking the tools");
            fs::path tools = root / L"tools";
            fs::create_directories(tools, ec);
            const Tool list[] = {
                { L"Git", L"git.exe", [] { return LatestAsset("git-for-windows/git", "MinGit-[0-9.]+-64-bit\\.zip"); },
                  L"https://github.com/git-for-windows/git/releases/download/v2.56.1.windows.2/MinGit-2.56.1.2-64-bit.zip", 2, 31 },
                { L"CMake", L"cmake.exe", [] { return LatestAsset("Kitware/CMake", "cmake-[0-9.]+-windows-x86_64\\.zip"); },
                  L"https://github.com/Kitware/CMake/releases/download/v4.4.4/cmake-4.4.4-windows-x86_64.zip", 3, 20 },
                { L"Ninja", L"ninja.exe", [] { return LatestAsset("ninja-build/ninja", "ninja-win\\.zip"); },
                  L"https://github.com/ninja-build/ninja/releases/download/v1.13.2/ninja-win.zip", 1, 10 },
                { L"Clang", L"clang++.exe", [] { return LatestAsset("mstorsjo/llvm-mingw", "llvm-mingw-[0-9]+-ucrt-x86_64\\.zip"); },
                  L"https://github.com/mstorsjo/llvm-mingw/releases/download/20261215/llvm-mingw-20261215-ucrt-x86_64.zip", 18, 0 },
                { L"Python", L"python.exe", [] { return PythonPackage(); },
                  L"https://api.nuget.org/v3-flatcontainer/python/3.12.10/python.3.12.10.nupkg", 3, 8 },
            };
            for (auto& t : list)
                EnsureTool(t, tools);

            // 2. Source: the latest release (or, if GitHub's release list can't
            // be read, the release this Setup belongs to; failing that the
            // latest code). A copy that's on a branch (someone working on the
            // code) is only fast-forwarded, and one with changes is left as it is.
            Progress(-1);
            Stage(0.15, 0.05);
            std::string version = SCC_VERSION;   // "0.2.0 (abc1234)"
            // --prepare builds this Setup's own release: the game launcher installed
            // that release, and runs this again when it installs another.
            std::wstring tag = s_headless ? std::wstring() : LatestReleaseTag();
            if (tag.empty())
                tag = L"v" + Widen(version.substr(0, version.find(' ')));
            const bool fresh = !fs::exists(repo / L".git", ec);   // a new clone is on main: that isn't somebody's branch
            if (fresh)
            {
                Status(L"Downloading the source code");
                if (fs::exists(repo, ec) && !fs::is_empty(repo, ec))
                    Fail(repo.wstring() + L" already exists and isn't a copy of the project. Choose another folder.");
                if (Run(L"git clone " + Widen(kRepoUrl) + L" " + Quote(repo), root) != 0)
                    Fail(L"Couldn't download the source code from GitHub.");
            }
            else
                Status(L"Updating the source code");
            Run(L"git -C " + Quote(repo) + L" fetch --tags --force origin", root);
            std::string branch, changes;
            bool onBranch = !fresh && GitOutput(repo, L"symbolic-ref -q --short HEAD", branch) && !branch.empty();
            GitOutput(repo, L"status --porcelain --untracked-files=no --ignore-submodules=all", changes);
            if (!changes.empty())
                Log(L"The source folder has changes of its own: building it as it is (no update).");
            else if (onBranch)
            {
                Log(L"The source folder is on branch " + Widen(branch) + L": updating that branch.");
                if (Run(L"git -C " + Quote(repo) + L" pull --ff-only", root) != 0)
                    Log(L"(couldn't update the branch - building the code as it is)");
            }
            else if (Run(L"git -C " + Quote(repo) + L" checkout --force " + tag, root) == 0)
                Log(L"Building release " + tag + L".");
            else if (Run(L"git -C " + Quote(repo) + L" checkout --force main", root) != 0 ||
                     Run(L"git -C " + Quote(repo) + L" pull --ff-only", root) != 0)
                Log(L"(couldn't update - building the code as it is)");

            // 3. Build
            Stage(0.2, 0.8);
            fs::remove(BuiltMarker(repo), ec);
            Status(L"Building (the first build takes 10-30 minutes a game)");
            std::wstring cmd = L"python -u tools\\build.py";
            for (int i = 0; i < 2; i++)
                if (!c.source[i].empty() && !had[i])
                    cmd += L" --iso " + Quote(c.source[i]);
            std::string wrong;   // the wrong disc, in the build script's words
            std::string reason;  // the first line that looks like the error
            std::regex error("(^|[^a-z])(fatal|error|no space left|not enough space|couldn't|permission denied|access is denied)([^a-z]|$)",
                             std::regex::icase);
            std::regex ninja("^\\[([0-9]+)/([0-9]+)\\]");
            std::regex percent("^\\s*([0-9]+)%");
            DWORD code = Run(cmd, repo, [&](const std::string& line) {
                std::smatch m;
                if (line.rfind("WRONG DISC", 0) == 0)
                    wrong = line;
                if (reason.empty() && line[0] != '[' && std::regex_search(line, error))
                    reason = line.substr(0, 300);
                if (line.rfind("==> ", 0) == 0)
                {
                    Post(WM_APP_STATUS, Widen(line.substr(4)));
                    Progress(-1);
                }
                else if (std::regex_search(line, m, ninja) && std::stoi(m[2]) > 0)
                    Progress(std::stoi(m[1]) * 100 / std::stoi(m[2]));
                else if (std::regex_search(line, m, percent))
                    Progress(std::stoi(m[1]));
            });
            if (code != 0 && !wrong.empty())
                Fail(Widen(wrong));
            if (code != 0)
                Fail(L"The build failed." + (reason.empty() ? std::wstring() : L"\n\n" + Widen(reason)) +
                     L"\n\nTo get it looked at, open an issue on the project's GitHub page and attach this file:\n" +
                     (root / L"setup.log").wstring());

            // 4. Done
            s_installed = repo / L"build" / L"runtime" / L"SCCLauncher.exe";
            if (!fs::exists(s_installed, ec)) Fail(L"The build finished but SCCLauncher.exe isn't there.");
            if (s_headless)
            {
                std::ofstream(BuiltMarker(repo)) << SCC_VERSION << "\n";
                Print(L"progress 1 Built");
            }
            if (c.shortcut) MakeShortcut(s_installed);
            message = s_headless ? std::wstring(L"The games are built.")
                                 : L"Done. Play from the launcher" +
                                       std::wstring(c.shortcut ? L" (\"SoulCalibur Collection Recompiled\" on the desktop)." : L".");

            // 5. Clean up, if asked.
            if (c.cleanup)
            {
                Status(L"Freeing up space");
                uint64_t freed = 0;
                for (const auto& part : { scc::maintenance::Leftovers(repo), scc::maintenance::Tools(repo) })
                {
                    Log(L"Deleting " + part.what + L": " + scc::maintenance::Size(part.bytes));
                    if (scc::maintenance::Delete(part))
                        freed += part.bytes;
                    else
                        Log(L"(some of it couldn't be deleted)");
                }
                message += L"\n\nFreed " + scc::maintenance::Size(freed) +
                           L" (the next update downloads the tools again and rebuilds from scratch).";
            }
            for (int i = 0; i < 2; i++)
            {
                const fs::path& iso = c.source[i];
                if (!c.deleteIso || had[i] || iso.empty() || !fs::is_regular_file(iso, ec) || !HaveGame(repo, i))
                    continue;
                fs::remove(iso, ec);
                Log(ec ? L"Couldn't delete the disc image " + iso.wstring() : L"Deleted the disc image " + iso.wstring());
                if (!ec)
                    message += L"\n\nThe disc image of " + std::wstring(kGames[i].name) + L" was deleted (its files are in " + s_repoName + L"\\game).";
            }
            ok = true;
        }
        catch (const Failed& f)
        {
            message = f.why;
        }
        catch (const std::exception& e)
        {
            message = L"Unexpected error: " + Widen(e.what());
        }
        Log(message);
        {
            std::lock_guard lock(s_logLock);
            s_logFile.close();
        }
        CoUninitialize();
        s_installOk = ok;
        Post(WM_APP_DONE, message, ok);
    }

    // ---- Window ----

    HWND Make(const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id, DWORD ex = 0)
    {
        if (!_wcsicmp(cls, L"BUTTON") && (style & BS_TYPEMASK) == BS_GROUPBOX)
        {
            // A section: a stone panel with an orange heading, painted by the window.
            scc::theme::AddSection(s_window, RECT{ x, y, x + w, y + h }, text);
            return nullptr;
        }
        HWND c = CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | style, x, y, w, h, s_window,
                                 reinterpret_cast<HMENU>(INT_PTR(id)), GetModuleHandleW(nullptr), nullptr);
        SendMessageW(c, WM_SETFONT, WPARAM(s_font), TRUE);
        scc::theme::Style(c);
        return c;
    }

    std::wstring Text(int id)
    {
        std::wstring s(GetWindowTextLengthW(Item(id)) + 1, L'\0');
        s.resize(GetWindowTextW(Item(id), s.data(), int(s.size())));
        return s;
    }

    bool FromFolder() { return SendMessageW(Item(kFromFolder), BM_GETCHECK, 0, 0) == BST_CHECKED; }

    // A folder picker; empty if cancelled.
    fs::path PickFolder()
    {
        fs::path result;
        IFileOpenDialog* dlg = nullptr;
        if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_IFileOpenDialog,
                                    reinterpret_cast<void**>(&dlg))))
            return result;
        DWORD opts = 0;
        dlg->GetOptions(&opts);
        dlg->SetOptions(opts | FOS_PICKFOLDERS);
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->Show(s_window)) && SUCCEEDED(dlg->GetResult(&item)))
        {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)))
            {
                result = path;
                CoTaskMemFree(path);
            }
            item->Release();
        }
        dlg->Release();
        return result;
    }

    void BrowseSource(int field)
    {
        if (FromFolder())
        {
            fs::path dir = PickFolder();
            if (!dir.empty())
                SetWindowTextW(Item(field), dir.c_str());
            return;
        }
        wchar_t file[MAX_PATH] = {};
        OPENFILENAMEW ofn{ sizeof(ofn) };
        ofn.hwndOwner = s_window;
        ofn.lpstrFilter = L"Disc images (*.iso)\0*.iso\0All files\0*.*\0";
        ofn.lpstrFile = file;
        ofn.nMaxFile = MAX_PATH;
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
        if (GetOpenFileNameW(&ofn))
            SetWindowTextW(Item(field), file);
    }

    void BrowseDir()
    {
        fs::path dir = PickFolder();
        if (!dir.empty())
            SetWindowTextW(Item(kDir), (dir.filename() == L"scc-recomp" ? dir : dir / L"scc-recomp").c_str());
    }

    // What is needed: a disc of each game that isn't there yet, and either may stay empty. The "delete the
    // disc image" option only makes sense for ISOs.
    void UpdateSourceChoice()
    {
        const bool folder = FromFolder(), have[2] = { HaveGame(RepoOf(Text(kDir)), 0), HaveGame(RepoOf(Text(kDir)), 1) };
        for (int i = 0; i < 2; i++)
        {
            if (have[i])
                SetWindowTextW(Item(kGames[i].field), L"Installed already");
            else if (Text(kGames[i].field) == L"Installed already")
                SetWindowTextW(Item(kGames[i].field), L"");
            EnableWindow(Item(kGames[i].field), !have[i] && !s_busy);
            EnableWindow(Item(kGames[i].browse), !have[i] && !s_busy);
        }
        const bool all = have[0] && have[1];
        EnableWindow(Item(kFromIso), !all && !s_busy);
        EnableWindow(Item(kFromFolder), !all && !s_busy);
        SetWindowTextW(Item(kSourceNote), all ? L"No disc needed: Setup gets the latest version and rebuilds."
                                          : have[0] || have[1] ? L"The other game can be added now, or leave it empty to only update."
                                          : folder ? L"The folder with default.xex in it, of either game or both. It's copied."
                                                   : L"Dumps of your own discs. One is enough: the other game can be added later.");
        EnableWindow(Item(kDeleteIso), !folder && !all && !s_busy);
        if (folder || all)
            SendMessageW(Item(kDeleteIso), BM_SETCHECK, BST_UNCHECKED, 0);
        if (!s_busy)
            SetWindowTextW(Item(kInstall), have[0] || have[1] ? L"Update" : L"Install");
    }

    // Free space on the install folder's drive.
    void UpdateFreeSpace()
    {
        fs::path dir = Text(kDir);
        std::error_code ec;
        while (!dir.empty() && !fs::exists(dir, ec) && dir.has_parent_path() && dir.parent_path() != dir)
            dir = dir.parent_path();
        ULARGE_INTEGER freeBytes{};
        std::wstring text;
        if (!dir.empty() && GetDiskFreeSpaceExW(dir.c_str(), &freeBytes, nullptr, nullptr))
            text = scc::maintenance::Size(freeBytes.QuadPart) + L" free on that drive. IV needs about 10 GB, V about 13 GB, both together 18 GB.";
        SetWindowTextW(Item(kFree), text.c_str());
    }

    void SetBusy(bool busy)
    {
        s_busy = busy;
        for (int id : { kDir, kDirBrowse, kShortcut, kCleanup })
            EnableWindow(Item(id), !busy);
        UpdateSourceChoice();
        if (busy)
            SetWindowTextW(Item(kInstall), L"Cancel");
    }

    // The window, with or without the detailed log.
    void Layout()
    {
        RECT r{ 0, 0, 640, s_showLog ? 694 : 456 };
        AdjustWindowRect(&r, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, FALSE);
        SetWindowPos(s_window, nullptr, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER);
        ShowWindow(Item(kLog), s_showLog ? SW_SHOW : SW_HIDE);
        SetWindowTextW(Item(kDetails), s_showLog ? L"Hide details" : L"Show details");
    }

    void SetProgress(int percent)
    {
        HWND bar = Item(kProgress);
        LONG_PTR style = GetWindowLongPtrW(bar, GWL_STYLE);
        if (percent < 0)
        {
            if (!(style & PBS_MARQUEE))
            {
                SetWindowLongPtrW(bar, GWL_STYLE, style | PBS_MARQUEE);
                SendMessageW(bar, PBM_SETMARQUEE, TRUE, 30);
            }
        }
        else
        {
            if (style & PBS_MARQUEE)
            {
                SendMessageW(bar, PBM_SETMARQUEE, FALSE, 0);
                SetWindowLongPtrW(bar, GWL_STYLE, style & ~PBS_MARQUEE);
            }
            SendMessageW(bar, PBM_SETPOS, std::min(percent, 100), 0);
        }
    }

    void StartOrCancel()
    {
        if (s_busy)
        {
            s_cancel = true;
            TerminateJobObject(s_job, 1);
            SetWindowTextW(Item(kStatus), L"Cancelling...");
            return;
        }
        if (s_worker.joinable()) s_worker.join();
        Choices c;
        c.root = Text(kDir);
        for (int i = 0; i < 2; i++)
            if (!HaveGame(RepoOf(c.root), i))
                c.source[i] = Text(kGames[i].field);
        const fs::path& dir = c.root;
        if (dir.empty())
        {
            MessageBoxW(s_window, L"Choose a folder to install to.", kTitle, MB_ICONINFORMATION);
            return;
        }
        // The tools and the build don't like spaces or non-ASCII characters much.
        std::wstring d = dir.wstring();
        if (std::any_of(d.begin(), d.end(), [](wchar_t c) { return c > 127; }) &&
            MessageBoxW(s_window,
                        L"The folder's path has non-English characters, which some build tools can't handle. "
                        L"A folder like C:\\scc-recomp is safer. Continue anyway?",
                        kTitle, MB_YESNO | MB_ICONWARNING) != IDYES)
            return;
        auto checked = [](int id) { return SendMessageW(Item(id), BM_GETCHECK, 0, 0) == BST_CHECKED; };
        c.shortcut = checked(kShortcut);
        c.cleanup = checked(kCleanup);
        c.deleteIso = checked(kDeleteIso) && !FromFolder();
        std::error_code ec;
        for (const fs::path& source : c.source)
        {
            if (!FromFolder() || source.empty() || fs::is_directory(source, ec))
                continue;
            MessageBoxW(s_window, L"That isn't a folder. Choose the folder of your extracted disc.", kTitle, MB_ICONINFORMATION);
            return;
        }
        if (c.deleteIso && !s_updateMode &&
            MessageBoxW(s_window,
                        (L"Delete the disc images when they've been extracted?\n\n" + c.source[0].wstring() + L"\n" + c.source[1].wstring() +
                         L"\n\nThe games only need the extracted files; you'd need the disc images again only to "
                         L"install somewhere else.").c_str(),
                        kTitle, MB_YESNO | MB_ICONQUESTION) != IDYES)
            return;
        s_cancel = false;
        ShowWindow(Item(kPlay), SW_HIDE);
        SetBusy(true);
        s_worker = std::thread(Install, c);
    }

    void Play()
    {
        STARTUPINFOW si{ sizeof(si) };
        PROCESS_INFORMATION pi{};
        std::wstring cmd = Quote(s_installed);
        if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr,
                           s_installed.parent_path().c_str(), &si, &pi))
        {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            PostMessageW(s_window, WM_CLOSE, 0, 0);
        }
    }

    void AppendLog(const std::wstring& line)
    {
        HWND log = Item(kLog);
        int len = GetWindowTextLengthW(log);
        if (len > 400000)   // keep the box responsive; setup.log has everything
        {
            SendMessageW(log, EM_SETSEL, 0, 100000);
            SendMessageW(log, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(L""));
            len = GetWindowTextLengthW(log);
        }
        SendMessageW(log, EM_SETSEL, len, len);
        SendMessageW(log, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>((line + L"\r\n").c_str()));
    }

    LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        switch (msg)
        {
        case WM_COMMAND:
            switch (LOWORD(wp))
            {
            case kIsoBrowse: BrowseSource(kIso); return 0;
            case kIsoBrowse5: BrowseSource(kIso5); return 0;
            case kDirBrowse: BrowseDir(); UpdateFreeSpace(); UpdateSourceChoice(); return 0;
            case kFromIso:
            case kFromFolder:
                for (const Game& g : kGames)
                    SetWindowTextW(Item(g.field), L"");
                UpdateSourceChoice();
                return 0;
            case kDetails: s_showLog = !s_showLog; Layout(); return 0;
            case kDir:
                if (HIWORD(wp) == EN_KILLFOCUS) UpdateFreeSpace(), UpdateSourceChoice();
                return 0;
            case kInstall: StartOrCancel(); return 0;
            case kPlay: Play(); return 0;
            }
            break;
        case WM_APP_LOG:
        case WM_APP_STATUS:
        case WM_APP_DONE:
        {
            std::unique_ptr<std::wstring> text(reinterpret_cast<std::wstring*>(lp));
            if (msg == WM_APP_LOG)
                AppendLog(*text);
            else
                SetWindowTextW(Item(kStatus), text->c_str());
            if (msg == WM_APP_DONE)
            {
                SetBusy(false);
                SetProgress(wp ? 100 : 0);
                if (wp)
                {
                    ShowWindow(Item(kPlay), SW_SHOW);
                    if (s_updateMode)
                    {
                        // Started by the launcher's Update button: back to the launcher.
                        Play();
                        return 0;
                    }
                }
                else if (!s_showLog)
                {
                    s_showLog = true;   // show what went wrong
                    Layout();
                }
                std::error_code ec;
                const fs::path log = fs::path(Text(kDir)) / L"setup.log";
                if (wp || s_cancel || !fs::exists(log, ec))
                    MessageBoxW(hwnd, text->c_str(), kTitle, wp ? MB_ICONINFORMATION : MB_ICONWARNING);
                else if (MessageBoxW(hwnd, (*text + L"\n\nShow setup.log in its folder now?").c_str(), kTitle,
                                     MB_YESNO | MB_ICONWARNING) == IDYES)
                    ShellExecuteW(hwnd, nullptr, L"explorer.exe", (L"/select,\"" + log.wstring() + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
            }
            return 0;
        }
        case WM_APP_PROGRESS:
            SetProgress(int(wp));
            return 0;
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN:
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORLISTBOX:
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
        case WM_PAINT:
        {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            scc::theme::PaintSections(hwnd, dc, s_font, 1.0);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_CLOSE:
            if (s_busy && MessageBoxW(hwnd, L"Setup is still running. Stop it?", kTitle, MB_YESNO | MB_ICONQUESTION) != IDYES)
                return 0;
            s_cancel = true;
            TerminateJobObject(s_job, 1);
            if (s_worker.joinable()) s_worker.join();
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    fs::path DefaultFolder()
    {
        // Next to an existing install if Setup sits in one; otherwise C:\scc-recomp
        // (short, no spaces - the build tools like that best).
        wchar_t self[MAX_PATH];
        GetModuleFileNameW(nullptr, self, MAX_PATH);
        fs::path here = fs::path(self).parent_path();
        std::error_code ec;
        if (fs::exists(here / L"scc-recomp" / L".git", ec)) return here;
        wchar_t drive[8] = L"C:";
        GetEnvironmentVariableW(L"SystemDrive", drive, 8);
        return fs::path(std::wstring(drive) + L"\\scc-recomp");
    }
}

// ---- Without a window (game launchers) ----
namespace
{
    // stdout for the progress lines: the pipe a launcher gives, or the console
    // Setup was started from.
    void OpenStdout()
    {
        s_stdout = GetStdHandle(STD_OUTPUT_HANDLE);
        if ((!s_stdout || s_stdout == INVALID_HANDLE_VALUE) && AttachConsole(ATTACH_PARENT_PROCESS))
            s_stdout = CreateFileW(L"CONOUT$", GENERIC_WRITE, FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    }

    fs::path RuntimeOf(const fs::path& root) { return RepoOf(root) / L"build" / L"runtime"; }
    bool Built(const fs::path& root, int i)
    {
        std::error_code ec;
        return HaveGame(RepoOf(root), i) && fs::exists(RuntimeOf(root) / kGames[i].exe, ec);
    }
    // --prepare --game=<copy> --out <folder>
    int PrepareHeadless(const std::vector<fs::path>& games, const fs::path& root)
    {
        s_headless = true;
        OpenStdout();
        if (root.empty())
        {
            Print(L"Setup needs --out <folder>: where to build the game.");
            return 1;
        }
        std::error_code ec;
        fs::path repo = RepoOf(root);
        const int there = Built(root, 0) + Built(root, 1);
        if (there && there >= int(games.size()))
        {
            std::ifstream marker(BuiltMarker(repo));
            std::string built;
            std::getline(marker, built);
            if (built == SCC_VERSION)
            {
                Print(L"progress 1 Already built");
                return 0;
            }
        }
        // The build script finds out which game a disc is. A copy given again while one game is there goes
        // to the other's place, and is skipped there if it is the same one.
        Choices c;
        int next = 0;
        for (const fs::path& game : games)
        {
            while (next < 2 && HaveGame(repo, next))
                next++;
            if (next < 2)
                c.source[next++] = game;
        }
        c.root = root;
        c.shortcut = false;
        Install(c);
        return s_installOk ? 0 : 1;
    }

    // --play <folder> [sc4 | sc5] [arguments...]: a built game, from its own folder.
    int PlayHeadless(const fs::path& root, std::vector<std::wstring> args)
    {
        int pick = Built(root, 0) == Built(root, 1) ? -1 : Built(root, 1);
        for (int i = 0; i < 2; i++)
            if (!args.empty() && args[0] == kGames[i].id)
            {
                pick = i;
                args.erase(args.begin());
            }
        fs::path exe = RuntimeOf(root) / (pick < 0 ? L"SCCLauncher.exe" : kGames[pick].exe);
        std::error_code ec;
        if (!fs::exists(exe, ec))
            return 3;
        std::wstring cmd = L"\"" + exe.wstring() + L"\"";
        for (const auto& a : args)
        {
            // Quoted as CommandLineToArgvW reads it back.
            std::wstring q = L"\"";
            size_t slashes = 0;
            for (wchar_t ch : a)
            {
                if (ch == L'\\') { slashes++; continue; }
                q.append(ch == L'"' ? slashes * 2 + 1 : slashes, L'\\');
                slashes = 0;
                q += ch;
            }
            q.append(slashes * 2, L'\\');
            cmd += L" " + q + L"\"";
        }
        STARTUPINFOW si{ sizeof(si) };
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, exe.parent_path().c_str(), &si,
                            &pi))
            return 3;
        WaitForSingleObject(pi.hProcess, INFINITE);
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return int(code);
    }
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show)
{
    {
        // --play / --prepare: without a window.
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        std::vector<std::wstring> args(argv + 1, argv + argc);
        LocalFree(argv);
        if (!args.empty() && args[0] == L"--play")
            return PlayHeadless(args.size() > 1 ? fs::path(args[1]) : fs::path(),
                                std::vector<std::wstring>(args.begin() + std::min<size_t>(2, args.size()), args.end()));
        bool prepare = false;
        std::vector<fs::path> games;
        fs::path out;
        for (size_t i = 0; i < args.size(); i++)
        {
            if (args[i] == L"--prepare") prepare = true;
            else if (args[i].rfind(L"--game=", 0) == 0) games.push_back(args[i].substr(7));
            else if (args[i] == L"--game" && i + 1 < args.size()) games.push_back(args[++i]);
            else if (args[i] == L"--out" && i + 1 < args.size()) out = args[++i];
        }
        // Under Proton or Wine the build can't be made here (no tar.exe to unpack the tools, among others):
        // say how it's made on Linux instead of failing half way.
        if (scc::wine::Running())
        {
            const std::wstring why =
                L"Setup can't build the games under Proton or Wine: it needs Windows' own tools (tar.exe to unpack "
                L"what it downloads, among others), which Wine doesn't have.\n\n"
                L"On Linux (Bazzite, Steam Deck, ...) build them from a terminal with tools/build.py, in a distrobox "
                L"or on the system itself, then start the launcher it builds with Proton. The commands are in "
                L"docs/linux.md:\n" + std::wstring(scc::wine::kLinuxGuide);
            if (prepare)
            {
                s_headless = true;
                OpenStdout();
                Print(why);
                return 1;
            }
            if (MessageBoxW(nullptr, (why + L"\n\nOpen it?").c_str(), kTitle, MB_YESNO | MB_ICONINFORMATION) == IDYES)
                ShellExecuteW(nullptr, L"open", scc::wine::kLinuxGuide, nullptr, nullptr, SW_SHOWNORMAL);
            return 1;
        }
        if (prepare)
        {
            CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            s_job = CreateJobObjectW(nullptr, nullptr);
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
            limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            SetInformationJobObject(s_job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
            return PrepareHeadless(games, out);
        }
    }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icc);
    s_job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(s_job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));

    NONCLIENTMETRICSW ncm{ sizeof(ncm) };
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0);
    s_font = CreateFontIndirectW(&ncm.lfMessageFont);

    WNDCLASSW wc{};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = scc::theme::BgBrush();
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
    wc.lpszClassName = L"SCCSetup";
    RegisterClassW(&wc);
    // --update <folder>: the launcher's Update button (update and rebuild, then
    // back to the launcher).
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    fs::path updateRoot, discs[2];
    for (int i = 1; i + 1 < argc; i++)
    {
        const std::wstring a = argv[i];
        if (a == L"--update")
            updateRoot = argv[i + 1];
        else if (a == L"--repo")
            s_repoName = argv[i + 1];
        else if (a == L"--sc4" || a == L"--sc5")
            discs[a == L"--sc5"] = argv[i + 1];
    }
    LocalFree(argv);
    s_updateMode = !updateRoot.empty();

    s_window = CreateWindowW(L"SCCSetup", kTitle,
                             WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN, CW_USEDEFAULT,
                             CW_USEDEFAULT, 100, 100, nullptr, nullptr, instance, nullptr);
    scc::theme::DarkTitleBar(s_window);
    LOGFONTW title = ncm.lfMessageFont;
    title.lfHeight = title.lfHeight * 3 / 2;
    title.lfWeight = FW_BOLD;
    s_titleFont = CreateFontIndirectW(&title);

    // Header: the icon, the name and what Setup does.
    HWND icon = Make(L"STATIC", L"", SS_ICON, 16, 12, 48, 48, 0);
    SendMessageW(icon, STM_SETICON,
                 WPARAM(LoadImageW(instance, MAKEINTRESOURCEW(1), IMAGE_ICON, 48, 48, LR_DEFAULTCOLOR)), 0);
    HWND name = Make(L"STATIC", L"SoulCalibur Collection Recompiled Setup", 0, 76, 14, 540, 26, 0);
    SendMessageW(name, WM_SETFONT, WPARAM(s_titleFont), TRUE);
    scc::theme::SetAccent(name);
    Make(L"STATIC",
         L"Builds SoulCalibur IV, V or both from your own discs. The build tools are downloaded if they aren't installed; "
         L"nothing from the games is downloaded.",
         0, 76, 40, 548, 32, 0);

    // 1. The games
    Make(L"BUTTON", L"Your discs", BS_GROUPBOX, 12, 78, 616, 130, kSourceGroup);
    HWND fromIso = Make(L"BUTTON", L"Disc images (.iso)", BS_AUTORADIOBUTTON | WS_GROUP | WS_TABSTOP, 28, 98, 150, 20, kFromIso);
    Make(L"BUTTON", L"Extracted disc folders", BS_AUTORADIOBUTTON, 190, 98, 190, 20, kFromFolder);
    SendMessageW(fromIso, BM_SETCHECK, BST_CHECKED, 0);
    for (int i = 0; i < 2; i++)
    {
        const int y = 122 + i * 30;
        Make(L"STATIC", kGames[i].name, 0, 28, y + 3, 100, 18, 0);
        Make(L"EDIT", discs[i].c_str(), WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP | WS_GROUP, 130, y, 386, 23, kGames[i].field);
        Make(L"BUTTON", L"Browse...", WS_TABSTOP, 524, y - 1, 88, 25, kGames[i].browse);
    }
    scc::theme::SetDim(Make(L"STATIC", L"", 0, 28, 184, 588, 18, kSourceNote));

    // 2. Where
    Make(L"BUTTON", L"Install folder", BS_GROUPBOX, 12, 216, 616, 74, 0);
    Make(L"EDIT", (s_updateMode ? updateRoot : DefaultFolder()).c_str(), WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, 28,
         238, 488, 23, kDir);
    Make(L"BUTTON", L"Browse...", WS_TABSTOP, 524, 237, 88, 25, kDirBrowse);
    scc::theme::SetDim(Make(L"STATIC", L"", 0, 28, 266, 588, 18, kFree));

    // 3. Options
    Make(L"BUTTON", L"When it's done", BS_GROUPBOX, 12, 298, 616, 86, 0);
    HWND sc = Make(L"BUTTON", L"Add a desktop shortcut to the launcher", BS_AUTOCHECKBOX | WS_TABSTOP, 28, 318, 580, 20, kShortcut);
    SendMessageW(sc, BM_SETCHECK, BST_CHECKED, 0);
    Make(L"BUTTON",
         L"Free up space: delete the build tools and leftovers (2-4 GB; the next update takes longer)",
         BS_AUTOCHECKBOX | WS_TABSTOP, 28, 338, 590, 20, kCleanup);
    Make(L"BUTTON", L"Delete the disc images once they're extracted (the games don't need them)",
         BS_AUTOCHECKBOX | WS_TABSTOP, 28, 358, 580, 20, kDeleteIso);

    // Progress and buttons
    Make(L"STATIC", L"Ready.", SS_LEFTNOWORDWRAP | SS_ENDELLIPSIS, 12, 398, 410, 20, kStatus);
    Make(L"BUTTON", L"Play", WS_TABSTOP, 434, 393, 90, 28, kPlay);
    ShowWindow(Item(kPlay), SW_HIDE);
    scc::theme::SetPrimary(Make(L"BUTTON", L"Install", BS_DEFPUSHBUTTON | WS_TABSTOP, 530, 393, 98, 28, kInstall));
    Make(PROGRESS_CLASSW, L"", 0, 12, 428, 504, 16, kProgress);
    Make(L"BUTTON", L"Show details", WS_TABSTOP, 524, 424, 104, 24, kDetails);
    Make(L"EDIT", L"", WS_BORDER | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL, 12, 456, 616, 228, kLog);
    SendMessageW(Item(kLog), EM_SETLIMITTEXT, 0, 0);
    UpdateSourceChoice();
    UpdateFreeSpace();
    Layout();
    RECT wr;
    GetWindowRect(s_window, &wr);
    SetWindowPos(s_window, nullptr, (GetSystemMetrics(SM_CXSCREEN) - (wr.right - wr.left)) / 2,
                 (GetSystemMetrics(SM_CYSCREEN) - (wr.bottom - wr.top)) / 3, 0, 0, SWP_NOSIZE | SWP_NOZORDER);

    // Already installed there: offer an update (no disc needed).
    if (const fs::path repo = RepoOf(Text(kDir)); HaveGame(repo, 0) || HaveGame(repo, 1))
        SetWindowTextW(Item(kStatus), L"Already installed here: Update gets the latest version and rebuilds.");

    ShowWindow(s_window, show);
    // --snapshot <file.png>: save a picture of the window and exit (CI checks the look).
    {
        int n = 0;
        LPWSTR* args = CommandLineToArgvW(GetCommandLineW(), &n);
        for (int i = 1; args && i + 1 < n; i++)
            if (std::wstring(args[i]) == L"--snapshot")
            {
                UpdateWindow(s_window);
                MSG pending;
                for (int k = 0; k < 50 && PeekMessageW(&pending, nullptr, 0, 0, PM_REMOVE); k++)
                {
                    TranslateMessage(&pending);
                    DispatchMessageW(&pending);
                }
                CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
                int code = scc::theme::SaveSnapshot(s_window, args[i + 1]) ? 0 : 1;
                LocalFree(args);
                return code;
            }
        LocalFree(args);
    }
    if (s_updateMode)
        PostMessageW(s_window, WM_COMMAND, kInstall, 0);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0))
    {
        if (IsDialogMessageW(s_window, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    CloseHandle(s_job);
    CoUninitialize();
    return 0;
}
