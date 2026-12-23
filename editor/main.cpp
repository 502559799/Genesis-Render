/*
 * Genesis Render Editor - Standalone Executable Entrypoint
 */
#include "editor/ui/editor_app.hpp"

#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace
{
    void printUsage(const char *argv0)
    {
        std::printf(
            "Genesis Standalone Editor (Godot 4 Style 3D / 2D / VFX Studio)\n"
            "Usage: %s [options]\n"
            "  --backend <metal|gl|vulkan|webgpu>   Select RHI graphics backend\n"
            "  --assets <dir>                       Mount project res:// root directory\n"
            "  --scene <file.scene.json>            Open Schema v2 scene on startup\n"
            "  --editor-socket <absolute-path>      Enable local MCP in an owned 0700 directory (macOS/Linux)\n"
            "  --new-game <new-directory>           Create a playable Lua project and open Game preview\n"
            "  --game-template <id>                 Select a Lua template from the list below\n"
            "  --game-prompt <text>                 Apply a local description to a new game (no network)\n"
            "  --import-package <file.gpkg>         Import GENPKG01 package into Editor\n"
            "  --export-package <out.gpkg>          Export loaded scene to .gpkg\n"
            "  --make-particles-replica <out.gpkg>  Build 1:1 '3d particles' replica & export .gpkg\n"
            "  --headless                           Run without presenting an OS window\n"
            "  --workspace <3d|2d|pipeline|rhi|profiler|regression|game|studio|agent|center>  Select the initial editor workspace\n"
            "  --regression-dir <dir>              View a regression directory containing latest.json\n"
            "  --no-profile                         Start without Editor history (Tracy remains independent)\n"
            "  --profile-report <file.json>         Write bounded frame history (requires --frames)\n"
            "  --slow-ms <ms>                       Slow wall-frame threshold, 0.1 to 10000 (default 33.3)\n"
            "  --rhi-report <file.json>             Write desktop capabilities and final frame routes (requires --frames)\n"
            "  --resource-report <file.json>        Write P1-4 dependency closure & memory budget JSON\n"
            "  --frames <N>                         Auto-exit after N rendered frames\n"
            "  --benchmark <N>                      Time N frames after warmup (fixed 60 Hz simulation)\n"
            "  --benchmark-profile                  Enable capture during --benchmark for A/B comparison\n"
            "  --benchmark-legacy-main              Retain the main scene behind the 3D viewport for A/B\n"
            "  --screenshot <out.png>               Save final frame capture before exit\n"
            "  --selftest                           Run automated end-to-end verification\n"
            "  --validation                         Enable GPU API validation layers\n"
            "  --help                               Show this help message\n",
            argv0);
        for (const auto &t : Genesis::Editor::Studio::templates)
            std::printf("  %-22s %s\n", t.id.c_str(), t.title.c_str());
    }

    Genesis::RHI::BackendType defaultPlatformBackend()
    {
#if defined(__APPLE__)
        return Genesis::RHI::BackendType::Metal;
#else
        return Genesis::RHI::BackendType::Vulkan;
#endif
    }

    Genesis::RHI::BackendType parseBackendArg(const std::string &s)
    {
        if (s == "gl" || s == "opengl") return Genesis::RHI::BackendType::OpenGL;
        if (s == "vk" || s == "vulkan") return Genesis::RHI::BackendType::Vulkan;
        if (s == "mtl" || s == "metal") return Genesis::RHI::BackendType::Metal;
        if (s == "wgpu" || s == "webgpu") return Genesis::RHI::BackendType::WebGPU;
        return defaultPlatformBackend();
    }
} // namespace

