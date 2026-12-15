#include "editor/core/game_library.hpp"
#include "external/json.hpp"

#include <zlib.h>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <map>
#include <set>
#include <string_view>
#include <utility>

namespace Genesis::Editor
{
    namespace fs = std::filesystem;
    namespace
    {
        using Json = nlohmann::json;
        using Game = GameLibrary::Game;
        constexpr auto manifest = "genesis.project.json";
        constexpr size_t max_metadata = 512 * 1024, max_recent = 64, max_cover = 16 * 1024 * 1024;

        bool validText(const std::string &s)
        {
            return !s.empty() && s.size() <= 4096 &&
                   std::none_of(s.begin(), s.end(), [](unsigned char c) { return c < 32; });
        }

        bool safeRelative(const std::string &s)
        {
            if (!validText(s) || s.find_first_of(":\\") != std::string::npos || s.front() == '/') return false;
            for (const auto &part : fs::path(s))
                if (part != "." && !part.empty() && part.native().front() == '.') return false;
            return true;
        }

        fs::path absolutePath(const fs::path &path)
        {
            if (!validText(path.string())) return {};
            std::error_code ec;
            auto p = fs::absolute(path, ec).lexically_normal();
            if (ec || p.empty()) return {};
            if (!p.has_filename()) p = p.parent_path();
            if (p == p.root_path() || !safeRelative(p.relative_path().generic_string())) return {};
#ifdef __APPLE__
            // System aliases used by temp_directory_path(); never resolve user links.
            const auto first = *p.relative_path().begin();
            if (first == "var" || first == "tmp") p = "/private" / p.relative_path();
#endif
            return p;
        }

        // symlink_status on the leaf alone would still follow linked parents. Also
        // check paths again at click/decode time: a snapshot may be minutes old.
        fs::file_status statusOf(const fs::path &path)
        {
            if (!path.is_absolute()) return {};
            auto here = path.root_path();
            fs::file_status status;
            std::error_code ec;
            for (const auto &part : path.relative_path())
            {
                if (part == "..") return {};
                here /= part;
                status = fs::symlink_status(here, ec);
                if (ec || fs::is_symlink(status)) break;
            }
            return status;
        }

        bool regular(const fs::path &p) { return fs::is_regular_file(statusOf(p)); }

        bool isPackage(const fs::path &p)
        {
            auto ext = p.extension().string();
            for (auto &c : ext) c = char(std::tolower(static_cast<unsigned char>(c)));
            return ext == ".gpkg";
        }

        bool isScene(std::string_view path)
        {
            constexpr std::string_view suffix = ".scene.json";
            return path.size() > suffix.size() && path.substr(path.size() - suffix.size()) == suffix;
        }

        fs::file_time_type modified(const fs::path &path)
        {
            std::error_code ec;
            return fs::last_write_time(path, ec);
        }

        Json readJson(const fs::path &path)
        {
            std::error_code ec;
            if (!regular(path)) return {};
            const auto size = fs::file_size(path, ec);
            if (ec || size > max_metadata) return {};
            std::string data(size, '\0');
            std::ifstream input(path, std::ios::binary);
            if (!input.read(data.data(), std::streamsize(size))) return {};
            return Json::parse(data, nullptr, false);
        }

        std::string field(const Json &doc, const char *key, const std::string &fallback = {})
        {
            auto it = doc.find(key);
            if (it == doc.end()) return fallback;
            return it->is_string() ? it->get<std::string>() : "";
        }

        void metadata(Game &game, const Json &doc)
        {
            const auto title = field(doc, "name");
            if (validText(title)) game.title = title;
            game.archetype = field(doc, "archetype", field(doc, "game"));
            if (!validText(game.archetype)) game.archetype.clear();
        }

        void useCover(Game &game, const fs::path &path)
        {
            if (!game.cover.path.empty() || !regular(path)) return;
            std::error_code ec;
            auto bytes = fs::file_size(path, ec);
            if (!ec && bytes >= 24 && bytes <= max_cover)
                game.cover = {path.string(), modified(path), 0, bytes};
        }

        void projectCover(Game &game, const fs::path &root)
        {
            useCover(game, root / ".studio/preview.png");
            useCover(game, root / "preview.png");
            useCover(game, root / "cover.png");
        }

