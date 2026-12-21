#include "editor/ui/game_center.hpp"
#include "editor/core/game_library.hpp"
#include "editor/core/game_studio.hpp"
#include "editor/core/mobile_export.hpp"
#include "editor/ui/editor_theme.hpp"
#include "engine/engine.hpp"
#include "resource/resource_types.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <unordered_map>
#include <utility>

#if defined(__APPLE__) || defined(__linux__)
#include <spawn.h>
#include <sys/wait.h>
extern char **environ;
#endif

namespace Genesis::Editor
{
    namespace
    {
        using Entry = GameLibrary::Game;
        using Cover = GameLibrary::Cover;

        const char *homeDirectory()
        {
            const char *home = std::getenv("HOME");
            if (!home || !*home) home = std::getenv("USERPROFILE");
            return home ? home : "";
        }

        std::string lower(std::string s)
        {
            for (auto &c : s) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
            return s;
        }

        const char *category(const Entry &game)
        {
            for (const auto &item : Studio::templates)
                if (game.archetype == item.id) return item.title.c_str();
            return game.package ? "Game package" : "Genesis project";
        }

        std::string subtitle(const Entry &game)
        {
            if (!game.problem.empty()) return game.problem;
            using Clock = std::filesystem::file_time_type::clock;
            using System = std::chrono::system_clock;
            const auto delta = std::chrono::duration_cast<System::duration>(game.modified - Clock::now());
            const auto time = System::to_time_t(System::now() + delta);
            char date[32]{};
            if (auto *t = std::localtime(&time)) std::strftime(date, sizeof(date), "   /   %Y-%m-%d", t);
            return category(game) + std::string(date);
        }

        // Bound both compressed input and decoded size before passing the PNG to
        // the engine. These are UI images, not imports into the active project.
        RHI::RHITexture *upload(Engine &engine, const Cover &cover)
        {
            const auto bytes = GameLibrary::readCover(cover);
            if (bytes.size() < 24 || std::memcmp(bytes.data(), "\x89PNG\r\n\x1a\n\0\0\0\rIHDR", 16)) return nullptr;
            auto dimension = [&](size_t i) {
                return uint32_t(bytes[i]) << 24 | uint32_t(bytes[i + 1]) << 16 |
                       uint32_t(bytes[i + 2]) << 8 | uint32_t(bytes[i + 3]);
            };
            const auto w = dimension(16), h = dimension(20);
            if (!w || !h || w > 4096 || h > 4096 || w * h > 9 * 1024 * 1024) return nullptr;
            auto image = ResourceIO::loadImageFromMemory(bytes.data(), bytes.size(), "game.center.cover");
            if (!image || image->width != w || image->height != h || image->pixels.size() != w * h * 4) return nullptr;

            RHI::TextureDesc desc;
            desc.name = "game.center.thumbnail";
            desc.usage |= uint32_t(RHI::TextureUsageFlagBits::TransferDst);
            const float scale = std::min(1.f, 512.f / std::max(w, h));
            desc.width = std::max(1u, uint32_t(w * scale));
            desc.height = std::max(1u, uint32_t(h * scale));
            auto *pixels = image->pixels.data();
            if (scale < 1.f)
                for (uint32_t y = 0; y < desc.height; ++y)
                    for (uint32_t x = 0; x < desc.width; ++x)
                    {
                        const auto src = (y * h / desc.height) * w + x * w / desc.width;
                        const auto dst = y * desc.width + x;
                        if (src != dst) std::memcpy(pixels + dst * 4, pixels + src * 4, 4);
                    }
            auto *texture = engine.device()->createTexture(desc);
            if (texture) engine.device()->writeTexture(texture, pixels, desc.width * desc.height * 4, desc.width, desc.height);
            return texture;
        }

        void release(Engine &engine, RHI::RHITexture *texture)
        {
            if (!texture) return;
            engine.render().forgetTexture(texture);
            engine.render().frames().release(texture);
        }

