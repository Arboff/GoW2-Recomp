// gow2-setup: bring-your-own-ISO installer.
//
//   gow2-setup <path-to-your.iso> [--out <install dir>] [--force]
//
// What it does, in order:
//   1. Opens the user's ISO (single or dual layer) and reads SYSTEM.CNF.
//   2. Fingerprints the boot ELF (SHA-256) against known retail dumps.
//   3. Extracts ONLY the small boot files (ELF, IOP modules, TOC) into
//      <out>/game. The multi-gigabyte PAK archives are never copied; the game
//      streams them straight from the ISO at runtime.
//   4. Writes <out>/gow2recomp.ini (pointing at the ISO) and
//      <out>/recomp/<config>.toml for the static recompiler.
//
// Nothing from the disc is ever bundled with this project. Recompiled code is
// generated on the user's machine from the user's own copy.
#include "gow2/iso9660.h"
#include "gow2/known_dumps.h"
#include "gow2/paths.h"
#include "gow2/settings.h"
#include "gow2/sha256.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

namespace fs = std::filesystem;

namespace
{
    std::string upper(std::string s)
    {
        std::ranges::transform(s, s.begin(), [](unsigned char c) { return char(std::toupper(c)); });
        return s;
    }

    bool endsWith(const std::string &s, const std::string &suffix)
    {
        return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
    }

    // Files needed to boot and to recompile. Everything else stays on the ISO.
    bool shouldExtract(const gow2::iso::Entry &e, const std::string &bootElf)
    {
        if (e.directory || e.size > 64ull * 1024 * 1024)
            return false;
        const std::string name = upper(fs::path(e.path).filename().string());
        return name == upper(bootElf) || name == "SYSTEM.CNF" || endsWith(name, ".IRX") ||
               endsWith(name, ".IMG") || endsWith(name, ".TOC");
    }

    fs::path exeDir(const char *argv0)
    {
        std::error_code ec;
        fs::path p = fs::absolute(argv0, ec);
        return ec ? fs::current_path() : p.parent_path();
    }

    std::string tomlPath(const fs::path &p)
    {
        std::string s = gow2::toUtf8Generic(p); // forward slashes are valid on Windows and need no escaping
        return s;
    }

    bool writeRecompConfig(const fs::path &templateFile, const fs::path &outFile, const fs::path &elf,
                           const fs::path &generatedDir)
    {
        std::ifstream in(templateFile);
        if (!in)
            return false;
        std::stringstream buf;
        buf << in.rdbuf();
        std::string text = buf.str();

        auto replaceAll = [&text](const std::string &key, const std::string &value)
        {
            for (size_t pos = 0; (pos = text.find(key, pos)) != std::string::npos; pos += value.size())
                text.replace(pos, key.size(), value);
        };
        replaceAll("@ELF_PATH@", tomlPath(elf));
        replaceAll("@OUTPUT_DIR@", tomlPath(generatedDir));

        fs::create_directories(outFile.parent_path());
        std::ofstream out(outFile, std::ios::trunc);
        out << text;
        return bool(out);
    }

    void usage()
    {
        std::cout << "God of War II PC Recomp - setup\n\n"
                     "Usage: gow2-setup <your God of War II ISO> [--out <install dir>] [--force]\n\n"
                     "  --out    Where to install (default: folder containing this program)\n"
                     "  --force  Continue with an unrecognised executable (developers only)\n";
    }
}

