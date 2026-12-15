#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace Genesis::Editor
{
    // A snapshot. Browsing does not mount assets, extract archives or load scenes.
    class GameLibrary
    {
    public:
        struct Cover
        {
            std::string path;
            std::filesystem::file_time_type modified{};
            uint64_t offset = 0, bytes = 0;
            uint32_t unpacked = 0, crc = 0;

            bool operator==(const Cover &b) const
            {
                return path == b.path && modified == b.modified && offset == b.offset &&
                       bytes == b.bytes && unpacked == b.unpacked && crc == b.crc;
            }
        };

        struct Game
        {
            std::string title, path, archetype, problem, project_file;
            std::filesystem::file_time_type modified{};
            Cover cover;
            bool package = false, player_only = false, verified_copy = false;
        };

        GameLibrary(std::filesystem::path home, std::filesystem::path packages,
                    std::filesystem::path examples = {});
        void remember(const std::string &scene_or_package);
        // Only call from an interactive editor. Merge any opens queued before the first draw.
        bool syncSettings();
        bool setFolder(const std::string &path);
        const std::string &folder() const { return folder_; }

        void refresh(const std::string &current_scene);
        const std::vector<Game> &games() const { return games_; }
        const std::string &current() const { return current_; }
        const std::string &warning() const { return warning_; }
        static bool available(const Game &game);
        static std::vector<uint8_t> readCover(const Cover &cover);

    private:
        std::filesystem::path home_, packages_, examples_;
        std::vector<std::string> recent_;
        std::string folder_, current_, warning_;
        std::vector<Game> games_;
        bool loaded_ = false, changed_ = false;
    };
}
