/*
 * Genesis Render - cross-platform persistent key-value game storage
 *
 * Lightweight JSON-backed save storage exposed to Lua / JS scripts as
 * `storage` (and `engine.storage`). Zero per-frame cost: disk I/O occurs only
 * when scripts read/write or call flush().
 *
 * Desktop persists atomically to `<root_dir>/.genesis_save/<namespace>.json`.
 * Emscripten builds can map the same API onto browser localStorage.
 */
#ifndef __GENESIS_GAME_STORAGE_HPP__
#define __GENESIS_GAME_STORAGE_HPP__

#include "reflection/reflection.hpp"

#include <map>
#include <string>
#include <vector>

namespace Genesis
{
    namespace Game
    {
        class GameStorage
        {
        public:
            GameStorage() = default;

            void configure(const std::string &root_dir, const std::string &ns = "default");
            void setNamespace(const std::string &ns);
            const std::string &storageNamespace() const { return namespace_; }
            std::string storageFilePath() const;

            Reflect::Value get(const std::string &key, const Reflect::Value &default_val = Reflect::Value()) const;
            bool set(const std::string &key, const Reflect::Value &value);
            bool has(const std::string &key) const;
            bool remove(const std::string &key);
            void clear();
            std::vector<std::string> keys() const;
            size_t count() const { return entries_.size(); }

            bool load();
            bool flush();
            bool dirty() const { return dirty_; }

        private:
            static std::string sanitizeNamespace(const std::string &ns);

            std::string root_dir_ = "assets";
            std::string namespace_ = "default";
            std::map<std::string, Reflect::Value> entries_;
            bool dirty_ = false;
        };
    } // namespace Game
} // namespace Genesis

#endif /* __GENESIS_GAME_STORAGE_HPP__ */