        void project(Game &game, const fs::path &file)
        {
            const auto root = file.parent_path();
            game.project_file = file.string();
            game.title = root.filename().string();
            game.modified = modified(file);
            game.problem = "Invalid project manifest";
            const auto doc = readJson(file);
            if (!doc.is_object()) return;
            metadata(game, doc);
            const auto assets = field(doc, "asset_root", ".");
            const auto scene = field(doc, "entry_scene");
            if (scene.empty()) { game.problem = "Missing entry scene"; return; }
            if (!safeRelative(assets) || !safeRelative(scene) || !isScene(scene))
            {
                game.problem = "Unsafe scene path";
                return;
            }
            const auto base = (root / assets).lexically_normal();
            const auto entry = (base / scene).lexically_normal();
            game.path = entry.string();
            projectCover(game, root);
            if (!regular(entry)) { game.problem = "Missing or linked scene"; return; }
            game.problem.clear();
            game.modified = std::max(game.modified, modified(entry));
            for (const auto *script : {"scripts/main.lua", "scripts/lib/studio.lua", "scripts/main.js"})
                if (regular(base / script)) game.modified = std::max(game.modified, modified(base / script));
        }

        // Read only the GENPKG01 index (resource/asset_package.hpp). AssetPackage
        // loads the entire payload; a library can contain many GB of game data.
        void package(Game &game, const fs::path &file)
        {
            game.package = true;
            game.title = file.stem().string();
            game.problem = "Missing package";
            if (!regular(file)) return;
            game.modified = modified(file);
            game.problem = "Invalid package";
            std::error_code ec;
            const auto size = fs::file_size(file, ec);
            if (ec || size > 2ull * 1024 * 1024 * 1024) return;
            std::ifstream input(file, std::ios::binary);
            auto u32 = [&]() {
                unsigned char b[4]{};
                input.read(reinterpret_cast<char *>(b), 4);
                return uint32_t(b[0]) | uint32_t(b[1]) << 8 | uint32_t(b[2]) << 16 | uint32_t(b[3]) << 24;
            };
            char magic[8];
            if (!input.read(magic, 8) || std::string_view(magic, 8) != "GENPKG01" || u32() != 1) return;
            const auto count = u32(), length = u32();
            if (!input || count > 100000 || length > max_metadata) return;
            std::string data(length, '\0');
            if (!input.read(data.data(), length)) return;
            const auto doc = Json::parse(data, nullptr, false);
            if (!doc.is_object()) return;
            if (doc.contains("name") && !validText(field(doc, "name"))) return;
            metadata(game, doc);
            const auto scene = doc.contains("scene") && doc["scene"].is_string()
                                   ? field(doc, "scene") : field(doc, "entry_scene");
            if (!scene.empty() && (!safeRelative(scene) || !isScene(scene))) return;
            game.player_only = field(doc, "format") == "genesis.builtin_game";
            const auto entry = field(doc, "entry");
            bool found = false;
            uint64_t end = 0;
            GameLibrary::Cover embedded;
            for (uint32_t i = 0; i < count; ++i)
            {
                const auto n = u32();
                if (!input || !n || n > 4096) return;
                std::string name(n, '\0');
                if (!input.read(name.data(), n) || !safeRelative(name)) return;
                const auto offset = u32(), stored = u32(), raw = u32();
                const auto crc = u32();
                const auto compression = u32();
                if (!input || compression > 1 || (!compression && raw != stored)) return;
                end = std::max(end, uint64_t(offset) + stored);
                if (raw && stored && (game.player_only ? name == entry :
                    scene.empty() ? name.rfind("scenes/", 0) == 0 && isScene(name) : name == scene))
                    found = true;
                if ((name == "preview.png" || (name == "cover.png" && !embedded.bytes)) &&
                    stored && stored <= max_cover && raw >= 24 && raw <= max_cover)
                    embedded = {game.path, game.modified, offset, stored, compression ? raw : 0, crc};
            }
            const auto bytes = u32();
            if (!input || end > bytes || uint64_t(input.tellg()) + bytes > size) return;
            if (embedded.bytes)
            {
                embedded.offset += uint64_t(input.tellg());
                game.cover = std::move(embedded);
            }
            useCover(game, file.parent_path() / (file.stem().string() + ".png"));
            projectCover(game, file.parent_path());
            if (file.parent_path().filename() == "packages" && regular(file.parent_path().parent_path() / manifest))
                projectCover(game, file.parent_path().parent_path());
            game.problem = found ? "" : "Package entry missing";
        }