        // Small, deterministic illustrations for projects that don't have a
        // screenshot yet. Draw in a 200 x 100 design space, never render a scene.
        void illustration(ImDrawList *dl, ImVec2 at, float width, float height, const Entry &game)
        {
            const auto key = lower(game.archetype + " " + game.title);
            auto has = [&](const char *s) { return key.find(s) != std::string::npos; };
            const bool hills = has("platform") || has("flappy");
            const bool cards = has("card");
            const bool board = has("gomoku");
            const bool pool = has("billiard");
            const bool cubes = has("3d") || has("cascade");
            const bool arcade = has("2d_arcade") || has("particle");
            ImU32 sky = IM_COL32(24, 21, 76, 255), horizon = IM_COL32(98, 50, 175, 255);
            if (hills) { sky = IM_COL32(39, 126, 177, 255); horizon = IM_COL32(153, 245, 206, 255); }
            else if (cards || arcade) { sky = IM_COL32(77, 27, 82, 255); horizon = IM_COL32(219, 76, 91, 255); }
            else if (pool || board) { sky = IM_COL32(12, 54, 67, 255); horizon = IM_COL32(33, 149, 123, 255); }
            else if (cubes) { sky = IM_COL32(18, 38, 90, 255); horizon = IM_COL32(71, 126, 210, 255); }
            constexpr ImU32 gold = IM_COL32(255, 213, 102, 255), mint = IM_COL32(90, 248, 221, 255);
            constexpr ImU32 coral = IM_COL32(255, 108, 121, 255), ink = IM_COL32(22, 28, 59, 255);
            const float unit = height / 100.f;
            auto p = [&](float x, float y) { return ImVec2(at.x + x * width / 200.f, at.y + y * unit); };
            auto diamond = [&](float x, float y, float r, ImU32 color) {
                dl->AddQuadFilled(p(x, y - r), p(x + r * .75f, y), p(x, y + r), p(x - r * .75f, y), color);
            };
            dl->PushClipRect(at, p(200, 100), true);
            dl->AddRectFilledMultiColor(at, p(200, 100), sky, sky, horizon, horizon);
            for (int i = 1; i <= 38; ++i)
                dl->AddCircleFilled(p(i * 37 % 200, (i * i * 13 + 7) % 97), (.45f + (i % 3) * .25f) * unit,
                                    IM_COL32(255, 255, 255, 115), 6);
            if (hills)
            {
                dl->AddCircleFilled(p(156, 30), 17 * unit, IM_COL32(255, 244, 175, 255));
                for (int i = -1; i < 5; ++i)
                    dl->AddTriangleFilled(p(i * 51, 101), p(i * 51 + 48, 32 + (i & 1) * 18), p(i * 51 + 108, 101),
                                          IM_COL32(37, 125, 134, 145));
                for (int i = 0; i < 3; ++i)
                {
                    float x = i * 78.f - 11, y = 80.f - (i % 2) * 17;
                    dl->AddRectFilled(p(x, y), p(x + 61, 102), ink, 4);
                    dl->AddRectFilled(p(x, y), p(x + 61, y + 6), mint, 3);
                    diamond(x + 28, y - 16, 6, gold);
                }
                dl->AddRectFilled(p(49, 46), p(64, 61), coral, 4);
                dl->AddRectFilled(p(58, 49), p(61, 54), IM_COL32_WHITE);
            }
            else if (cards)
            {
                for (int i : {-1, 1, 0})
                {
                    const float x = 100 + 32 * i, y = i ? 59 : 49, d = i * 10.f;
                    ImVec2 a = p(x - 18 + d, y - 27 - d * .6f), b = p(x + 18 + d, y - 27 + d * .6f);
                    ImVec2 c = p(x + 18 - d, y + 27 + d * .6f), e = p(x - 18 - d, y + 27 - d * .6f);
                    dl->AddQuadFilled(a, b, c, e, i ? sky : ink);
                    dl->AddQuad(a, b, c, e, i ? coral : gold, 2 * unit);
                    diamond(x, y, 12, i ? coral : gold);
                }
            }
            else if (pool || board)
            {
                if (board)
                    for (int i = 0; i < 12; ++i)
                    {
                        dl->AddLine(p(4 + i * 16, 0), p(4 + i * 16, 100), IM_COL32(7, 24, 45, 95));
                        dl->AddLine(p(0, 2 + i * 16), p(200, 2 + i * 16), IM_COL32(7, 24, 45, 95));
                    }
                const ImU32 colors[] = {coral, gold, IM_COL32_WHITE, ink, mint};
                for (int i = -2; i <= 2; ++i)
                {
                    auto pos = board ? p(100 + i * 16, 50 + (i % 2) * 16) : p(100 + i * 25, 50 + (i % 2) * 13);
                    float r = (board ? 7.f : 13.f) * unit;
                    dl->AddCircleFilled({pos.x, pos.y + 2 * unit}, r, IM_COL32(0, 0, 0, 70));
                    dl->AddCircleFilled(pos, r, board ? (i % 2 ? ink : IM_COL32_WHITE) : colors[i + 2]);
                    dl->AddCircleFilled({pos.x - r * .3f, pos.y - r * .4f}, r * .24f, IM_COL32(255, 255, 255, 155));
                }
            }
            else if (cubes)
            {
                for (int i = -5; i <= 5; ++i)
                    dl->AddLine(p(100 + i * 15, 56), p(100 + i * 45, 100), IM_COL32(133, 214, 255, 70));
                auto cube = [&](float x, float y, float r, ImU32 color) {
                    auto a = p(x - r, y), b = p(x, y - r * .52f), c = p(x + r, y), d = p(x, y + r * .52f);
                    auto foot = p(x, y + r * 1.55f);
                    dl->AddQuadFilled(a, b, c, d, color);
                    dl->AddQuadFilled(a, d, foot, p(x - r, y + r), sky);
                    dl->AddQuadFilled(d, c, p(x + r, y + r), foot, ink);
                    dl->AddQuad(a, b, c, d, IM_COL32(255, 255, 255, 190), unit);
                };
                cube(51, 55, 14, coral);
                cube(150, 33, 14, gold);
                cube(101, 35, 29, mint);
            }
            else
            {
                // Orbit trails and a bright player silhouette for arcade / dodge.
                for (int i = 0; i < 3; ++i)
                    dl->AddCircle(p(100, 51), (22 + 16 * i) * unit, IM_COL32(224, 218, 255, 56), 48, unit);
                for (int i = 0; i < 27; ++i)
                {
                    const float t = i * 2.4f, radius = 30 + (i * 7 % 67);
                    const auto pos = p(100 + radius * std::cos(t), 51 + radius * .52f * std::sin(t));
                    const ImU32 color = i % 3 == 0 ? gold : (i % 3 == 1 ? coral : mint);
                    dl->AddCircleFilled(pos, unit * (1 + i % 3), color, 10);
                }
                dl->AddCircleFilled(p(100, 51), 23 * unit, IM_COL32(112, 233, 255, 28));
                if (arcade) diamond(100, 51, 17, gold);
                else
                {
                    dl->AddTriangleFilled(p(84, 48), p(117, 35), p(99, 55), IM_COL32_WHITE);
                    dl->AddTriangleFilled(p(99, 55), p(117, 35), p(105, 69), mint);
                }
            }
            dl->PopClipRect();
        }

