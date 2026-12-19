#pragma once

#include "editor/core/game_library.hpp"

#include <atomic>
#include <future>

namespace Genesis::Editor
{
    struct MobileExportOptions
    {
        std::string platform = "android", output, app_id, app_name, icon, quality, device, build_dir;
        bool profile = false;
        // Only set by the final confirmation action, never by selecting a platform.
        bool install_confirmed = false;

        static std::string target(const GameLibrary::Game &game);
        std::string defaultOutput(const GameLibrary::Game &game, const std::filesystem::path &home) const;
        std::vector<std::string> arguments(const GameLibrary::Game &game) const;
    };

    class MobileExport
    {
    public:
        struct Result
        {
            bool ok = false;
            std::string message;
        };

        ~MobileExport() { shutdown(); }
        bool start(GameLibrary::Game game, MobileExportOptions options);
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
