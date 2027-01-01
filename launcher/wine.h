// Running under Wine or Proton (Steam Deck, Bazzite, other Linux). The games and the launcher run there,
// but Setup's build doesn't: it needs Windows' own tools (tar.exe to unpack what it downloads, git, ...),
// which Wine doesn't have. On Linux the build is made with tools/build.py instead (docs/linux.md).
#pragma once

#include <windows.h>

#include <filesystem>
#include <string>

namespace scc::wine
{
    inline constexpr wchar_t kLinuxGuide[] =
        L"https://github.com/zonehammer/SoulCaliburCollection-Recomp/blob/main/docs/linux.md";

    // Wine's ntdll has wine_get_version; Windows' doesn't.
    inline bool Running()
    {
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        return ntdll && GetProcAddress(ntdll, "wine_get_version");
    }

    // The Linux path of a folder (Z:\home\me\x -> /home/me/x), or the Windows one if Wine can't say.
    inline std::wstring LinuxPath(const std::filesystem::path& path)
    {
        using UnixName = char*(CDECL*)(const wchar_t*);
        auto unixName = reinterpret_cast<UnixName>(
            reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "wine_get_unix_file_name")));
        char* name = unixName ? unixName(path.c_str()) : nullptr;
        if (!name)
            return path.wstring();
        std::wstring wide;
        int n = MultiByteToWideChar(CP_UTF8, 0, name, -1, nullptr, 0);
        if (n > 1)
        {
            wide.resize(n - 1);
            MultiByteToWideChar(CP_UTF8, 0, name, -1, wide.data(), n);
        }
        HeapFree(GetProcessHeap(), 0, name);
        return wide.empty() ? path.wstring() : wide;
    }
}