        void label(ImDrawList *dl, ImVec2 pos, const std::string &text, ImU32 color, float width)
        {
            auto *font = ImGui::GetFont();
            const auto size = ImGui::GetFontSize();
            const char *end = nullptr;
            font->CalcTextSizeA(size, width, 0, text.c_str(), nullptr, &end);
            if (*end)
            {
                const float dots = ImGui::CalcTextSize("...").x;
                auto fit = font->CalcTextSizeA(size, width - dots, 0, text.c_str(), nullptr, &end);
                dl->AddText({pos.x + fit.x, pos.y}, color, "...");
            }
            dl->AddText(pos, color, text.c_str(), end);
        }

        struct ExportForm
        {
            Entry game;
            char output[4097]{}, app_id[256]{}, app_name[256]{}, icon[4097]{}, device[256]{}, build[4097]{};
            char signing_config[4097]{}, version[32] = "1.0.0";
            int build_number = 1;
            int platform = 0, quality = 0;
            bool open = false, profile = false, confirm = false, custom_output = false;
            bool web = false, preview = false;

            static constexpr const char *platforms[] = {"android", "ios-simulator", "ios", "aab", "ipa"};
            bool release() const { return platform == 3 || platform == 4; }
            static constexpr const char *qualities[] = {"", "adaptive", "scene", "quality", "performance"};

            void suggestOutput()
            {
                GameExportOptions options;
                options.platform = web ? "web" : platforms[platform];
                const auto path = options.defaultOutput(game, homeDirectory());
                std::snprintf(output, sizeof(output), "%s", path.size() < sizeof(output) ? path.c_str() : "");
            }

