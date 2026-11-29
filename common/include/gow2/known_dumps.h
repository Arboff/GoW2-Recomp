// Known-good God of War II retail executables.
//
// Static recompilation output is tied to one exact executable build: function
// addresses, overrides and patches differ between regions and revisions. The
// installer only accepts dumps listed here (or --force for bring-up of a new
// region). Only hashes are stored here, never game data.
#pragma once

#include <array>
#include <string_view>

namespace gow2
{
    struct KnownDump
    {
        std::string_view serial;     // "SCES-54206"
        std::string_view bootElf;    // file name in SYSTEM.CNF BOOT2
        std::string_view region;
        std::string_view elfSha256;  // lower-case hex of the boot ELF
        std::string_view configName; // recomp config under config/
        bool supported;              // false = recognised but not yet ported
    };

    inline constexpr std::array kKnownDumps{
        KnownDump{"SCES-54206", "SCES_542.06", "Europe (En,Fr,De,Es,It,Ru)",
                  "eb224cb4e8c1286c7af70366d272ce8dfc3b1d31cefd31537f4d9f8ce9e898ed",
                  "gow2_sces54206", true},
        // NTSC-U, disc version 1.01 (SYSTEM.CNF "VER = 1.01"), 2,125,688-byte ELF.
        KnownDump{"SCUS-97481", "SCUS_974.81", "USA",
                  "fd403603be46dea70d130695820d28b3f31de6d7e48484a5f006398a605f7dd6",
                  "gow2_scus97481", true},
    };

    inline const KnownDump *findDumpBySha256(std::string_view hex)
    {
        for (const auto &d : kKnownDumps)
            if (d.elfSha256 == hex)
                return &d;
        return nullptr;
    }

    inline const KnownDump *findDumpByElfName(std::string_view name)
    {
        for (const auto &d : kKnownDumps)
            if (d.bootElf == name)
                return &d;
        return nullptr;
    }
}
