#include "test_framework.hpp"
#include "resource/asset_package.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <zlib.h>

TEST(p35_package, large_entry_crc_size_and_overwrite)
{
    namespace fs = std::filesystem;
    auto root = fs::temp_directory_path() / ("genesis_extract_" +
                std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!fs::create_directory(root)) { CHECK(false); return; }
    const auto path = root / "boot.gpkg";
    const auto target = root / "cache" / "media" / "clip.mp4";
    const std::string name = "media/clip.mp4";
    std::vector<uint8_t> raw(2 * 1024 * 1024 + 13);
    for (size_t i = 0; i < raw.size(); ++i) raw[i] = static_cast<uint8_t>(i);
    const auto crc = crc32(0, raw.data(), static_cast<uInt>(raw.size()));
    std::vector<uint8_t> compressed(compressBound(raw.size()));
    uLongf size = compressed.size();
    CHECK(compress(compressed.data(), &size, raw.data(), raw.size()) == Z_OK);
    compressed.resize(size);
    auto extract = [&](bool deflate, uint32_t length, uint32_t checksum) {
        const auto &data = deflate ? compressed : raw;
        std::ofstream output(path, std::ios::binary);
        auto u32 = [&](uint32_t value) {
            for (unsigned i = 0; i < 4; ++i) output.put(static_cast<char>(value >> (8 * i)));
        };
        output << "GENPKG01";
        u32(1); u32(1); u32(2); output << "{}";
        u32(name.size()); output << name;
        u32(0); u32(data.size()); u32(length); u32(checksum); u32(deflate ? 1 : 0);
        u32(data.size());
        output.write(reinterpret_cast<const char *>(data.data()), data.size());
        output.close();
        Genesis::AssetPackage pack;
        CHECK(pack.loadFromFile(path.string()));
        Genesis::AssetPackage copy = pack;
        pack.clear();
        return copy.extractAll((root / "cache").string());
    };
    for (bool deflate : {false, true})
    {
        CHECK(extract(deflate, raw.size(), crc));
        CHECK(!extract(deflate, raw.size(), crc ^ 1));
        CHECK(!extract(deflate, raw.size() - 1, crc));
        CHECK(!extract(deflate, raw.size() + 1, crc));
        CHECK(!fs::exists(target.string() + ".extracting"));
        std::ifstream input(target, std::ios::binary);
        std::vector<uint8_t> actual(raw.size());
        input.read(reinterpret_cast<char *>(actual.data()), actual.size());
        CHECK(input && actual == raw && input.peek() == EOF);
    }
    fs::remove_all(root);
}

TEST(m25_mobile, verified_extraction_rejects_incomplete_stale_and_linked_files)
{
    namespace fs = std::filesystem;
    const auto dir = fs::temp_directory_path() / ("genesis_m25_" +
                     std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!fs::create_directory(dir)) { CHECK(false); return; }
    const auto root = dir / "cache";
    Genesis::AssetPackage package;
    CHECK(package.loadFromFile(std::string(GENESIS_ASSET_DIR) + "/packages/gomoku.gpkg"));
    CHECK(!package.matchesExtraction(root.string()));
    CHECK(package.extractAll(root.string()));
    CHECK(package.matchesExtraction(root.string()));
    if (!package.entries().empty())
    {
        const auto file = root / package.entries().front().path;
        const auto moved = dir / "same-data";
        fs::rename(file, moved);
        CHECK(!package.matchesExtraction(root.string()));
        std::error_code ec;
        fs::create_symlink(moved, file, ec);
        if (!ec)
        {
            CHECK(!package.matchesExtraction(root.string()));
            fs::remove(file);
        }
        fs::rename(moved, file);
        std::ofstream(root / "obsolete.lua") << "return true";
        CHECK(!package.matchesExtraction(root.string()));
        fs::remove(root / "obsolete.lua");
        CHECK(package.matchesExtraction(root.string()));
        std::fstream stream(file, std::ios::in | std::ios::out | std::ios::binary);
        const auto byte = stream.get();
        stream.seekp(0);
        stream.put(static_cast<char>(byte ^ 1));
        stream.close();
        CHECK(!package.matchesExtraction(root.string()));
    }
    fs::remove_all(dir);
}