            void draw(GameExport &job, bool can_export)
            {
                const char *title = web ? "Export Web" : "Export mobile";
                if (open) { ImGui::OpenPopup(title); open = false; }
                const auto size = ImGui::GetMainViewport()->WorkSize;
                ImGui::SetNextWindowSize({std::min(580.f, size.x * .95f), 0});
                ImGui::SetNextWindowSizeConstraints({0, 0}, {size.x, size.y * .95f});
                if (!ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;

                ImGui::TextColored(Theme::vec4(Theme::kAccentBright), "%s", game.title.c_str());
                ImGui::TextWrapped("%s", GameExportOptions::target(game).c_str());
                ImGui::Separator();
                bool start = false;
                if (web)
                {
                    ImGui::TextWrapped("Create a local WebGPU site from the saved game. No upload. "
                                       "Use an empty folder or replace a previous Web export.");
                    ImGui::SetNextItemWidth(-90);
                    ImGui::InputTextWithHint("Output", "Absolute folder outside the project", output, sizeof(output));
                    ImGui::TextWrapped("Requires a built Web Player. Lua only; no live camera or video decoding.");
                    ImGui::BeginDisabled(!can_export || !*output);
                    start = ImGui::Button("Export Web");
                    ImGui::EndDisabled();
                }
                else if (confirm && release())
                {
                    ImGui::TextWrapped("Sign %s: %s  %s (%d)", platforms[platform], app_id, version, build_number);
                    ImGui::TextWrapped("Signing configuration: %s", signing_config);
                    ImGui::TextWrapped("Output: %s", output);
                    ImGui::TextWrapped("Only sign trusted games. This replaces a matching local build. No upload or install.");
                    ImGui::BeginDisabled(!can_export);
                    start = ImGui::Button("Confirm build and sign");
                    ImGui::EndDisabled();
                    ImGui::SameLine();
                    if (ImGui::Button("Back")) confirm = false;
                }
                else if (confirm)
                {
                    ImGui::TextWrapped("Install and launch on %s: %s", platforms[platform], *device ? device : "auto-detect one device");
                    ImGui::TextWrapped("App ID: %s", *app_id ? app_id : "generated from the game");
                    ImGui::PushStyleColor(ImGuiCol_Text, Theme::kWarning);
                    ImGui::TextWrapped("This will replace any installed app with the same ID. Only install games you trust.");
                    ImGui::PopStyleColor();
                    ImGui::BeginDisabled(!can_export);
                    start = ImGui::Button("Confirm build and install");
                    ImGui::EndDisabled();
                    ImGui::SameLine();
                    if (ImGui::Button("Back")) confirm = false;
                }
                else
                {
                    ImGui::PushItemWidth(-110);
                    if (ImGui::Combo("Platform", &platform,
                                     "Android APK\0iOS Simulator\0iOS device\0Android AAB (signed)\0iOS IPA (signed)\0"))
                    {
                        device[0] = build[0] = signing_config[0] = '\0';
                        profile = false;
                        if (!custom_output) suggestOutput();
                    }
                    if (ImGui::InputTextWithHint("Output", "Required folder outside the project", output, sizeof(output)))
                        custom_output = true;
                    ImGui::InputTextWithHint("App ID", release() ? "Required, e.g. com.example.game" : "Auto from game",
                                             app_id, sizeof(app_id));
                    ImGui::InputTextWithHint("App name", "Auto from scene", app_name, sizeof(app_name));
                    ImGui::InputTextWithHint("Icon", platform == 4 ? "Required 1024x1024 PNG" : "Optional square PNG path",
                                             icon, sizeof(icon));
                    ImGui::Combo("Quality", &quality, "Default (adaptive)\0Adaptive\0Scene\0Quality\0Performance\0");
                    ImGui::TextWrapped("Short clips (up to 120 s) are converted locally with FFmpeg. "
                                       "The mobile copy can be larger. Source files stay unchanged.");
                    ImGui::InputTextWithHint("Build dir", "Default platform cache", build, sizeof(build));
                    if (release())
                    {
                        ImGui::InputText("Version", version, sizeof(version));
                        ImGui::InputInt("Build no.", &build_number);
                        ImGui::InputTextWithHint("Signing", "Absolute path to external signing JSON", signing_config,
                                                 sizeof(signing_config));
                        ImGui::TextWrapped("%s", platform == 3 ?
                            "Upload key and alias in JSON. Set GENESIS_ANDROID_STORE_PASSWORD before launching Editor." :
                            "Distribution profile and exact Keychain identity in JSON. No automatic certificate selection.");
                    }
                    else ImGui::Checkbox("Log performance samples", &profile);
                    const bool installable = platform == 0 || platform == 1;
                    if (installable)
                        ImGui::InputTextWithHint("Device", platform == 0 ? "Optional serial for install" : "Optional simulator UDID",
                                                 device, sizeof(device));
                    else if (!release()) ImGui::TextWrapped("Build only. A physical iOS device requires signing and provisioning.");
                    ImGui::PopItemWidth();
                    ImGui::Separator();
                    ImGui::BeginDisabled(!can_export || !*output ||
                        (release() && (!*app_id || !*version || build_number < 1 || !*signing_config ||
                                       (platform == 4 && !*icon))));
                    ImGui::PushStyleColor(ImGuiCol_Button, Theme::kAccentDim);
                    if (release())
                    {
                        if (ImGui::Button("Build and sign...")) confirm = true;
                    }
                    else start = ImGui::Button("Build only", {110, 0});
                    ImGui::PopStyleColor();
                    if (installable)
                    {
                        ImGui::SameLine();
                        if (ImGui::Button("Build and install...")) confirm = true;
                    }
                    ImGui::EndDisabled();
                }
                ImGui::SameLine();
                if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
                if (start)
                {
                    GameExportOptions options;
                    options.platform = web ? "web" : platforms[platform];
                    options.output = output;
                    options.app_id = app_id;
                    options.app_name = app_name;
                    options.icon = icon;
                    options.quality = qualities[quality];
                    options.profile = profile;
                    options.build_dir = build;
                    options.install_confirmed = confirm && !release();
                    options.signing_confirmed = confirm && release();
                    options.signing_config = signing_config;
                    options.version = version;
                    options.build_number = build_number;
                    options.device = device;
                    job.start(game, std::move(options));
                    ImGui::CloseCurrentPopup();
                }
                ImGui::EndPopup();
            }
        };
    }

