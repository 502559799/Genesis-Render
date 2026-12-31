#pragma once

#include "editor/core/game_library.hpp"

#include <atomic>
#include <future>

namespace Genesis::Editor
{
    struct GameExportOptions
    {
        std::string platform = "android", output, app_id, app_name, icon, quality, tier, device, build_dir;
        std::string signing_config, version;
        int build_number = 0;
        bool signing_confirmed = false;
        bool release() const { return platform == "aab" || platform == "ipa"; }
        bool trim_modules = false;
        int splat_lod = 0; // 0 preserves the original SPZ files.
        bool profile = false;
        bool preview_web = false;
        // Only set by the final confirmation action, never by selecting a platform.
        bool install_confirmed = false;

        static std::string target(const GameLibrary::Game &game);
        std::string defaultOutput(const GameLibrary::Game &game, const std::filesystem::path &home) const;
        std::vector<std::string> arguments(const GameLibrary::Game &game) const;
    };

    class GameExport
    {
    public:
        struct Result
        {
            bool ok = false;
            std::string message;
        };

        ~GameExport() { shutdown(); }
        bool start(GameLibrary::Game game, GameExportOptions options);
        bool busy() const { return running_.valid(); }
        void cancel() { cancel_ = true; }
        bool poll();
        void shutdown();
        const Result &result() const { return result_; }
        void dismiss() { result_ = {}; }

    private:
        std::atomic_bool cancel_{false};
        std::future<Result> running_;
        Result result_;
    };
}
