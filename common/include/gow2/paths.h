#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace gow2
{
    // UTF-8 <-> path conversion that works with C++20's char8_t u8string().
    inline std::string toUtf8(const std::filesystem::path &p)
    {
        const std::u8string s = p.u8string();
        return std::string(s.begin(), s.end());
    }

    inline std::string toUtf8Generic(const std::filesystem::path &p)
    {
        const std::u8string s = p.generic_u8string();
        return std::string(s.begin(), s.end());
    }

    inline std::filesystem::path fromUtf8(std::string_view s)
    {
        return std::filesystem::path(std::u8string(s.begin(), s.end()));
    }
}