    struct GameCenter::State
    {
        GameLibrary library{homeDirectory(), std::filesystem::path(GENESIS_ASSET_DIR) / "packages",
                            std::filesystem::path(GENESIS_ASSET_DIR).parent_path() / "games"};
        struct Thumbnail
        {
            Cover source;
            RHI::RHITexture *texture = nullptr;
            int last_use = 0;
        };
        std::unordered_map<std::string, Thumbnail> thumbnails;
        Thumbnail draft;
        std::vector<const Entry *> results;
        char search[256]{}, folder[4097]{};
        std::string scene, error;
        int filter = 0, sort = 0, last_draw = -1, uploads = 0;
        bool folders = false, dirty = true, pending_settings = false, settings_error = false;
        GameExport job;
        ExportForm form;

        void exportStatus()
        {
            if (job.busy())
            {
                if (form.preview)
                    ImGui::TextColored(Theme::vec4(Theme::kAccentBright), "Browser preview: http://127.0.0.1:8080/");
                else
                    ImGui::TextColored(Theme::vec4(Theme::kAccentBright), "Building for %s...",
                                       form.web ? "WebGPU" : form.platforms[form.platform]);
                ImGui::SameLine();
                if (ImGui::SmallButton(form.preview ? "Stop preview" : "Cancel export")) job.cancel();
                ImGui::TextWrapped("%s", form.game.title.c_str());
                return;
            }
            const auto &result = job.result();
            if (result.message.empty()) return;
            ImGui::TextColored(Theme::vec4(result.ok ? Theme::kSuccess : Theme::kWarning),
                               "%s export %s", form.web ? "Web" : "Mobile", result.ok ? "complete" : "stopped");
            if (result.ok && form.web)
            {
                ImGui::SameLine();
                if (ImGui::SmallButton("Preview in browser"))
                {
                    GameExportOptions options;
                    options.platform = "web";
                    options.output = form.output;
                    options.preview_web = form.preview = true;
                    job.start(form.game, std::move(options));
                    return;
                }
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Copy result")) ImGui::SetClipboardText(result.message.c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton("Dismiss")) { job.dismiss(); return; }
            if (!result.ok) ImGui::BeginChild("##mobile-error", {0, 92}, true);
            ImGui::PushTextWrapPos(0);
            ImGui::TextUnformatted(result.message.c_str());
            ImGui::PopTextWrapPos();
            if (!result.ok)
            {
                if (ImGui::IsWindowAppearing()) ImGui::SetScrollHereY(1.f);
                ImGui::EndChild();
            }
        }

        // Built-in runtime games have no editable scene. Start the matching
        // Player only after a click, with a literal package argument, no shell.
#if defined(__APPLE__) || defined(__linux__)
        pid_t player = -1;
        void checkPlayer()
        {
            int status = 0;
            if (player > 0 && waitpid(player, &status, WNOHANG) == player)
            {
                player = -1;
                if (!WIFEXITED(status) || WEXITSTATUS(status))
                    error = "Player could not run this package. Check the output log.";
            }
        }
#endif
        void launchPlayer(const Entry &game)
        {
#if defined(__APPLE__) || defined(__linux__)
            if (player > 0)
            {
                error = "Close the current preview window before opening another.";
                return;
            }
            char binary[] = GENESIS_STUDIO_PLAYER;
            char option[] = "--package";
            char *args[] = {binary, option, const_cast<char *>(game.path.c_str()), nullptr};
            pid_t pid;
            if (posix_spawn(&pid, binary, nullptr, nullptr, args, environ) == 0)
            {
                player = pid;
                error.clear();
                library.remember(game.path);
                pending_settings = true;
                return;
            }
#endif
            error = "This game needs the standalone genesis_player --package <file.gpkg>.";
        }

        void sync(Engine &engine)
        {
            if (engine.isInitialized() && engine.config().enable_ui && !engine.config().headless)
                settings_error = !library.syncSettings();
            pending_settings = false;
        }

        void refresh(Engine &engine, const std::string &current_scene)
        {
            sync(engine);
            if (last_draw == -1) std::snprintf(folder, sizeof(folder), "%s", library.folder().c_str());
            scene = current_scene;
            results.clear();
            library.refresh(scene);
            // Preserve unchanged thumbnails across refreshes, searches and tab changes.
            for (auto it = thumbnails.begin(); it != thumbnails.end();)
            {
                const auto &old = it->second.source;
                auto matches = [&](const Entry &g) { return g.cover == old; };
                const auto &games = library.games();
                if (std::any_of(games.begin(), games.end(), matches)) { ++it; continue; }
                release(engine, it->second.texture);
                it = thumbnails.erase(it);
            }
            dirty = false;
        }

        RHI::RHITexture *thumbnail(Engine &engine, const Cover &cover)
        {
            if (cover.path.empty()) return nullptr;
            auto it = thumbnails.find(cover.path);
            if (it == thumbnails.end())
            {
                if (uploads >= 2) return nullptr;
                // Never evict an image already submitted to this frame's ImDrawList.
                if (thumbnails.size() >= 64)
                {
                    auto oldest = std::min_element(thumbnails.begin(), thumbnails.end(), [](const auto &a, const auto &b) {
                        return a.second.last_use < b.second.last_use;
                    });
                    if (oldest->second.last_use == last_draw) return nullptr;
                    release(engine, oldest->second.texture);
                    thumbnails.erase(oldest);
                }
                ++uploads;
                // Cache failures too: a corrupt PNG must not be decoded every frame.
                it = thumbnails.emplace(cover.path, Thumbnail{cover, upload(engine, cover)}).first;
            }
            it->second.last_use = last_draw;
            return it->second.texture;
        }

        void select()
        {
            const auto needle = lower(search);
            results.clear();
            for (const auto &game : library.games())
            {
                if (filter == 0 && game.verified_copy) continue;
                if ((filter == 1 && game.package) || (filter == 2 && !game.package)) continue;
                if (!needle.empty() && lower(game.title + " " + game.archetype + " " + category(game) + " " +
                                             game.path).find(needle) == std::string::npos) continue;
                results.push_back(&game);
            }
            if (sort)
                std::stable_sort(results.begin(), results.end(), [](const Entry *a, const Entry *b) {
                    return lower(a->title) < lower(b->title);
                });
        }

        Action card(Engine &engine, const Entry &game, ImVec2 at, float width, float height, float art, bool can_switch)
        {
            auto *dl = ImGui::GetWindowDrawList();
            const bool current = game.path == library.current();
            const ImVec2 bottom{at.x + width, at.y + height}, edge{bottom.x, at.y + art};
            dl->AddRectFilled(at, bottom, Theme::kBgPanel, 5);
            if (auto *tex = thumbnail(engine, game.cover))
            {
                const float ratio = (width / art) / (float(tex->width()) / tex->height());
                const float u = std::min(1.f, ratio) * .5f, v = std::min(1.f, 1.f / ratio) * .5f;
                dl->AddImageRounded((ImTextureID)tex, at, edge, {.5f - u, .5f - v}, {.5f + u, .5f + v},
                                    IM_COL32_WHITE, 5.f, ImDrawFlags_RoundCornersTop);
            }
            else illustration(dl, at, width, art, game);
            const float line = ImGui::GetTextLineHeight();
            const char *tag = current ? "Open" : (game.package ? ".gpkg" : "Project");
            dl->AddRectFilled({at.x + 8, at.y + 8}, {at.x + 36 + ImGui::CalcTextSize(tag).x, at.y + line + 14},
                              IM_COL32(12, 19, 35, 200), 4);
            dl->AddCircleFilled({at.x + 18, at.y + 11 + line / 2}, 3.2f,
                                current ? Theme::kSuccess : (game.package ? Theme::kNodeVfx : Theme::kAccentBright));
            dl->AddText({at.x + 27, at.y + 11}, Theme::kTextBright, tag);
            const bool hovered = ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(at, bottom);
            dl->AddRect(at, bottom, current || hovered ? Theme::kAccentBright : Theme::kBorder, 5);
            label(dl, {at.x + 10, edge.y + 8}, game.title, Theme::kTextBright, width - 20);
            label(dl, {at.x + 10, edge.y + 12 + line}, subtitle(game),
                  game.problem.empty() ? Theme::kTextDim : Theme::kWarning, width - 20);
            if (hovered && ImGui::GetMousePos().y < bottom.y - 75)
                ImGui::SetTooltip("%s\n%s", game.title.c_str(), game.path.c_str());

            Action action;
            ImGui::PushID(game.path.c_str());
            ImGui::SetCursorScreenPos({at.x + 10, bottom.y - 70});
            ImGui::BeginDisabled(!can_switch || !game.problem.empty());
            const float play = game.package ? width - 20 : (width - 28) * .42f;
            ImGui::PushStyleColor(ImGuiCol_Button, Theme::kAccentDim);
            if (ImGui::Button(game.player_only ? "Open in Player" : game.package ? "Preview package" : "Preview", {play, 27}))
                action = {Action::Play, game.path};
            ImGui::PopStyleColor();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Run this game. Only preview projects and packages you trust.");
            if (!game.package)
            {
                ImGui::SameLine(0, 8);
                if (ImGui::Button(width >= 248 ? "Continue editing" : "Edit", {width - play - 28, 27}))
                    action = {Action::Edit, game.path};
            }
            ImGui::SetCursorScreenPos({at.x + 10, bottom.y - 37});
            ImGui::BeginDisabled(!game.package && game.project_file.empty());
            const float mobile_width = std::floor((width - 28) * .54f);
            const bool mobile = ImGui::Button(width >= 248 ? "Export mobile..." : "Mobile...", {mobile_width, 27});
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("Build Android or iOS from a saved Genesis project or native .gpkg.");
            ImGui::SameLine(0, 8);
            const bool web = ImGui::Button(width >= 226 ? "Export Web..." : "Web...", {width - 28 - mobile_width, 27});
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("Export a local WebGPU site from a saved project or .gpkg.");
            if (mobile || web)
            {
                form = {};
                form.web = web;
                form.game = game;
                form.suggestOutput();
                form.open = true;
                job.dismiss();
            }
            ImGui::EndDisabled();
            ImGui::EndDisabled();
            ImGui::PopID();
            if (action.kind != Action::None && !GameLibrary::available(game))
            {
                dirty = true;
                error = "The scene or package is no longer available. Check its location.";
                return {};
            }
            if (action.kind == Action::Play && game.player_only)
            {
                launchPlayer(game);
                return {};
            }
            return action;
        }
    };