int main(int argc, char **argv)
{
    Genesis::Editor::EditorLaunchOptions opts;
    opts.backend = defaultPlatformBackend();

    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = argv[i];
        auto nextArg = [&](std::string &dst) -> bool {
            if (i + 1 >= argc) return false;
            dst = argv[++i];
            return true;
        };

        if (arg == "--help" || arg == "-h")
        {
            printUsage(argv[0]);
            return 0;
        }
        else if (arg == "--backend")
        {
            std::string b;
            if (nextArg(b)) opts.backend = parseBackendArg(b);
        }
        else if (arg == "--assets")
        {
            nextArg(opts.asset_root);
        }
        else if (arg == "--scene")
        {
            nextArg(opts.initial_scene_path);
        }
        else if (arg == "--editor-socket")
        {
            if (!nextArg(opts.editor_socket) || opts.editor_socket.empty()) return 2;
        }
        else if (arg == "--new-game" || arg == "--game-template" || arg == "--game-prompt")
        {
            auto &value = arg == "--new-game" ? opts.new_game_dir :
                          arg == "--game-template" ? opts.game_template : opts.game_prompt;
            if (!nextArg(value) || value.empty() || value.rfind("--", 0) == 0)
            {
                std::fprintf(stderr, "%s requires a value.\n", arg.c_str());
                return 2;
            }
        }
        else if (arg == "--import-package")
        {
            nextArg(opts.import_package_path);
        }
        else if (arg == "--export-package")
        {
            nextArg(opts.export_package_path);
        }
        else if (arg == "--make-particles-replica")
        {
            nextArg(opts.make_particles_gpkg);
            opts.headless = true;
        }
        else if (arg == "--screenshot")
        {
            nextArg(opts.screenshot_path);
        }
        else if (arg == "--frames")
        {
            std::string n;
            if (nextArg(n)) opts.max_frames = (uint32_t)std::strtoul(n.c_str(), nullptr, 10);
        }
        else if (arg == "--benchmark")
        {
            std::string n;
            if (i + 1 < argc) nextArg(n);
            const auto result = std::from_chars(n.data(), n.data() + n.size(), opts.benchmark_frames);
            if (result.ec != std::errc{} || result.ptr != n.data() + n.size() || !opts.benchmark_frames)
            {
                std::fprintf(stderr, "--benchmark requires a positive integer frame count.\n");
                return 2;
            }
        }
        else if (arg == "--benchmark-profile")
            opts.benchmark_profile = true;
        else if (arg == "--benchmark-legacy-main")
        {
            opts.benchmark_legacy_main = true;
        }
        else if (arg == "--headless" || arg == "--no-window")
        {
            opts.headless = true;
        }
        else if (arg == "--workspace")
        {
            std::string ws;
            if (nextArg(ws))
            {
                if (ws == "3d" || ws == "3D") opts.initial_workspace = 0;
                else if (ws == "2d" || ws == "2D") opts.initial_workspace = 1;
                else if (ws == "pipeline" || ws == "rhi" || ws == "profiler" || ws == "regression")
                {
                    opts.initial_workspace = 2;
                    opts.show_rhi = ws == "rhi";
                    opts.show_profiler = ws == "profiler";
                    opts.show_regression = ws == "regression";
                }
                else if (ws == "game") opts.initial_workspace = 3;
                else if (ws == "studio" || ws == "agent")
                {
                    opts.initial_workspace = 4;
                    opts.game_agent = ws == "agent";
                }
                else if (ws == "center") opts.initial_workspace = 5;
            }
        }
        else if (arg == "--regression-dir")
        {
            nextArg(opts.regression_dir);
            opts.initial_workspace = 2;
            opts.show_rhi = opts.show_profiler = false;
            opts.show_regression = true;
        }
        else if (arg == "--no-profile")
            opts.no_profile = true;
        else if (arg == "--profile-report")
        {
            if (!nextArg(opts.profile_report) || opts.profile_report.empty()) return 2;
        }
        else if (arg == "--slow-ms")
        {
            std::string value;
            if (!nextArg(value)) return 2;
            char *end = nullptr;
            opts.slow_ms = std::strtof(value.c_str(), &end);
            if (*end || !std::isfinite(opts.slow_ms) || opts.slow_ms < 0.1f || opts.slow_ms > 10000.f)
            {
                std::fprintf(stderr, "--slow-ms must be between 0.1 and 10000.\n");
                return 2;
            }
        }
        else if (arg == "--rhi-report")
        {
            if (!nextArg(opts.rhi_report) || opts.rhi_report.empty()) return 2;
        }
        else if (arg == "--resource-report")
        {
            if (!nextArg(opts.resource_report) || opts.resource_report.empty()) return 2;
        }
        else if (arg == "--select-emitter")
        {
            opts.select_first_emitter = true;
        }
        else if (arg == "--selftest")
        {
            opts.run_selftest = true;
            opts.headless = true;
        }
        else if (arg == "--validation")
        {
            opts.validation = true;
        }
    }

    if (opts.new_game_dir.empty() && (!opts.game_template.empty() || !opts.game_prompt.empty()))
    {
        std::fprintf(stderr, "--game-template and --game-prompt require --new-game.\n");
        return 2;
    }
    if (!opts.new_game_dir.empty() && (!opts.initial_scene_path.empty() || !opts.import_package_path.empty() ||
                                       !opts.make_particles_gpkg.empty() || opts.run_selftest))
    {
        std::fprintf(stderr, "--new-game cannot be combined with another startup action.\n");
        return 2;
    }
    if (opts.benchmark_frames && (opts.max_frames || opts.run_selftest || !opts.make_particles_gpkg.empty() ||
                                  !opts.export_package_path.empty()))
    {
        std::fprintf(stderr, "--benchmark cannot be combined with --frames, --selftest or package export.\n");
        return 2;
    }

    if (opts.no_profile && (!opts.profile_report.empty() || opts.benchmark_profile))
    {
        std::fprintf(stderr, "--no-profile conflicts with --profile-report or --benchmark-profile.\n");
        return 2;
    }
    if ((!opts.profile_report.empty() || !opts.rhi_report.empty()) && (!opts.max_frames || opts.run_selftest || !opts.make_particles_gpkg.empty()))
    {
        std::fprintf(stderr, "--profile-report and --rhi-report require a normal --frames run.\n");
        return 2;
    }
    Genesis::Editor::EditorApp app;
    return app.run(opts);
}