int main(int argc, char **argv)
{
    fs::path isoPath;
    fs::path outDir = exeDir(argv[0]);
    bool force = false;

    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = argv[i];
        if (arg == "--out" && i + 1 < argc)
            outDir = gow2::fromUtf8(argv[++i]);
        else if (arg == "--force")
            force = true;
        else if (arg == "-h" || arg == "--help")
        {
            usage();
            return 0;
        }
        else
            isoPath = gow2::fromUtf8(arg);
    }
    if (isoPath.empty())
    {
        usage();
        return 2;
    }

    std::error_code ec;
    isoPath = fs::absolute(isoPath, ec);
    outDir = fs::absolute(outDir, ec);

    std::cout << "[1/4] Reading disc image: " << gow2::toUtf8(isoPath) << "\n";
    gow2::iso::Image image;
    std::string error;
    if (!image.open(isoPath, error))
    {
        std::cerr << "error: " << error << "\n";
        return 1;
    }
    std::cout << "      volume '" << image.volumeId() << "', " << image.imageSectors() << " sectors";
    if (image.layerBreak())
        std::cout << ", dual layer (break at sector " << *image.layerBreak() << ")";
    std::cout << "\n";

    const gow2::iso::Entry *cnf = image.find("/SYSTEM.CNF");
    std::vector<uint8_t> cnfData;
    if (!cnf || !image.readFile(*cnf, cnfData))
    {
        std::cerr << "error: SYSTEM.CNF not found. Is this a PS2 game disc?\n";
        return 1;
    }
    const auto bootElf = gow2::iso::parseBootElf(std::string(cnfData.begin(), cnfData.end()));
    if (!bootElf)
    {
        std::cerr << "error: SYSTEM.CNF has no BOOT2 line\n";
        return 1;
    }

    std::cout << "[2/4] Verifying " << *bootElf << "\n";
    const gow2::iso::Entry *elfEntry = image.find("/" + *bootElf);
    std::vector<uint8_t> elfData;
    if (!elfEntry || !image.readFile(*elfEntry, elfData) || elfData.size() < 4 ||
        std::memcmp(elfData.data(), "\x7f" "ELF", 4) != 0)
    {
        std::cerr << "error: boot executable missing or not an ELF\n";
        return 1;
    }
    const std::string hash = gow2::sha256Hex(elfData.data(), elfData.size());
    const gow2::KnownDump *dump = gow2::findDumpBySha256(hash);
    if (dump)
    {
        std::cout << "      " << dump->serial << " - God of War II, " << dump->region << " (verified)\n";
        if (!dump->supported && !force)
        {
            std::cerr << "error: this release is recognised but not supported yet\n";
            return 1;
        }
    }
    else
    {
        std::cerr << "      sha256 " << hash << " is not a known God of War II executable.\n";
        if (const auto *byName = gow2::findDumpByElfName(*bootElf))
            std::cerr << "      The name matches " << byName->serial << " but the contents differ (modified or bad dump?).\n";
        if (!force)
        {
            std::cerr << "error: refusing to continue. Re-dump your disc, or pass --force if you are porting a new region.\n";
            return 1;
        }
        std::cerr << "      --force given, continuing.\n";
    }

    std::cout << "[3/4] Extracting boot files to " << gow2::toUtf8(outDir / "game") << "\n";
    const fs::path gameDir = outDir / "game";
    for (const auto &e : image.entries())
    {
        if (!shouldExtract(e, *bootElf))
            continue;
        const fs::path rel = gow2::fromUtf8(e.path.substr(1));
        if (!image.extractFile(e, gameDir / rel, error))
        {
            std::cerr << "error: " << error << "\n";
            return 1;
        }
        std::cout << "      " << gow2::toUtf8Generic(rel) << " (" << e.size << " bytes)\n";
    }

    std::cout << "[4/4] Writing configuration\n";
    gow2::Settings settings;
    const fs::path iniPath = outDir / "gow2recomp.ini";
    gow2::loadSettings(iniPath, settings); // keep the user's existing video/input choices
    settings.isoPath = isoPath;
    settings.gameDir = gameDir;
    settings.bootElf = *bootElf;
    if (!gow2::saveSettings(iniPath, settings))
    {
        std::cerr << "error: cannot write " << gow2::toUtf8(iniPath) << "\n";
        return 1;
    }
    std::cout << "      " << gow2::toUtf8(iniPath) << "\n";

    const std::string configName = dump ? std::string(dump->configName) : "gow2_sces54206";
    const fs::path templateFile = exeDir(argv[0]) / "config" / (configName + ".toml.in");
    const fs::path recompToml = outDir / "recomp" / (configName + ".toml");
    // The build uses the one config it finds here: drop the one left by a disc of another region.
    std::error_code ignored;
    if (fs::is_directory(recompToml.parent_path(), ignored))
        for (const auto &entry : fs::directory_iterator(recompToml.parent_path(), ignored))
            if (entry.path().extension() == ".toml" && entry.path() != recompToml)
                fs::remove(entry.path(), ignored);
    if (writeRecompConfig(templateFile, recompToml, gameDir / *bootElf, outDir / "generated"))
        std::cout << "      " << gow2::toUtf8(recompToml) << "\n";
    else
        std::cout << "      (no recompiler template at " << gow2::toUtf8(templateFile) << "; skipped)\n";

    std::cout << "\nDone. Next: run scripts/build.ps1 to recompile and build the game.\n";
    return 0;
}