    GameCenter::GameCenter() : state_(std::make_unique<State>()) {}
    GameCenter::~GameCenter() = default;

    bool GameCenter::exporting()
    {
        state_->job.poll();
        return state_->job.busy();
    }

    void GameCenter::cancelExport() { state_->job.cancel(); }

    void GameCenter::remember(const std::string &scene_or_package)
    {
        state_->library.remember(scene_or_package);
        state_->pending_settings = state_->dirty = true;
    }

    void GameCenter::shutdown(Engine &engine)
    {
        auto &s = *state_;
        s.job.shutdown();
        if (s.pending_settings) s.sync(engine);
        release(engine, s.draft.texture);
        s.draft = {};
        for (const auto &item : s.thumbnails) release(engine, item.second.texture);
        s.thumbnails.clear();
    }

    void GameCenter::drawDraftPreview(Engine &engine, const std::string &png)
    {
        // Each draft owns a unique scratch path, retained until Apply or Discard.
        auto &draft = state_->draft;
        if (draft.source.path != png)
        {
            release(engine, draft.texture);
            draft = {};
            draft.source.path = png;
            std::error_code ec;
            draft.source.modified = std::filesystem::last_write_time(png, ec);
            if (!ec) draft.source.bytes = std::filesystem::file_size(png, ec);
            if (!ec) draft.texture = upload(engine, draft.source);
        }
        if (!draft.texture) return;
        const float w = std::min(400.f, ImGui::GetContentRegionAvail().x);
        ImGui::Image((ImTextureID)draft.texture, {w, w * draft.texture->height() / draft.texture->width()});
    }

