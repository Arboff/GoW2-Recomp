#include "gow2/iso9660.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>

namespace gow2::iso
{
    namespace
    {
        uint32_t le32(const uint8_t *p)
        {
            return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
        }

        std::string upper(std::string_view s)
        {
            std::string out(s);
            std::ranges::transform(out, out.begin(), [](unsigned char c) { return char(std::toupper(c)); });
            return out;
        }

        std::string trimRight(std::string s)
        {
            while (!s.empty() && (s.back() == ' ' || s.back() == '\0'))
                s.pop_back();
            return s;
        }

        bool isPvd(const uint8_t *sector)
        {
            return sector[0] == 1 && std::memcmp(sector + 1, "CD001", 5) == 0;
        }
    }

    bool Image::open(const std::filesystem::path &path, std::string &error)
    {
        m_entries.clear();
        m_layerBreak.reset();
        m_file.open(path, std::ios::binary);
        if (!m_file)
        {
            error = "cannot open image";
            return false;
        }

        std::error_code ec;
        const uint64_t bytes = std::filesystem::file_size(path, ec);
        if (ec || bytes < 17ull * kSectorSize)
        {
            error = "image is too small to be a PS2 disc";
            return false;
        }
        m_imageSectors = bytes / kSectorSize;

        if (!readVolume(16, 0, 0, error))
            return false;

        // DVD9: layer 0 volume space size == layer break; layer 1 PVD is 16 sectors later.
        std::array<uint8_t, kSectorSize> pvd{};
        if (!readSectors(16, 1, pvd.data()))
        {
            error = "cannot read primary volume descriptor";
            return false;
        }
        const uint32_t layer0Sectors = le32(pvd.data() + 80);
        if (uint64_t(layer0Sectors) + 16 < m_imageSectors)
        {
            std::array<uint8_t, kSectorSize> l1{};
            if (readSectors(layer0Sectors, 1, l1.data()) && isPvd(l1.data()))
            {
                // Some dumpers record the layer-0 size as break+16; accept the PVD where we find it.
                const uint32_t base = layer0Sectors - 16;
                m_layerBreak = base;
                std::string ignored;
                readVolume(layer0Sectors, base, 1, ignored);
            }
            else if (readSectors(layer0Sectors + 16, 1, l1.data()) && isPvd(l1.data()))
            {
                m_layerBreak = layer0Sectors;
                std::string ignored;
                readVolume(layer0Sectors + 16, layer0Sectors, 1, ignored);
            }
        }
        return true;
    }

    bool Image::readVolume(uint32_t pvdSector, uint32_t lbaBase, int layer, std::string &error)
    {
        std::array<uint8_t, kSectorSize> pvd{};
        if (!readSectors(pvdSector, 1, pvd.data()) || !isPvd(pvd.data()))
        {
            error = "no ISO9660 primary volume descriptor (not a PS2 DVD image?)";
            return false;
        }
        if (layer == 0)
            m_volumeId = trimRight(std::string(reinterpret_cast<const char *>(pvd.data() + 40), 32));

        const uint8_t *root = pvd.data() + 156;
        walkDirectory(lbaBase, le32(root + 2), le32(root + 10), "", layer, 0);
        return true;
    }

