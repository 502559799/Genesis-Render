#pragma once
#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>
#include <zlib.h>

namespace Genesis::GVT
{
    constexpr unsigned Tile = 128, Payload = 126, Table = 64, Slots = 8, Capacity = Slots * Slots;
    constexpr uint64_t AtlasBytes = Slots * Tile * (Slots * Tile + Table) * 4;
    constexpr unsigned PageBytes = Tile * Tile * 4, TableBytes = Table * Table * 4;
    using Bytes = std::vector<uint8_t>;
    inline uint32_t base(unsigned n)
    {
        return (n * n - 1) / 3;
    }
    inline uint32_t le32(const uint8_t *p)
    {
        return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
    }

    struct Entry
    {
        uint32_t offset, size, crc;
    };
    struct Source
    {
        // The render thread opens and reads the root once. Thereafter the
        // single streaming worker alone reads this handle. Atomic replacement
        // cannot mix a previous generation's index with a new file.
        std::ifstream file;
        std::string path;
        unsigned grid = 0;
        std::vector<Entry> entries;
        bool open(const std::string &name)
        {
            path = name;
            file.close();
            file.clear();
            entries.clear();
            file.open(name, std::ios::binary | std::ios::ate);
            if (!file)
                return false;
            auto length = file.tellg();
            file.seekg(0);
            uint8_t header[12];
            if (!file.read((char *)header, 12) || std::memcmp(header, "GVT1", 4))
                return false;
            grid = le32(header + 4);
            if (grid < 2 || grid > Table || (grid & (grid - 1)))
                return false;
            uint32_t count = le32(header + 8);
            if (count != base(grid * 2))
                return false;
            entries.reserve(count);
            uint32_t offset = 12 + count * 8;
            for (unsigned i = 0; i < count; ++i)
            {
                if (!file.read((char *)header, 8))
                    return false;
                unsigned len = le32(header);
                if (!len || len > compressBound(PageBytes))
                    return false;
                entries.push_back({offset, len, le32(header + 4)});
                offset += len;
            }
            return std::streamoff(length) == offset;
        }
        Bytes read(unsigned id)
        {
            if (id >= entries.size())
                return {};
            const auto &e = entries[id];
            file.clear();
            Bytes zipped(e.size);
            if (!file.seekg(e.offset).read((char *)zipped.data(), e.size))
                return {};
            Bytes page(PageBytes);
            uLongf size = page.size();
            if (uncompress(page.data(), &size, zipped.data(), zipped.size()) != Z_OK || size != PageBytes ||
                crc32(0, page.data(), size) != e.crc)
                return {};
            return page;
        }
    };
} // namespace Genesis::GVT