    GameCenter::Action GameCenter::draw(Engine &engine, const std::string &current_scene, bool can_switch)
    {
        auto &s = *state_;
        const bool exporting = this->exporting();
        can_switch = can_switch && !exporting;
        Action action;
#if defined(__APPLE__) || defined(__linux__)
        s.checkPlayer();
#endif
        const int frame = ImGui::GetFrameCount();
        if (s.dirty || s.scene != current_scene || frame > s.last_draw + 1)
        {
            s.refresh(engine, current_scene);
            s.select();
        }
        s.last_draw = frame;
        s.uploads = 0;

        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {18, 15});
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {8, 9});
        ImGui::BeginChild("##game-center", {}, false, ImGuiWindowFlags_AlwaysUseWindowPadding);
        const auto width = ImGui::GetContentRegionAvail().x;
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(Theme::vec4(Theme::kAccentBright), "GAME CENTER");
        if (width > 470)
        {
            ImGui::SameLine();
            ImGui::TextColored(Theme::vec4(Theme::kTextDim), "/  %zu %s", s.results.size(),
                               s.filter == 2 ? "packages" : s.filter == 1 ? "projects" : "games");
        }
        if (width > 395) ImGui::SameLine(ImGui::GetCursorStartPos().x + width - 262);
        if (ImGui::Button("Folders", {68, 0})) s.folders = !s.folders;
        ImGui::SameLine();
        if (ImGui::Button("Refresh", {72, 0}))
        {
            s.error.clear();
            s.dirty = true;
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(!can_switch);
        ImGui::PushStyleColor(ImGuiCol_Button, Theme::kAccentDim);
        if (ImGui::Button("+ New game", {106, 0})) action.kind = Action::NewGame;
        ImGui::PopStyleColor();
        ImGui::EndDisabled();

        if (s.folders)
        {
            ImGui::TextWrapped("Scanning ~/GenesisGames and built-in packages. Add one more folder:");
            ImGui::SetNextItemWidth(-138);
            bool scan = ImGui::InputTextWithHint("##folder", "Project or collection folder", s.folder, sizeof(s.folder),
                                                 ImGuiInputTextFlags_EnterReturnsTrue);
            ImGui::SameLine();
            scan |= ImGui::Button("Scan", {56, 0});
            ImGui::SameLine();
            if (ImGui::Button("Reset", {66, 0})) { s.folder[0] = '\0'; scan = true; }
            if (scan)
            {
                if (s.library.setFolder(s.folder))
                {
                    s.error.clear();
                    s.dirty = s.pending_settings = true;
                }
                else s.error = "Enter a readable folder without hidden directories or symbolic links.";
            }
        }
        ImGui::SetNextItemWidth(width > 390 ? -242.f : -1.f);
        bool changed = ImGui::InputTextWithHint("##search", "Search games or templates", s.search, sizeof(s.search));
        if (width > 390) ImGui::SameLine();
        ImGui::SetNextItemWidth(118);
        changed |= ImGui::Combo("##filter", &s.filter, "All games\0Projects\0Packages\0");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(108);
        changed |= ImGui::Combo("##sort", &s.sort, "Recent\0Name A-Z\0");
        if (changed) s.select();

        ImGui::PushStyleColor(ImGuiCol_Text, Theme::kWarning);
        if (!can_switch && !exporting) ImGui::TextWrapped("Save changes or finish the current Studio task before switching games.");
        if (!s.error.empty()) ImGui::TextWrapped("%s", s.error.c_str());
        else if (!s.library.warning().empty()) ImGui::TextWrapped("%s", s.library.warning().c_str());
        if (s.settings_error) ImGui::TextWrapped("Game Center settings unavailable. Changes are kept for this session.");
        ImGui::PopStyleColor();
        s.exportStatus();
        ImGui::Separator();

        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
        if (ImGui::BeginChild("##gallery", {}, false))
        {
            if (changed) ImGui::SetScrollY(0);
            if (s.results.empty())
            {
                ImGui::TextWrapped(s.library.games().empty() ? "No games found. Create a new game or scan a folder."
                                                              : "No matching games. Try another search or filter.");
            }
            else
            {
                constexpr float gap = 12.f;
                const float space = std::max(140.f, ImGui::GetContentRegionAvail().x);
                const int columns = std::max(1, int((space + gap) / 242.f));
                const float w = std::floor((space + gap) / columns - gap);
                const float art = std::floor(w * 9.f / 16.f);
                const float h = art + ImGui::GetTextLineHeight() * 2 + 93;
                const int count = int(s.results.size());
                ImGuiListClipper clipper;
                clipper.Begin((count + columns - 1) / columns, h + gap);
                while (clipper.Step())
                    for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row)
                    {
                        const auto start = ImGui::GetCursorScreenPos();
                        for (int col = 0; col < columns && row * columns + col < count; ++col)
                        {
                            const auto &game = *s.results[row * columns + col];
                            auto click = s.card(engine, game, {start.x + col * (w + gap), start.y}, w, h, art, can_switch);
                            if (click.kind != Action::None) action = std::move(click);
                        }
                        ImGui::SetCursorScreenPos(start);
                        ImGui::Dummy({space, h + gap - ImGui::GetStyle().ItemSpacing.y});
                    }
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        s.form.draw(s.job, can_switch);
        ImGui::EndChild();
        ImGui::PopStyleVar(2);
        return can_switch ? action : Action{};
    }
}
