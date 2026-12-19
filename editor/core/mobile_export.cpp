#include "editor/core/mobile_export.hpp"
#include "editor/core/studio_process.hpp"
#include "external/json.hpp"

#include <cstdlib>
#include <utility>

namespace Genesis::Editor
{
    namespace fs = std::filesystem;

    std::string MobileExportOptions::target(const GameLibrary::Game &game)
    {
        if (!game.problem.empty()) return {};
        if (game.package) return game.path;
        // game.path is the entry scene, possibly under a nested asset root.
        return fs::path(game.project_file).parent_path().string();
    }

    std::string MobileExportOptions::defaultOutput(const GameLibrary::Game &game, const fs::path &home) const
    {
        const auto source = target(game);
        if (source.empty() || !home.is_absolute()) return {};
        // Use the source path, not the editable title. Identically named games
        // and the device/simulator .app bundles must not overwrite each other.
        uint64_t hash = 14695981039346656037ull;
        for (unsigned char c : source) hash = (hash ^ c) * 1099511628211ull;
        const fs::path path(source);
        auto name = (game.package ? path.stem() : path.filename()).string();
        if (name.size() > 128) name = "game";
        return (home / "GenesisExports" / (name + "-" + std::to_string(hash)) / platform).string();
    }

    std::vector<std::string> MobileExportOptions::arguments(const GameLibrary::Game &game) const
    {
        const auto source = target(game);
        if (!fs::path(source).is_absolute() || output.find_first_not_of(" \t\r\n") == std::string::npos ||
            (platform != "android" && platform != "ios-simulator" && platform != "ios") ||
            (install_confirmed && platform == "ios") ||
            (!quality.empty() && quality != "adaptive" && quality != "scene" &&
             quality != "quality" && quality != "performance")) return {};

        const auto cli = fs::path(GENESIS_STUDIO_WORKER).parent_path() / "genesis_cli.py";
        const char *python = std::getenv("GENESIS_STUDIO_PYTHON");
        std::vector<std::string> args{python && *python ? python : GENESIS_STUDIO_PYTHON,
                                      "-B", cli.string(), "export-mobile", source, "--platform", platform};
        auto add = [&](const char *flag, const std::string &value) {
            if (value.empty()) return;
            // Keep even option-looking text (e.g. a display name "--install")
            // attached to its own option for argparse.
            if (value.front() == '-') args.emplace_back(std::string(flag) + "=" + value);
            else args.insert(args.end(), {flag, value});
        };
        add("-o", output);
        add("--app-id", app_id);
        add("--app-name", app_name);
        add("--icon", icon);
        add("--quality", quality);
        if (profile) args.emplace_back("--profile");
        if (install_confirmed)
        {
            args.emplace_back("--install");
            add("--device", device);
        }
        add("--build-dir", build_dir);
        return args;
    }

    static MobileExport::Result exportGame(const GameLibrary::Game &game, const MobileExportOptions &options,
                                           const std::atomic_bool &cancel)
    {
        const auto args = options.arguments(game);
        if (args.empty()) return {false, "Choose a project or package, a valid platform and an output folder."};
        if (!GameLibrary::available(game)) return {false, "The project or package is no longer available."};
        std::string output, error;
        if (!Studio::runMobileCli(args, cancel, output, error)) return {false, std::move(error)};
        const auto doc = nlohmann::json::parse(output, nullptr, false);
        if (!doc.is_object() || !doc.contains("ok") || doc["ok"] != true ||
            !doc.contains("product") || !doc["product"].is_string() || doc["product"] == "")
            return {false, "Mobile export returned no valid product JSON."};
        std::string message = "Built";
        if (doc.contains("app_id") && doc["app_id"].is_string()) message += " " + doc["app_id"].get<std::string>();
        message += ": " + doc["product"].get<std::string>();
        if (options.install_confirmed)
        {
            if (!doc.contains("installed_device") || !doc["installed_device"].is_string() || doc["installed_device"] == "")
                return {false, message + "\nThe CLI did not confirm installation."};
            message += "\nInstalled on " + doc["installed_device"].get<std::string>();
        }
        if (options.platform == "ios") message += "\nRequires signing and provisioning for a physical device.";
        return {true, std::move(message)};
    }

    bool MobileExport::start(GameLibrary::Game game, MobileExportOptions options)
    {
        if (busy()) return false;
        cancel_ = false;
        result_ = {};
        try
        {
            // Never retain pointers into a refreshed library or the ImGui form.
            running_ = std::async(std::launch::async, exportGame, std::move(game), std::move(options),
                                  std::cref(cancel_));
            return true;
        }
        catch (...)
        {
            result_.message = "Could not start the mobile export task.";
            return false;
        }
    }

    bool MobileExport::poll()
    {
        if (!busy() || running_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
        try { result_ = running_.get(); }
        catch (...) { result_ = {false, "Mobile export stopped unexpectedly."}; }
        return true;
    }

    void MobileExport::shutdown()
    {
        cancel();
        if (busy())
        {
            running_.wait();
            poll();
        }
    }
}