        Game describe(const fs::path &file)
        {
            Game game;
            game.path = file.string();
            if (isPackage(file)) package(game, file);
            else if (file.filename() == manifest) project(game, file);
            else
            {
                // An explicitly opened scene may be outside the scan roots.
                auto root = file.parent_path();
                for (int depth = 0; depth < 4 && root != root.root_path(); ++depth, root = root.parent_path())
                {
                    const auto path = root / manifest;
                    if (statusOf(path).type() == fs::file_type::not_found) continue;
                    if (!regular(path)) { game.problem = "Linked or unreadable project"; break; }
                    Game source;
                    source.path = path.string();
                    project(source, path);
                    if (source.path == game.path || !source.problem.empty()) return source;
                    break;
                }
                game.title = file.stem().stem().string();
                if (!regular(file)) game.problem = "Missing or linked scene";
                else game.modified = modified(file);
                const auto parent = file.parent_path();
                projectCover(game, parent.filename() == "scenes" ? parent.parent_path() : parent);
            }
            return game;
        }
    }

    GameLibrary::GameLibrary(fs::path home, fs::path packages, fs::path examples)
        : home_(home.is_absolute() ? absolutePath(home) : fs::path{}), packages_(absolutePath(packages)),
          examples_(examples.empty() ? fs::path{} : absolutePath(examples)) {}

    void GameLibrary::remember(const std::string &path)
    {
        const auto p = absolutePath(path);
        if (p.empty() || (!isScene(p.string()) && !isPackage(p))) return;
        const auto key = p.string();
        recent_.erase(std::remove(recent_.begin(), recent_.end(), key), recent_.end());
        recent_.insert(recent_.begin(), key);
        if (recent_.size() > max_recent) recent_.resize(max_recent);
        changed_ = true;
    }

    bool GameLibrary::syncSettings()
    {
        if (home_.empty()) return !changed_;
        const auto dir = home_ / ".config/genesis-render";
        const auto path = dir / "game-center.json";
        if (!loaded_)
        {
            const auto status = statusOf(path);
            if (status.type() != fs::file_type::not_found)
            {
                if (!fs::is_regular_file(status)) return false;
                const auto doc = readJson(path);
                if (!doc.is_object()) return false;
                const fs::path folder(field(doc, "folder"));
                if (folder.is_absolute()) folder_ = absolutePath(folder).string();
                if (doc.contains("recent") && doc["recent"].is_array())
                    for (const auto &item : doc["recent"])
                    {
                        if (recent_.size() >= max_recent) break;
                        if (!item.is_string()) continue;
                        const fs::path file(item.get<std::string>());
                        if (!file.is_absolute()) continue;
                        const auto key = absolutePath(file).string();
                        if ((isScene(key) || isPackage(key)) && std::find(recent_.begin(), recent_.end(), key) == recent_.end())
                            recent_.push_back(key);
                    }
            }
            loaded_ = true;
        }
        if (!changed_) return true;
        std::error_code ec;
        const auto status = statusOf(path);
        if (!fs::is_regular_file(status) && status.type() != fs::file_type::not_found) return false;
        fs::create_directories(dir, ec);
        if (ec || !fs::is_directory(statusOf(dir))) return false;
        // Fresh staging directory: never truncate a pre-existing temporary file.
        const auto staging = dir / ".game-center-save";
        if (!fs::create_directory(staging, ec)) return false;
        const auto tmp = staging / "settings";
        std::ofstream out(tmp, std::ios::binary);
        out << Json{{"recent", recent_}, {"folder", folder_}}.dump(2, ' ', false, Json::error_handler_t::replace);
        out.close();
        if (out) fs::rename(tmp, path, ec);
        changed_ = !out || bool(ec);
        fs::remove(tmp, ec);
        fs::remove(staging, ec);
        return !changed_;
    }

    bool GameLibrary::setFolder(const std::string &path)
    {
        fs::path p(path);
        if (path.rfind("~/", 0) == 0)
        {
            if (home_.empty() || !safeRelative(path.substr(2))) return false;
            p = home_ / path.substr(2);
        }
        p = absolutePath(p);
        if (!path.empty() && !fs::is_directory(statusOf(p))) return false;
        folder_ = p.string();
        changed_ = true;
        return true;
    }

