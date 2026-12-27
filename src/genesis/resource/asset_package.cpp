/*
 * Genesis Render - runtime asset package implementation
 */
#include "resource/asset_package.hpp"

#include "foundation_layer/genesis_log.hpp"
#include "resource/resource_types.hpp"

#include "external/json.hpp"

#include <zlib.h>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unordered_map>
#if defined(__ANDROID__) && defined(GENESIS_MOBILE)
#include "platform_layer/android_asset.hpp"
#endif
#if defined(GENESIS_MOBILE)
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace Genesis
{
    namespace
    {
        constexpr char kMagic[8] = {'G', 'E', 'N', 'P', 'K', 'G', '0', '1'};
        constexpr uint32_t kVersion = 1;
        constexpr uint32_t kMaxPackageSize = 2u * 1024u * 1024u * 1024u;

        uint32_t readU32(const uint8_t *p)
        {
            return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
        }

        bool safeRelativePath(const std::string &path)
        {
            if (path.empty() || path[0] == '/' || path[0] == '\\') return false;
            if (path.find(':') != std::string::npos) return false;
            std::string part;
            std::istringstream stream(path);
            while (std::getline(stream, part, '/'))
                if (part == "..") return false;
            return true;
        }

        uint32_t crcOf(const uint8_t *data, size_t size)
        {
            uLong crc = crc32(0L, Z_NULL, 0);
            crc = crc32(crc, data, (uInt)size);
            return (uint32_t)crc;
        }

        std::shared_ptr<const uint8_t> packageBytes(const std::string &path, size_t &size)
        {
#if defined(GENESIS_MOBILE)
#if defined(__ANDROID__)
            if (path == "apk://genesis/boot.gpkg")
            {
                std::string staged;
                auto mapped = Platform::openAndroidBootAsset(size, staged);
                if (mapped || staged.empty()) return mapped;
                return packageBytes(staged, size);
            }
#endif
            if (std::filesystem::path(path).filename() == "boot.gpkg")
            {
                const int fd = ::open(path.c_str(), O_RDONLY);
                if (fd >= 0)
                {
                    struct stat st{};
                    void *mapping = MAP_FAILED;
                    if (::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 && st.st_size <= kMaxPackageSize)
                    {
                        size = size_t(st.st_size);
                        mapping = ::mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
                    }
                    ::close(fd);
                    if (mapping != MAP_FAILED)
                        return {static_cast<const uint8_t *>(mapping),
                                [mapping, size](const uint8_t *) { ::munmap(mapping, size); }};
                }
            }
#endif
            auto owned = std::make_shared<std::vector<uint8_t>>();
            if (!ResourceIO::readFile(path, *owned)) return {};
            size = owned->size();
            return {owned, owned->data()};
        }

        // A cooked clip can be much larger than its compressed entry. Never
        // materialize that second full-size copy just to write it to disk.
        bool inflateFile(const PackageEntry &e, const uint8_t *src, const std::filesystem::path &target)
        {
            namespace fs = std::filesystem;
            std::error_code ec;
            auto scratch = target;
            scratch += ".extracting";
            if (!fs::create_directory(scratch, ec)) return false;
            const auto temp = scratch / "data";
            std::ofstream out(temp, std::ios::binary);
            z_stream z{};
            z.next_in = const_cast<Bytef *>(src);
            z.avail_in = e.stored_size;
            bool ok = false;
            if (out && inflateInit(&z) == Z_OK)
            {
                std::vector<uint8_t> chunk(64 * 1024);
                uLong crc = crc32(0, Z_NULL, 0);
                int status;
                do
                {
                    z.next_out = chunk.data();
                    z.avail_out = static_cast<uInt>(chunk.size());
                    status = inflate(&z, Z_NO_FLUSH);
                    if (z.total_out > e.raw_size) break;
                    const auto n = static_cast<uInt>(chunk.size()) - z.avail_out;
                    crc = crc32(crc, chunk.data(), n);
                    out.write(reinterpret_cast<const char *>(chunk.data()), n);
                } while (status == Z_OK && out);
                ok = status == Z_STREAM_END && z.total_out == e.raw_size && crc == e.crc32;
                inflateEnd(&z);
            }
            out.close();
            if (ok && out) fs::rename(temp, target, ec);
            ok = ok && out && !ec;
            if (!ok) fs::remove(temp, ec);
            fs::remove(scratch, ec);
            return ok;
        }
    } // namespace

    bool AssetPackage::looksLikePackage(const std::string &path)
    {
        std::ifstream f(path, std::ios::binary);
        if (!f.is_open()) return false;
        char magic[8] = {0};
        f.read(magic, 8);
        return f.gcount() == 8 && std::memcmp(magic, kMagic, 8) == 0;
    }

    void AssetPackage::clear()
    {
        loaded_ = false;
        source_path_.clear();
        name_.clear();
        manifest_json_.clear();
        blob_.reset();
        entries_.clear();
        data_offset_ = 0;
    }

    bool AssetPackage::loadFromFile(const std::string &path, std::string *error)
    {
        clear();
        size_t size = 0;
        blob_ = packageBytes(path, size);
        if (!blob_)
        {
            if (error) *error = "cannot read package: " + path;
            return false;
        }
        const auto *bytes = blob_.get();
        if (size < 20 || std::memcmp(bytes, kMagic, 8) != 0)
        {
            if (error) *error = "not a Genesis package (bad magic): " + path;
            clear();
            return false;
        }
        size_t cursor = 8;
        auto need = [&](size_t n) { return n <= size - cursor; };
        if (!need(12))
        {
            if (error) *error = "truncated package header";
            clear();
            return false;
        }
        const uint32_t version = readU32(bytes + cursor); cursor += 4;
        const uint32_t count = readU32(bytes + cursor); cursor += 4;
        const uint32_t manifest_size = readU32(bytes + cursor); cursor += 4;
        if (version != kVersion)
        {
            if (error) *error = "unsupported package version";
            clear();
            return false;
        }
        if (size > kMaxPackageSize || count > 100000)
        {
            if (error) *error = "package is absurdly large";
            clear();
            return false;
        }
        if (!need(manifest_size))
        {
            if (error) *error = "truncated manifest";
            clear();
            return false;
        }
        manifest_json_.assign(reinterpret_cast<const char *>(bytes + cursor), manifest_size);
        cursor += manifest_size;

        entries_.reserve(count);
        for (uint32_t i = 0; i < count; ++i)
        {
            if (!need(4)) { if (error) *error = "truncated entry table"; clear(); return false; }
            const uint32_t path_size = readU32(bytes + cursor); cursor += 4;
            if (path_size == 0 || path_size > 4096 || !need((size_t)path_size + 20))
            {
                if (error) *error = "invalid package entry";
                clear();
                return false;
            }
            PackageEntry e;
            e.path.assign(reinterpret_cast<const char *>(bytes + cursor), path_size);
            cursor += path_size;
            e.offset = readU32(bytes + cursor); cursor += 4;
            e.stored_size = readU32(bytes + cursor); cursor += 4;
            e.raw_size = readU32(bytes + cursor); cursor += 4;
            e.crc32 = readU32(bytes + cursor); cursor += 4;
            e.compressed = bytes[cursor] != 0;
            cursor += 4; // compression + 3 reserved
            if (!safeRelativePath(e.path))
            {
                if (error) *error = "unsafe path in package: " + e.path;
                clear();
                return false;
            }
            entries_.push_back(std::move(e));
        }
        if (!need(4))
        {
            if (error) *error = "truncated data size";
            clear();
            return false;
        }
        data_offset_ = (uint32_t)cursor + 4;
        const uint32_t data_size = readU32(bytes + cursor);
        if ((uint64_t)data_offset_ + data_size > size)
        {
            if (error) *error = "truncated package data";
            clear();
            return false;
        }
        for (const PackageEntry &e : entries_)
        {
            if ((uint64_t)e.offset + e.stored_size > data_size)
            {
                if (error) *error = "entry outside the data blob: " + e.path;
                clear();
                return false;
            }
        }

        source_path_ = path;
        name_ = ResourceIO::pathFilename(path);
        const size_t dot = name_.find_last_of('.');
        if (dot != std::string::npos) name_ = name_.substr(0, dot);
        try
        {
            nlohmann::json manifest = nlohmann::json::parse(manifest_json_);
            if (manifest.contains("name") && manifest["name"].is_string()) name_ = manifest["name"].get<std::string>();
        }
        catch (const std::exception &)
        {
            // The manifest is still exposed as text; only the optional name
            // field is lost.
        }
        loaded_ = true;
        GEN_LOG_INFO("[Package] loaded '%s' (%zu files, %.1f KB raw)", name_.c_str(), entries_.size(),
                     totalRawBytes() / 1024.0);
        return true;
    }

    const PackageEntry *AssetPackage::find(const std::string &path) const
    {
        for (const PackageEntry &e : entries_)
            if (e.path == path) return &e;
        return nullptr;
    }

    bool AssetPackage::read(const std::string &path, std::vector<uint8_t> &out) const
    {
        const PackageEntry *e = find(path);
        if (!e) return false;
        const uint8_t *src = blob_.get() + data_offset_ + e->offset;
        if (!e->compressed)
        {
            out.assign(src, src + e->stored_size);
        }
        else
        {
            out.resize(e->raw_size);
            uLongf dest_len = e->raw_size;
            if (uncompress(out.data(), &dest_len, src, e->stored_size) != Z_OK || dest_len != e->raw_size)
            {
                GEN_LOG_ERROR("[Package] inflate failed for %s", path.c_str());
                out.clear();
                return false;
            }
        }
        if (out.size() != e->raw_size || crcOf(out.data(), out.size()) != e->crc32)
        {
            GEN_LOG_ERROR("[Package] CRC mismatch for %s", path.c_str());
            out.clear();
            return false;
        }
        return true;
    }

    bool AssetPackage::readText(const std::string &path, std::string &out) const
    {
        std::vector<uint8_t> data;
        if (!read(path, data)) return false;
        out.assign(reinterpret_cast<const char *>(data.data()), data.size());
        return true;
    }

    bool AssetPackage::matchesExtraction(const std::string &dir) const
    {
        namespace fs = std::filesystem;
        const fs::path root(dir);
        std::error_code ec;
        if (!loaded_ || !fs::is_directory(fs::symlink_status(root, ec))) return false;
        // Never trust a stamp alone. Reject extra files (including stale scripts),
        // links, partial writes and equal-size changes after an app update.
        std::unordered_map<std::string, const PackageEntry *> pending;
        for (const auto &e : entries_)
            if (!pending.emplace(e.path, &e).second) return false;
        std::vector<uint8_t> chunk(64 * 1024);
        for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
        {
            const auto status = it->symlink_status(ec);
            if (ec) return false;
            if (fs::is_directory(status)) continue;
            if (!fs::is_regular_file(status)) return false;
            const auto found = pending.find(it->path().lexically_relative(root).generic_string());
            if (found == pending.end() || it->file_size(ec) != found->second->raw_size || ec) return false;
            std::ifstream file(it->path(), std::ios::binary);
            if (!file) return false;
            uLong crc = crc32(0, Z_NULL, 0);
            for (size_t left = found->second->raw_size; left; )
            {
                const size_t n = std::min(left, chunk.size());
                if (!file.read(reinterpret_cast<char *>(chunk.data()), n)) return false;
                crc = crc32(crc, chunk.data(), static_cast<uInt>(n));
                left -= n;
            }
            if (crc != found->second->crc32) return false;
            pending.erase(found);
        }
        return !ec && pending.empty();
    }

    bool AssetPackage::extractAll(const std::string &dir, std::string *error) const
    {
        namespace fs = std::filesystem;
        std::error_code ec;
        fs::create_directories(dir, ec);
        if (ec)
        {
            if (error) *error = "cannot create " + dir + ": " + ec.message();
            return false;
        }
        for (const PackageEntry &e : entries_)
        {
            if (!safeRelativePath(e.path))
            {
                if (error) *error = "unsafe path: " + e.path;
                return false;
            }
            const fs::path target = fs::path(dir) / fs::path(e.path);
            fs::create_directories(target.parent_path(), ec);
            if (ec)
            {
                if (error) *error = "cannot create directory for " + e.path + ": " + ec.message();
                return false;
            }
            const uint8_t *src = blob_.get() + data_offset_ + e.offset;
            if (e.compressed && e.raw_size >= 1024 * 1024)
            {
                if (inflateFile(e, src, target)) continue;
                if (error) *error = "cannot extract or verify " + e.path;
                return false;
            }
            std::vector<uint8_t> decoded;
            if (e.compressed ? !read(e.path, decoded) :
                (e.stored_size != e.raw_size || crcOf(src, e.raw_size) != e.crc32))
            {
                if (error) *error = "cannot read " + e.path;
                return false;
            }
            if (!ResourceIO::writeFile(target.string(), e.compressed ? decoded.data() : src, e.raw_size))
            {
                if (error) *error = "cannot write " + target.string();
                return false;
            }
        }
        return true;
    }

    uint64_t AssetPackage::totalRawBytes() const
    {
        uint64_t bytes = 0;
        for (const PackageEntry &e : entries_) bytes += e.raw_size;
        return bytes;
    }

} // namespace Genesis
