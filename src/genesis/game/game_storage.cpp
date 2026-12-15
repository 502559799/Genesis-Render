/*
 * Genesis Render - cross-platform persistent key-value game storage implementation
 */
#include "game/game_storage.hpp"
#include "foundation_layer/genesis_log.hpp"
#include "resource/resource_types.hpp"

#include "external/json.hpp"

#include <cctype>
#include <filesystem>
#include <fstream>

namespace Genesis
{
    namespace Game
    {
        using Json = nlohmann::json;

        std::string GameStorage::sanitizeNamespace(const std::string &ns)
        {
            std::string out;
            for (unsigned char c : ns)
            {
                if (std::isalnum(c) || c == '_' || c == '-')
                    out.push_back((char)std::tolower(c));
                else if (c == ' ' || c == '.')
                    out.push_back('_');
                if (out.size() >= 48) break;
            }
            return out.empty() ? std::string("default") : out;
        }

        void GameStorage::configure(const std::string &root_dir, const std::string &ns)
        {
            root_dir_ = root_dir.empty() ? std::string(".") : root_dir;
            namespace_ = sanitizeNamespace(ns);
            entries_.clear();
            dirty_ = false;
            load();
        }

        void GameStorage::setNamespace(const std::string &ns)
        {
            const std::string clean = sanitizeNamespace(ns);
            if (clean == namespace_) return;
            if (dirty_) flush();
            namespace_ = clean;
            entries_.clear();
            dirty_ = false;
            load();
        }

        std::string GameStorage::storageFilePath() const
        {
            return ResourceIO::joinPath(ResourceIO::joinPath(root_dir_, ".genesis_save"),
                                        namespace_ + ".json");
        }

        Reflect::Value GameStorage::get(const std::string &key, const Reflect::Value &default_val) const
        {
            auto it = entries_.find(key);
            return it != entries_.end() ? it->second : default_val;
        }

        bool GameStorage::set(const std::string &key, const Reflect::Value &value)
        {
            if (key.empty()) return false;
            switch (value.type())
            {
            case Reflect::ValueType::Nil:
                return remove(key);
            case Reflect::ValueType::Bool:
            case Reflect::ValueType::Int:
            case Reflect::ValueType::Float:
            case Reflect::ValueType::String:
                entries_[key] = value;
                dirty_ = true;
                return true;
            default:
                entries_[key] = Reflect::Value(value.toString());
                dirty_ = true;
                return true;
            }
        }

        bool GameStorage::has(const std::string &key) const
        {
            return entries_.find(key) != entries_.end();
        }

        bool GameStorage::remove(const std::string &key)
        {
            auto it = entries_.find(key);
            if (it == entries_.end()) return false;
            entries_.erase(it);
            dirty_ = true;
            return true;
        }

        void GameStorage::clear()
        {
            if (!entries_.empty())
            {
                entries_.clear();
                dirty_ = true;
            }
        }

        std::vector<std::string> GameStorage::keys() const
        {
            std::vector<std::string> out;
            out.reserve(entries_.size());
            for (const auto &kv : entries_) out.push_back(kv.first);
            return out;
        }

        bool GameStorage::load()
        {
            const std::string path = storageFilePath();
            if (!ResourceIO::fileExists(path)) return false;
            std::string text;
            // flush() atomically replaces a live save. Never read a previously
            // imported text artifact in place of that file.
            if (!ResourceIO::readFileTextDirect(path, text)) return false;
            try
            {
                Json doc = Json::parse(text);
                if (!doc.is_object()) return false;
                entries_.clear();
                for (auto it = doc.begin(); it != doc.end(); ++it)
                {
                    const Json &v = it.value();
                    if (v.is_boolean()) entries_[it.key()] = Reflect::Value(v.get<bool>());
                    else if (v.is_number_integer()) entries_[it.key()] = Reflect::Value(v.get<int64_t>());
                    else if (v.is_number_float()) entries_[it.key()] = Reflect::Value(v.get<double>());
                    else if (v.is_string()) entries_[it.key()] = Reflect::Value(v.get<std::string>());
                }
                dirty_ = false;
                return true;
            }
            catch (const std::exception &ex)
            {
                GEN_LOG_WARN("[Storage] failed to parse '%s': %s", path.c_str(), ex.what());
                return false;
            }
        }

        bool GameStorage::flush()
        {
            const std::string path = storageFilePath();
            std::error_code ec;
            const std::filesystem::path fspath(path);
            if (fspath.has_parent_path())
                std::filesystem::create_directories(fspath.parent_path(), ec);
            if (ec)
            {
                GEN_LOG_WARN("[Storage] cannot create save dir: %s", ec.message().c_str());
                return false;
            }

            Json doc = Json::object();
            for (const auto &kv : entries_)
            {
                const Reflect::Value &v = kv.second;
                switch (v.type())
                {
                case Reflect::ValueType::Bool: doc[kv.first] = v.asBool(); break;
                case Reflect::ValueType::Int: doc[kv.first] = v.asInt(); break;
                case Reflect::ValueType::Float: doc[kv.first] = v.asFloat(); break;
                case Reflect::ValueType::String: doc[kv.first] = v.asString(); break;
                default: break;
                }
            }

            const std::string tmp = path + ".tmp";
            {
                std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
                if (!ofs) return false;
                const std::string payload = doc.dump(2) + "\n";
                ofs.write(payload.data(), (std::streamsize)payload.size());
                if (!ofs.good()) return false;
            }
            std::filesystem::rename(tmp, fspath, ec);
            if (ec)
            {
                std::filesystem::remove(tmp, ec);
                return false;
            }
            dirty_ = false;
            return true;
        }
    } // namespace Game
} // namespace Genesis
