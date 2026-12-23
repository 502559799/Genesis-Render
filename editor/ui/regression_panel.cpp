#include "editor/ui/regression_panel.hpp"
#include "editor/core/studio_process.hpp"
#include "editor/ui/editor_theme.hpp"
#include "editor/ui/preview_texture.hpp"
#include "engine/engine.hpp"
#include "external/json.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>

namespace Genesis::Editor
{
    namespace
    {
        namespace fs = std::filesystem;
        using Json = nlohmann::json;
        const ImVec4 good{.38f, .89f, .70f, 1}, bad{1, .49f, .39f, 1}, accent{.45f, .78f, 1, 1};

        std::string field(const Json &obj, const char *key)
        {
            const auto it = obj.find(key);
            return it != obj.end() && it->is_string() ? it->get<std::string>() : "";
        }

        double number(const Json &obj, const char *key)
        {
            const auto it = obj.find(key);
            return it != obj.end() && it->is_number() ? it->get<double>() : -1;
        }

        std::string list(const Json &obj, const char *key)
        {
            std::string result;
            if (obj.contains(key) && obj[key].is_array())
                for (const auto &value : obj[key])
                    if (value.is_string()) result += (result.empty() ? "" : ", ") + value.get<std::string>();
            return result;
        }

        bool runName(const std::string &s)
        {
            return s.size() < 80 && s.rfind("run-", 0) == 0 &&
                s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") == std::string::npos;
        }

        fs::path outputDir(const std::string &scene, const std::string &backend)
        {
            uint64_t hash = 14695981039346656037ull;
            for (unsigned char c : scene) hash = (hash ^ c) * 1099511628211ull;
            return fs::path(GENESIS_STUDIO_PLAYER).parent_path().parent_path() /
                   "regression" / (fs::path(scene).filename().string().substr(0, 90) + "-" + std::to_string(hash)) / backend;
        }

        Json loadLatest(const fs::path &dir)
        {
            const auto path = dir / "latest.json";
            std::error_code ec;
            if (!fs::is_regular_file(path, ec)) return nullptr;
            if (fs::file_size(path, ec) > 2 * 1024 * 1024) return {{"error", "Report too large"}};
            std::ifstream in(path);
            return Json::parse(in, nullptr, false);
        }