    void Image::walkDirectory(uint32_t lbaBase, uint32_t dirLba, uint32_t dirSize, const std::string &prefix,
                              int layer, int depth)
    {
        if (depth > 16 || dirSize == 0 || dirSize > 16u * 1024u * 1024u)
            return;

        std::vector<uint8_t> data((dirSize + kSectorSize - 1) / kSectorSize * kSectorSize);
        if (!readSectors(lbaBase + dirLba, uint32_t(data.size() / kSectorSize), data.data()))
            return;

        size_t i = 0;
        while (i < dirSize)
        {
            const uint8_t len = data[i];
            if (len == 0)
            {
                i = (i / kSectorSize + 1) * kSectorSize; // records never straddle sectors
                continue;
            }
            if (i + len > data.size() || len < 34)
                break;

            const uint8_t *rec = data.data() + i;
            const uint8_t nameLen = rec[32];
            std::string name(reinterpret_cast<const char *>(rec + 33), nameLen);
            i += len;

            if (nameLen == 1 && (name[0] == '\0' || name[0] == '\1'))
                continue;
            if (const auto semi = name.find(';'); semi != std::string::npos)
                name.resize(semi);

            Entry e;
            e.path = prefix + "/" + name;
            e.absoluteLba = lbaBase + le32(rec + 2);
            e.size = le32(rec + 10);
            e.directory = (rec[25] & 0x02) != 0;
            e.layer = layer;
            m_entries.push_back(e);

            if (e.directory)
                walkDirectory(lbaBase, le32(rec + 2), le32(rec + 10), e.path, layer, depth + 1);
        }
    }

    const Entry *Image::find(std::string_view path) const
    {
        std::string want = upper(path);
        if (want.empty() || want.front() != '/')
            want.insert(want.begin(), '/');
        for (const Entry &e : m_entries)
        {
            if (upper(e.path) == want)
                return &e;
        }
        return nullptr;
    }

    bool Image::readSectors(uint32_t lba, uint32_t count, void *dst)
    {
        if (uint64_t(lba) + count > m_imageSectors)
            return false;
        m_file.clear();
        m_file.seekg(std::streamoff(uint64_t(lba) * kSectorSize));
        m_file.read(static_cast<char *>(dst), std::streamsize(uint64_t(count) * kSectorSize));
        return bool(m_file);
    }

    bool Image::readFile(const Entry &entry, std::vector<uint8_t> &out)
    {
        if (entry.directory || entry.size > 512ull * 1024 * 1024)
            return false;
        const uint32_t sectors = uint32_t((entry.size + kSectorSize - 1) / kSectorSize);
        out.resize(size_t(sectors) * kSectorSize);
        if (sectors && !readSectors(entry.absoluteLba, sectors, out.data()))
            return false;
        out.resize(size_t(entry.size));
        return true;
    }

    bool Image::extractFile(const Entry &entry, const std::filesystem::path &dst, std::string &error)
    {
        std::filesystem::create_directories(dst.parent_path());
        std::ofstream out(dst, std::ios::binary | std::ios::trunc);
        if (!out)
        {
            error = "cannot write " + dst.string();
            return false;
        }

        constexpr uint32_t kChunk = 512; // sectors (1 MiB)
        std::vector<uint8_t> buf(size_t(kChunk) * kSectorSize);
        uint64_t remaining = entry.size;
        uint32_t lba = entry.absoluteLba;
        while (remaining)
        {
            const uint32_t sectors = uint32_t(std::min<uint64_t>(kChunk, (remaining + kSectorSize - 1) / kSectorSize));
            if (!readSectors(lba, sectors, buf.data()))
            {
                error = "read error at sector " + std::to_string(lba);
                return false;
            }
            const uint64_t n = std::min<uint64_t>(remaining, uint64_t(sectors) * kSectorSize);
            out.write(reinterpret_cast<const char *>(buf.data()), std::streamsize(n));
            remaining -= n;
            lba += sectors;
        }
        return bool(out);
    }

    std::optional<std::string> parseBootElf(const std::string &systemCnf)
    {
        // BOOT2 = cdrom0:\SCES_542.06;1
        const auto pos = upper(systemCnf).find("BOOT2");
        if (pos == std::string::npos)
            return std::nullopt;
        auto line = systemCnf.substr(pos, systemCnf.find_first_of("\r\n", pos) - pos);
        auto start = line.find_last_of("\\/:");
        if (start == std::string::npos)
            return std::nullopt;
        std::string name = line.substr(start + 1);
        if (const auto semi = name.find(';'); semi != std::string::npos)
            name.resize(semi);
        while (!name.empty() && std::isspace(static_cast<unsigned char>(name.back())))
            name.pop_back();
        if (name.empty())
            return std::nullopt;
        return name;
    }
}
