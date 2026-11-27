// Minimal read-only ISO9660 reader for PS2 DVD images.
//
// Handles single-layer (DVD5) and dual-layer (DVD9) PS2 dumps. On a DVD9 dump
// the second layer carries its own Primary Volume Descriptor 16 sectors after
// the layer break, and every LBA in that layer's directory tree is relative to
// the layer break. GoW2 is such a disc: PART1.PAK lives on layer 0 and
// PART2.PAK on layer 1.
#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

namespace gow2::iso
{
    constexpr uint32_t kSectorSize = 2048;

    struct Entry
    {
        std::string path;      // "/SCES_542.06" (version suffix ";1" stripped)
        uint32_t absoluteLba;  // sector in the image file (layer offset applied)
        uint64_t size;
        bool directory;
        int layer;             // 0 or 1
    };

    class Image
    {
    public:
        bool open(const std::filesystem::path &path, std::string &error);

        [[nodiscard]] const std::string &volumeId() const { return m_volumeId; }
        [[nodiscard]] uint64_t imageSectors() const { return m_imageSectors; }
        [[nodiscard]] std::optional<uint32_t> layerBreak() const { return m_layerBreak; }
        [[nodiscard]] const std::vector<Entry> &entries() const { return m_entries; }

        // Case-insensitive lookup, path like "/SYSTEM.CNF" or "SYSTEM.CNF".
        [[nodiscard]] const Entry *find(std::string_view path) const;

        bool readSectors(uint32_t lba, uint32_t count, void *dst);
        bool readFile(const Entry &entry, std::vector<uint8_t> &out);
        // Streams a file to disk without loading it fully into memory.
        bool extractFile(const Entry &entry, const std::filesystem::path &dst, std::string &error);

    private:
        bool readVolume(uint32_t pvdSector, uint32_t lbaBase, int layer, std::string &error);
        void walkDirectory(uint32_t lbaBase, uint32_t dirLba, uint32_t dirSize, const std::string &prefix,
                           int layer, int depth);

        std::ifstream m_file;
        std::string m_volumeId;
        uint64_t m_imageSectors = 0;
        std::optional<uint32_t> m_layerBreak;
        std::vector<Entry> m_entries;
    };

    // Parses SYSTEM.CNF and returns the BOOT2 executable name ("SCES_542.06").
    std::optional<std::string> parseBootElf(const std::string &systemCnf);
}
