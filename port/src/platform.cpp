#include "platform.h"

#include <cstdlib>
#include <iostream>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shlobj.h>
#endif

namespace gow2::platform
{
    std::filesystem::path executableDir()
    {
#if defined(_WIN32)
        wchar_t buf[MAX_PATH * 4];
        const DWORD n = GetModuleFileNameW(nullptr, buf, DWORD(std::size(buf)));
        if (n > 0 && n < std::size(buf))
            return std::filesystem::path(buf).parent_path();
#endif
        return std::filesystem::current_path();
    }

    std::filesystem::path userDataDir()
    {
#if defined(_WIN32)
        PWSTR roaming = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &roaming)))
        {
            std::filesystem::path p = std::filesystem::path(roaming) / L"GoW2Recomp";
            CoTaskMemFree(roaming);
            return p;
        }
#else
        if (const char *home = std::getenv("HOME"))
            return std::filesystem::path(home) / ".local" / "share" / "GoW2Recomp";
#endif
        return executableDir() / "userdata";
    }

    void setEnvironment(const char *name, const char *value)
    {
#if defined(_WIN32)
        _putenv_s(name, value);
#else
        setenv(name, value, 1);
#endif
    }

    void showError(const std::string &utf8Message)
    {
        std::cerr << "error: " << utf8Message << std::endl;
#if defined(_WIN32)
        const int len = MultiByteToWideChar(CP_UTF8, 0, utf8Message.c_str(), -1, nullptr, 0);
        std::wstring w(size_t(len > 0 ? len : 1), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, utf8Message.c_str(), -1, w.data(), len);
        MessageBoxW(nullptr, w.c_str(), L"God of War II PC Recomp", MB_ICONERROR | MB_OK);
#endif
    }
}