        void metricsTable(const Json &row)
        {
            struct Metric { const char *key, *name; };
            constexpr Metric metrics[] = {
                {"frame_p50_ms", "Frame P50 (ms)"}, {"frame_p95_ms", "Frame P95 (ms)"},
                {"render_p50_ms", "Render CPU P50 (ms)"}, {"update_p50_ms", "Update CPU P50 (ms)"},
                {"gpu_p50_ms", "GPU P50 (ms)"}, {"gpu_p95_ms", "GPU P95 (ms)"},
                {"fps", "Headless FPS"}, {"peak_rss_mib", "Peak RSS (MiB)"},
                {"gpu_texture_mib", "GPU textures (MiB)"}, {"cpu_asset_mib", "CPU assets (MiB)"},
                {"draws", "Draw calls"}, {"triangles", "Triangles"}
            };
            if (!ImGui::BeginTable("##timing", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV)) return;
            ImGui::TableSetupColumn("Measurement", ImGuiTableColumnFlags_WidthStretch, 1.65f);
            ImGui::TableSetupColumn("Baseline");
            ImGui::TableSetupColumn("Current");
            ImGui::TableSetupColumn("Change");
            ImGui::TableHeadersRow();
            const auto &current = row["metrics"];
            const auto &old = row.contains("previous") ? row["previous"] : current;
            for (const auto &m : metrics)
            {
                const double before = number(old, m.key), now = number(current, m.key);
                const bool first = !row.contains("previous");
                const bool failed = row.contains("failures") &&
                    std::find(row["failures"].begin(), row["failures"].end(), Json(m.key)) != row["failures"].end();
                ImGui::TableNextRow();
                if (failed) ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, IM_COL32(110, 45, 42, 160));
                ImGui::TableNextColumn(); ImGui::TextUnformatted(m.name);
                ImGui::TableNextColumn();
                const char *format = before > 0 && before < .001 ? "%.6f" : "%.3f";
                if (before >= 0) ImGui::Text(format, before); else ImGui::TextDisabled("N/A");
                ImGui::TableNextColumn();
                if (first) ImGui::TextDisabled("-");
                else if (now >= 0) ImGui::Text(format, now);
                else ImGui::TextDisabled("N/A");
                ImGui::TableNextColumn();
                if (first || before < 0 || now < 0) ImGui::TextDisabled("-");
                else if (before == 0) ImGui::Text("%+.3f", now);
                else ImGui::TextColored(failed ? bad : ImGui::GetStyleColorVec4(ImGuiCol_Text),
                                        "%+.1f%%", (now - before) / before * 100.);
            }
            ImGui::EndTable();
        }
    }

    struct RegressionPanel::State
    {
        std::atomic_bool cancel{false};
        std::future<Json> job;
        fs::path external, dir;
        std::string selected, message, image_key;
        enum class Source { Saved, Arena, Pbr };
        Source source = Source::Saved;
        bool all = false, parity = false, baseline = false;
        int zoom = -1;
        Json report;
        std::array<RHI::RHITexture *, 3> textures{};

        // Validate run directories and restrict file names to known backends.
        // A saved report can select images, never a program or a scene to run.
        void accept(Json doc)
        {
            report = nullptr;
            message.clear();
            selected.clear();
            image_key.clear();
            zoom = -1;
            parity = false;
            std::error_code ec;
            baseline = fs::is_regular_file(dir / "baseline.json", ec);
            if (doc.is_null())
            {
                if (!external.empty()) message = "No latest.json in the selected report folder.";
                return;
            }
            if (doc.contains("error")) { message = field(doc, "error"); return; }
            if (number(doc, "schema") != 1 || !runName(field(doc, "run")) ||
                (!field(doc, "baseline").empty() && !runName(field(doc, "baseline"))) ||
                !doc.contains("results") || !doc["results"].is_object() || !doc.contains("config"))
            {
                message = "Invalid or unsupported regression report.";
                return;
            }
            for (auto name : {"gl", "vulkan", "metal", "webgpu"})
                if (doc["results"].contains(name))
                {
                    const auto &row = doc["results"][name];
                    if (selected.empty()) selected = name;
                    if (row.contains("error") || !list(row, "failures").empty()) { selected = name; break; }
                }
            if (selected.empty()) { message = "No backend results."; return; }
            report = std::move(doc);
        }

        void launch(const std::string &scene, const std::string &assets, const std::string &backend, bool record)
        {
            const char *python = std::getenv("GENESIS_STUDIO_PYTHON");
            const auto tool = fs::path(GENESIS_STUDIO_WORKER).parent_path() / "genesis_regression.py";
            std::vector<std::string> argv{python && *python ? python : GENESIS_STUDIO_PYTHON, "-B", tool.string(),
                record ? "record" : "compare", scene, "--assets", assets, "--player", GENESIS_STUDIO_PLAYER,
                "--out", dir.string()};
            if (all) argv.push_back("--all-backends");
            else argv.insert(argv.end(), {"--backend", backend});
            if (record && baseline) argv.push_back("--replace");
            cancel = false;
            job = std::async(std::launch::async, [this, argv] {
                std::string output, error;
                Studio::runExportCli(argv, cancel, output, error);
                if (cancel) return Json{{"error", "Capture cancelled."}};
                // Nonzero exit codes also carry a report for failed checks.
                auto doc = Json::parse(output, nullptr, false);
                if (doc.is_object()) return doc;
                if (error.find("ModuleNotFoundError") != std::string::npos)
                    error = "Regression requires Pillow and NumPy in GENESIS_STUDIO_PYTHON.";
                return Json{{"error", "Cannot run the regression tool. " + error}};
            });
        }

        void clear(Engine &engine)
        {
            for (auto &tex : textures)
            {
                if (tex) releasePreview(engine, tex);
                tex = nullptr;
            }
            image_key.clear();
        }

        void showImages(Engine &engine, const Json &row)
        {
            const bool cross = row.contains("parity") && (parity || !row.contains("diff"));
            const char *comparison = cross ? "parity" : "diff";
            const bool has_diff = row.contains(comparison);
            const auto run = field(report, "run");
            const auto key = run + "/" + selected + comparison;
            if (key != image_key)
            {
                clear(engine);
                image_key = key;
                zoom = -1;
                auto load = [&](const std::string &sub, const std::string &file) {
                    GameLibrary::Cover image;
                    image.path = (dir / sub / file).string();
                    std::error_code ec;
                    image.modified = fs::last_write_time(image.path, ec);
                    if (!ec) image.bytes = fs::file_size(image.path, ec);
                    return ec ? nullptr : uploadPreview(engine, image, 1280);
                };
                textures[0] = load(run, selected + ".png");
                if (has_diff)
                {
                    textures[1] = cross ? load(run, "gl.png") : load(field(report, "baseline"), selected + ".png");
                    textures[2] = load(run, selected + "." + comparison + ".png");
                }
            }
            const int count = has_diff ? 3 : 1;
            const float width = ImGui::GetContentRegionAvail().x;
            const float slot = std::max(60.f, (width - (count - 1) * ImGui::GetStyle().ItemSpacing.x) / count);
            int next_zoom = zoom;
            for (int i = 0; i < count; ++i)
            {
                const int at = has_diff && i < 2 ? 1 - i : i;
                if (zoom >= 0 && zoom != at) continue;
                if (zoom < 0 && i) ImGui::SameLine();
                ImGui::BeginGroup();
                ImGui::TextDisabled("%s", at == 1 ? (cross ? "OpenGL reference" : "Baseline") :
                    at == 2 ? "Difference heatmap" : (has_diff ? "Current" : "Capture"));
                if (auto *t = textures[at])
                {
                    float w = zoom >= 0 ? width : has_diff ? slot : std::min(360.f, width);
                    ImGui::Image((ImTextureID)t, {w, w * t->height() / t->width()});
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Click to %s", zoom < 0 ? "enlarge" : "restore");
                    if (ImGui::IsItemClicked()) next_zoom = zoom == at ? -1 : at;
                }
                else ImGui::TextColored(bad, "Missing PNG");
                ImGui::EndGroup();
            }
            zoom = next_zoom;
            if (has_diff)
            {
                const auto &d = row[comparison];
                ImGui::PushStyleColor(ImGuiCol_Text, list(d, "failures").empty() ? good : bad);
                ImGui::TextWrapped("SSIM  %.5f      Mean error  %.3f / 255      Changed  %.3f%%      Max  %.0f / 255",
                    number(d, "ssim"), number(d, "mae"), number(d, "changed_pct"), number(d, "worst"));
                ImGui::PopStyleColor();
            }
        }

        void results(Engine &engine)
        {
            const auto &rows = report["results"];
            const auto &cfg = report["config"];
            auto status = field(report, "status");
            ImGui::TextColored(status == "passed" || status == "recorded" ? good : bad, "%s", status.c_str());
            bool same_line = ImGui::GetContentRegionAvail().x >= 390 || rows.size() == 1;
            for (auto name : {"gl", "vulkan", "metal", "webgpu"})
            {
                if (!rows.contains(name)) continue;
                const auto &r = rows[name];
                if (same_line) ImGui::SameLine();
                same_line = true;
                const bool failed = r.contains("error") || !list(r, "failures").empty();
                if (failed) ImGui::PushStyleColor(ImGuiCol_Text, bad);
                if (ImGui::Selectable(name, name == selected, 0, {68, 20})) { selected = name; parity = false; }
                if (failed) ImGui::PopStyleColor();
            }
            const auto &row = rows[selected];
            if (row.contains("diff") && row.contains("parity"))
            {
                if (ImGui::GetContentRegionAvail().x > 564) ImGui::SameLine();
                ImGui::Checkbox("Compare images to GL", &parity);
            }
            ImGui::PushTextWrapPos(0.f);
            ImGui::TextDisabled("%s   /   %.0f x %.0f   /   %.0f warmup + %.0f frames   /   %s",
                field(cfg, "target").c_str(), number(cfg, "width"), number(cfg, "height"),
                number(cfg, "warmup"), number(cfg, "samples"), field(report, "timestamp").c_str());
            ImGui::PopTextWrapPos();
            if (row.contains("error")) { ImGui::TextWrapped("%s", field(row, "error").c_str()); return; }
            const auto failures = list(row, "failures");
            if (!failures.empty())
            {
                ImGui::PushStyleColor(ImGuiCol_Text, bad);
                ImGui::TextWrapped("Failed checks   %s", failures.c_str());
                ImGui::PopStyleColor();
            }
            if (!row.contains("metrics")) return;
            showImages(engine, row);
            ImGui::PushTextWrapPos(0.f);
            ImGui::TextDisabled("%s   /   %.0f GPU samples   /   %s", field(row, "device").c_str(),
                                number(row, "gpu_samples"), list(row, "gpu_source").c_str());
            ImGui::PopTextWrapPos();
            metricsTable(row);
            if (report.contains("limits") && ImGui::CollapsingHeader("Pass criteria"))
            {
                const auto &l = report["limits"];
                ImGui::TextWrapped("Frame / CPU / GPU median: +%.0f%% and +%.2f ms. Frame / GPU P95: +%.0f%% and +%.2f ms.",
                    number(l, "time_pct"), number(l, "time_ms"), number(l, "tail_pct"), number(l, "tail_ms"));
                ImGui::TextWrapped("Memory: +%.0f%% and +%.1f MiB. Headless FPS, draw calls and triangles are diagnostic.",
                    number(l, "memory_pct"), number(l, "memory_mib"));
                ImGui::TextWrapped("SSIM >= %.4f, mean error <= %.2f / 255, pixels with a channel difference above %.0f <= %.2f%%.",
                    number(l, "min_ssim"), number(l, "mae"), number(l, "pixel_delta"), number(l, "changed_pct"));
            }
        }
    };

    RegressionPanel::RegressionPanel() : state_(std::make_unique<State>()) {}
    RegressionPanel::~RegressionPanel() = default;
    void RegressionPanel::setReportFolder(const std::string &dir)
    {
        if (dir.empty()) return;
        // Resolve only the user-selected root (e.g. macOS /tmp -> /private/tmp).
        // The image reader still rejects symlinks in a report's run folders.
        std::error_code ec;
        state_->external = fs::weakly_canonical(fs::absolute(dir), ec);
        if (ec) state_->external = fs::absolute(dir);
    }
    void RegressionPanel::releaseImages(Engine &engine)
    {
        if (!state_->image_key.empty()) state_->clear(engine);
    }

    void RegressionPanel::shutdown(Engine &engine)
    {
        state_->cancel = true;
        if (state_->job.valid()) state_->job.wait();
        state_->clear(engine);
    }

    void RegressionPanel::draw(Engine &engine, const std::string &scene, const std::string &assets, bool dirty)
    {
        auto &s = *state_;
        if (s.job.valid() && s.job.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        {
            s.clear(engine);
            s.accept(s.job.get());
        }
        ImGui::BeginChild("##regression", {0, 0}, true);
        const bool busy = s.job.valid();
        std::string backend = RHI::backendTypeName(engine.device()->backend());
        std::transform(backend.begin(), backend.end(), backend.begin(), [](unsigned char c) { return std::tolower(c); });
        if (backend == "opengl") backend = "gl";

        if (!s.external.empty())
        {
            ImGui::TextColored(accent, "Saved report");
            ImGui::SameLine();
            if (ImGui::Button("Reload")) s.dir.clear();
            ImGui::SameLine();
            if (ImGui::Button("Back to captures")) s.external.clear();
        }
        const bool viewing = !s.external.empty();
        using Source = State::Source;
        auto target = s.source == Source::Saved && scene.empty() ? Source::Arena : s.source;
        if (!viewing)
        {
            ImGui::BeginDisabled(busy);
            ImGui::SetNextItemWidth(142);
            const char *title = target == Source::Saved ? "Saved scene" :
                                target == Source::Arena ? "Relay Arena" : "PBR Reference";
            if (ImGui::BeginCombo("##source", title))
            {
                if (ImGui::Selectable("Saved scene", target == Source::Saved, scene.empty() ? ImGuiSelectableFlags_Disabled : 0))
                    target = s.source = Source::Saved;
                if (ImGui::Selectable("Relay Arena", target == Source::Arena)) target = s.source = Source::Arena;
                if (ImGui::Selectable("PBR Reference", target == Source::Pbr)) target = s.source = Source::Pbr;
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            ImGui::Checkbox("All 4 backends", &s.all);
            if (ImGui::GetContentRegionAvail().x > 598) ImGui::SameLine();
            ImGui::EndDisabled();
        }
        const bool sample = target != Source::Saved;
        const std::string root = sample ? GENESIS_ASSET_DIR : assets;
        const char *file = target == Source::Pbr ? "pbr_reference.scene.json" : "relay_arena.scene.json";
        const auto source = fs::absolute(sample ? fs::path(root) / "scenes" / file : fs::path(scene)).lexically_normal().string();
        const auto dir = viewing ? s.external : outputDir(source, s.all ? "all" : backend);
        if (s.dir != dir && !busy)
        {
            s.clear(engine);
            s.dir = dir;
            s.accept(loadLatest(dir));
        }

        if (!viewing && busy)
        {
            if (ImGui::Button("Cancel")) s.cancel = true;
            ImGui::SameLine();
            ImGui::TextColored(accent, "Sampling in Player...");
        }
        else if (!viewing)
        {
            if (ImGui::Button(s.baseline ? "Replace baseline..." : "Record baseline"))
            {
                if (s.baseline) ImGui::OpenPopup("Replace reference?");
                else s.launch(source, root, backend, true);
            }
            if (ImGui::BeginPopupModal("Replace reference?", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
            {
                ImGui::TextUnformatted("Record a new reference for this scene and backend selection?");
                ImGui::TextDisabled("Previous run folders are kept. Failed captures cannot replace it.");
                if (ImGui::Button("Replace")) { s.launch(source, root, backend, true); ImGui::CloseCurrentPopup(); }
                ImGui::SameLine();
                if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }
            ImGui::SameLine();
            ImGui::BeginDisabled(!s.baseline);
            if (ImGui::Button("Compare")) s.launch(source, root, backend, false);
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button("Reload")) { s.clear(engine); s.accept(loadLatest(dir)); }
            ImGui::SameLine();
            if (ImGui::Button("?")) ImGui::OpenPopup("Regression help");
            if (ImGui::BeginPopup("Regression help"))
            {
                ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 390);
                const bool zh = ImGui::GetFont()->FindGlyphNoFallback(0x753B) != nullptr;
                ImGui::TextUnformatted(zh ? "先保存场景，用 Record baseline 记录参考画面和性能。修改后保存，再点 Compare。"
                                          : "Save a scene, record a baseline, save your edits and compare.");
                ImGui::TextUnformatted(zh ? "独立 Player 以固定步长运行。P50 是中位数，P95 反映慢帧。显卡计时不可用时显示 N/A。"
                                          : "A separate fixed-step Player measures typical (P50) and slow (P95) frames. Missing GPU timing is N/A.");
                ImGui::TextUnformatted(zh ? "差异图越亮，颜色变化越大。全黑表示画面一致。点击图片可放大。四后端模式可切换到与 OpenGL 比较。"
                                          : "A black heatmap means identical pixels. Click an image to enlarge. All 4 backends also checks against OpenGL.");
                ImGui::PopTextWrapPos();
                ImGui::EndPopup();
            }
            if (dirty && !sample) ImGui::TextColored(bad, "Unsaved edits are excluded. Save first to include them.");
        }
        if (busy)
        {
            ImGui::TextWrapped("%s", s.dir.string().c_str());
            ImGui::EndChild();
            return;
        }
        ImGui::Separator();
        if (!s.message.empty()) ImGui::TextWrapped("%s", s.message.c_str());
        else if (!s.report.is_null()) s.results(engine);
        else
        {
            ImGui::Spacing();
            ImGui::TextColored(accent, "Performance & image regression");
            ImGui::TextWrapped("%s   /   %s", fs::path(source).filename().string().c_str(), s.all ? "all backends" : backend.c_str());
            if (ImGui::GetFont()->FindGlyphNoFallback(0x753B))
            {
                ImGui::TextWrapped("1. 点 Record baseline 保存参考画面和性能数据。独立 Player 会读取已保存的场景。");
                ImGui::TextWrapped("2. 修改场景后保存，再点 Compare 查看性能变化和画面差异。");
            }
            else
            {
                ImGui::TextWrapped("1. Record a reference in a separate Player. Only the saved scene is measured.");
                ImGui::TextWrapped("2. Save your changes, then Compare to check CPU, GPU, memory and pixels.");
            }
            ImGui::TextDisabled("960 x 540   /   30 warmup + 90 measured frames   /   60 Hz simulation");
            if (scene.empty() && s.source == Source::Saved)
                ImGui::TextWrapped("No saved scene selected. Using the built-in Relay Arena sample.");
        }
        ImGui::Spacing();
        if (!s.report.is_null())
        {
            if (ImGui::SmallButton("Copy report path")) ImGui::SetClipboardText((s.dir / "latest.json").string().c_str());
            ImGui::SameLine();
            ImGui::TextDisabled("%s", s.dir.filename().string().c_str());
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", s.dir.string().c_str());
        }
        ImGui::EndChild();
    }
}
