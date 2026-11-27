// Small OS helpers kept out of raylib translation units (windows.h and
// raylib.h declare clashing names such as CloseWindow and Rectangle).
#pragma once

#include <filesystem>
#include <string>

namespace gow2::platform
{
    std::filesystem::path executableDir();
    std::filesystem::path userDataDir(); // %APPDATA%\GoW2Recomp on Windows
    void showError(const std::string &utf8Message);
    void setEnvironment(const char *name, const char *value); // process environment, before the runtime starts
}