    void GameLibrary::refresh(const std::string &current_scene)
    {
        games_.clear();
        warning_.clear();
        current_ = absolutePath(current_scene).string();
        std::map<std::string, size_t> rank;
        std::set<std::string> seen;
        auto add = [&](const fs::path &path) {
            if (seen.count(path.string())) return;
            auto game = describe(path);
            if (!seen.insert(game.path).second) return;
            if (!game.project_file.empty()) seen.insert(game.project_file);
            games_.push_back(std::move(game));
        };
        for (const auto &path : recent_)
        {
            rank.emplace(path, rank.size());
            add(path);
        }
        if (isScene(current_) || isPackage(current_)) add(current_);
        auto scan = [&](const fs::path &root, bool packages_only) {
            if (!fs::is_directory(statusOf(root))) return;
            std::error_code ec;
            size_t visited = 0;
            for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
                 !ec && it != end; it.increment(ec))
            {
                if (++visited > 20000 || games_.size() >= 512)
                {
                    warning_ = "Scan limit reached. Choose a smaller folder.";
                    break;
                }
                const auto &path = it->path();
                const auto name = path.filename().string();
                std::error_code err;
                const auto status = it->symlink_status(err);
                if (err || !validText(name) || name.front() == '.' || fs::is_symlink(status) || it.depth() >= 8)
                {
                    it.disable_recursion_pending();
                    continue;
                }
                if (!fs::is_regular_file(status)) continue;
                if (isPackage(path) || (!packages_only && name == manifest)) add(path);
                else if (!packages_only && name == "main.scene.json" && path.parent_path().filename() == "scenes")
                {
                    // Editor projects predating genesis.project.json.
                    const auto base = path.parent_path().parent_path();
                    if (statusOf(base / manifest).type() == fs::file_type::not_found &&
                        fs::is_directory(statusOf(base / "scripts"))) add(path);
                }
            }
            if (ec) warning_ = "Some folders could not be read.";
        };
        if (!home_.empty()) scan(home_ / "GenesisGames", false);
        if (!folder_.empty())
        {
            if (!fs::is_directory(statusOf(folder_))) warning_ = "Custom folder unavailable. Change it under Folders.";
            else scan(folder_, false);
        }
        if (!examples_.empty()) scan(examples_, false);
        scan(packages_, true);

        // The automatically verified export represents the same game in the gallery.
        // Keep it in Packages, and never hide standalone exports or orphaned copies.
        std::set<std::string> verified;
        for (const auto &game : games_)
            if (!game.project_file.empty() && game.problem.empty())
                verified.insert((fs::path(game.project_file).parent_path() / "packages/studio-verified.gpkg").string());
        for (auto &game : games_)
            game.verified_copy = game.package && game.problem.empty() && verified.count(game.path);

        auto order = [&](const Game &game) {
            auto it = rank.find(game.path);
            return it != rank.end() ? it->second : rank.size();
        };
        std::sort(games_.begin(), games_.end(), [&](const Game &a, const Game &b) {
            if (a.problem.empty() != b.problem.empty()) return a.problem.empty();
            if (order(a) != order(b)) return order(a) < order(b);
            if (a.modified != b.modified) return a.modified > b.modified;
            return a.path < b.path;
        });
    }

    bool GameLibrary::available(const Game &game)
    {
        if (!game.problem.empty() || !regular(game.path)) return false;
        if (!game.project_file.empty() && !regular(game.project_file)) return false;
        const auto now = describe(game.project_file.empty() ? game.path : game.project_file);
        return now.problem.empty() && now.path == game.path && now.player_only == game.player_only;
    }

    std::vector<uint8_t> GameLibrary::readCover(const Cover &cover)
    {
        if (!cover.bytes || cover.bytes > max_cover || cover.unpacked > max_cover || !regular(cover.path) ||
            modified(cover.path) != cover.modified) return {};
        std::ifstream input(cover.path, std::ios::binary);
        std::vector<uint8_t> bytes(cover.bytes);
        if (!input.seekg(std::streamoff(cover.offset)) ||
            !input.read(reinterpret_cast<char *>(bytes.data()), std::streamsize(bytes.size()))) return {};
        if (cover.unpacked)
        {
            std::vector<uint8_t> output(cover.unpacked);
            uLongf size = cover.unpacked;
            if (uncompress(output.data(), &size, bytes.data(), uLong(bytes.size())) != Z_OK || size != cover.unpacked)
                return {};
            bytes.swap(output);
        }
        if (cover.offset && crc32(0, bytes.data(), uInt(bytes.size())) != cover.crc) return {};
        return bytes;
    }
}
