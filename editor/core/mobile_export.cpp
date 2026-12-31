#include "editor/core/mobile_export.hpp"
#include "editor/core/studio_process.hpp"
#include "external/json.hpp"

#include <cstdlib>
#include <utility>

namespace Genesis::Editor
{
    namespace fs = std::filesystem;

    std::string GameExportOptions::target(const GameLibrary::Game &game)
    {
        if (!game.problem.empty()) return {};
        if (game.package) return game.path;
        // game.path is the entry scene, possibly under a nested asset root.
        return fs::path(game.project_file).parent_path().string();
    }

    std::string GameExportOptions::defaultOutput(const GameLibrary::Game &game, const fs::path &home) const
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

    std::vector<std::string> GameExportOptions::arguments(const GameLibrary::Game &game) const
    {
        const auto source = target(game);
        if (!fs::path(source).is_absolute() || output.find_first_not_of(" \t\r\n") == std::string::npos ||
            (!release() && platform != "android" && platform != "ios-simulator" && platform != "ios" && platform != "web") ||
            (release() != signing_confirmed) ||
            (release() && (install_confirmed || profile || app_id.empty() || version.empty() || build_number < 1 ||
                           !fs::path(signing_config).is_absolute() || (platform == "ipa" && icon.empty()))) ||
            (install_confirmed && (platform == "ios" || platform == "web")) ||
            (preview_web && platform != "web") ||
            splat_lod < 0 ||
            (!tier.empty() && tier != "scene" && tier != "auto" && tier != "low" &&
             tier != "medium" && tier != "high") ||
            (!quality.empty() && quality != "adaptive" && quality != "scene" &&
             quality != "quality" && quality != "performance")) return {};

        const auto cli = fs::path(GENESIS_STUDIO_WORKER).parent_path() / "genesis_cli.py";
        const char *python = std::getenv("GENESIS_STUDIO_PYTHON");
        std::vector<std::string> args{python && *python ? python : GENESIS_STUDIO_PYTHON, "-B", cli.string()};
        if (platform == "web")
        {
            if (!fs::path(output).is_absolute()) return {};
            if (preview_web) args.insert(args.end(), {"preview-web", output, "--open-browser"});
            else args.insert(args.end(), {"export-web", source, "-o", output});
            return args;
        }
        const auto target_platform = platform == "aab" ? "android" : platform == "ipa" ? "ios" : platform;
        args.insert(args.end(), {"export-mobile", source, "--platform", target_platform});
        if (release())
            args.insert(args.end(), {"--format", platform, "--signing-config", signing_config,
                                     "--version", version, "--build-number", std::to_string(build_number)});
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
        add("--tier", tier);
        if (trim_modules) add("--modules", "auto");
        if (splat_lod > 0) add("--splat-lod", std::to_string(splat_lod));
        if (profile) args.emplace_back("--profile");
        if (install_confirmed)
        {
            args.emplace_back("--install");
            add("--device", device);
        }
        add("--build-dir", build_dir);
        return args;
    }

    static GameExport::Result exportGame(const GameLibrary::Game &game, const GameExportOptions &options,
                                           const std::atomic_bool &cancel)
    {
        const auto args = options.arguments(game);
        if (args.empty()) return {false, "Choose a project or package, a valid platform and an output folder."};
        if (!GameLibrary::available(game)) return {false, "The project or package is no longer available."};
        std::string output, error;
        if (!Studio::runExportCli(args, cancel, output, error))
        {
            if (cancel && options.preview_web) return {true, "Browser preview stopped. " + options.output};
            return {false, std::move(error)};
        }
        if (options.preview_web) return {true, "Browser preview stopped. " + options.output};
        const auto doc = nlohmann::json::parse(output, nullptr, false);
        if (!doc.is_object() || !doc.contains("ok") || doc["ok"] != true ||
            !doc.contains("product") || !doc["product"].is_string() || doc["product"] == "")
            return {false, "Export returned no valid product JSON."};
        if (options.platform == "web")
        {
            if (!doc.value("runtime_bundled", false) || !doc.contains("serve_command") ||
                !doc["serve_command"].is_string() || !fs::is_regular_file(fs::path(options.output) / "index.html"))
                return {false, "Web export is incomplete. Rebuild the Web Player."};
            return {true, options.output + "\n" + doc["serve_command"].get<std::string>()};
        }
        std::string message = "Built";
        if (doc.contains("app_id") && doc["app_id"].is_string()) message += " " + doc["app_id"].get<std::string>();
        message += ": " + doc["product"].get<std::string>();
        if (doc.contains("size_bytes") && doc["size_bytes"].is_object())
        {
            const auto &sizes = doc["size_bytes"];
            auto mib = [&](const char *key) {
                const auto tenths = sizes[key].get<uint64_t>() * 10 / (1024 * 1024);
                return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10);
            };
            if (sizes.contains("product") && sizes["product"].is_number_unsigned() &&
                sizes.contains("native") && sizes["native"].is_number_unsigned())
                message += "\nProduct " + mib("product") + " MiB, uncompressed native code " + mib("native") + " MiB.";
        }
        if (doc.contains("modules") && doc["modules"].is_object() &&
            doc["modules"].contains("removed") && doc["modules"]["removed"].is_array())
        {
            std::string removed;
            for (const auto &item : doc["modules"]["removed"])
                if (item.is_string()) removed += (removed.empty() ? "" : ", ") + item.get<std::string>();
            message += removed.empty() ? "\nAll optional modules included." : "\nOmitted modules: " + removed;
        }
        if (doc.contains("migrations") && doc["migrations"].is_array() && !doc["migrations"].empty() &&
            doc.contains("source_package_bytes") && doc["source_package_bytes"].is_number_unsigned() &&
            doc.contains("mobile_package_bytes") && doc["mobile_package_bytes"].is_number_unsigned())
        {
            message += "\nMobile copy: " + std::to_string(doc["migrations"].size()) + " changes, package " +
                       doc["source_package_bytes"].dump() + " -> " + doc["mobile_package_bytes"].dump() + " bytes.";
        }
        if (options.release())
        {
            const fs::path product(doc["product"].get<std::string>());
            if (doc.value("format", "") != options.platform || !doc.value("signature_verified", false) ||
                doc.value("app_id", "") != options.app_id || doc.value("version", "") != options.version ||
                doc.value("build_number", 0) != options.build_number || product.extension() != "." + options.platform ||
                !fs::is_regular_file(product) || !fs::file_size(product))
                return {false, "Missing or unverified signed release product."};
            message += "\nSignature verified (" + doc.value("distribution", "") + "). No upload or installation.";
        }
        if (options.install_confirmed)
        {
            if (!doc.contains("installed_device") || !doc["installed_device"].is_string() || doc["installed_device"] == "")
                return {false, message + "\nThe CLI did not confirm installation."};
            message += "\nInstalled on " + doc["installed_device"].get<std::string>();
        }
        if (options.platform == "ios") message += "\nRequires signing and provisioning for a physical device.";
        return {true, std::move(message)};
    }

    bool GameExport::start(GameLibrary::Game game, GameExportOptions options)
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
            result_.message = "Could not start the export task.";
            return false;
        }
    }

    bool GameExport::poll()
    {
        if (!busy() || running_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
        try { result_ = running_.get(); }
        catch (...) { result_ = {false, "Export stopped unexpectedly."}; }
        return true;
    }

    void GameExport::shutdown()
    {
        cancel();
        if (busy())
        {
            running_.wait();
            poll();
        }
    }
}
