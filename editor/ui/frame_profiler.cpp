#include "editor/ui/editor_app.hpp"
#include "editor/ui/editor_theme.hpp"
#include <algorithm>

namespace Genesis::Editor
{
    namespace
    {
        constexpr ImU32 normal = IM_COL32(92, 182, 244, 255);
        constexpr ImU32 slow = IM_COL32(255, 163, 87, 255);
        constexpr ImU32 selected = IM_COL32(96, 234, 184, 255);

        void framePlot(FrameHistory &history)
        {
            const auto &frames = history.recent;
            auto *list = ImGui::GetWindowDrawList();
            auto origin = ImGui::GetCursorScreenPos();
            const float width = std::max(1.f, ImGui::GetContentRegionAvail().x);
            const float height = 62.f;
            ImGui::InvisibleButton("##frame_plot", {width, height});
            list->AddRectFilled(origin, {origin.x + width, origin.y + height}, IM_COL32(19, 23, 30, 255), 4);
            if (frames.empty()) return;
            const float step = width / frames.size();
            // Clip outliers so startup does not flatten the steady-state signal.
            const float scale = height / (history.threshold * 1.6f);
            const float baseline = origin.y + height;
            for (size_t i = 0; i < frames.size(); ++i)
            {
                auto &f = frames[i];
                float x = origin.x + i * step;
                float y = baseline - std::clamp(float(f->wall_ms) * scale, 1.f, height);
                list->AddRectFilled({x, y}, {x + std::max(1.f, step - 1), baseline},
                    history.pinned == f ? selected : f->slow() ? slow : normal);
            }
            const float line = baseline - history.threshold * scale;
            list->AddLine({origin.x, line}, {origin.x + width, line}, IM_COL32(255, 204, 137, 170));
            if (!ImGui::IsItemHovered()) return;
            int i = std::clamp(int((ImGui::GetIO().MousePos.x - origin.x) / step), 0, int(frames.size() - 1));
            const auto &f = frames[i];
            ImGui::SetTooltip("#%llu   %s   %.2f ms   Click to pin", (unsigned long long)f->index,
                              f->workspace.c_str(), f->wall_ms);
            if (ImGui::IsItemClicked()) history.pinned = f;
        }

        void metricTable(const FrameSample &f, int first, int end, const char *name)
        {
            if (!ImGui::BeginTable(name, 3, ImGuiTableFlags_RowBg)) return;
            ImGui::TableSetupColumn("Stage");
            ImGui::TableSetupColumn("Calls", ImGuiTableColumnFlags_WidthFixed, 46.f);
            ImGui::TableSetupColumn("CPU ms", ImGuiTableColumnFlags_WidthFixed, 74.f);
            ImGui::TableHeadersRow();
            for (int i = first; i < end; ++i)
            {
                const auto &c = f.counters[i];
                ImGui::TableNextColumn(); ImGui::TextUnformatted(Profile::labels[i]);
                ImGui::TableNextColumn(); ImGui::Text("%u", c.calls);
                ImGui::TableNextColumn(); ImGui::Text("%.3f", c.ms);
            }
            ImGui::EndTable();
        }
    }

    void EditorApp::drawFrameProfiler()
    {
        auto &h = history_;
        ImGui::BeginChild("##profiler", ImVec2(0, 0), true);
        ImGui::Checkbox("Record", &h.enabled);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(84);
        ImGui::DragFloat("Slow ms", &h.threshold, 0.2f, 0.1f, 10000.f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SameLine();
        if (ImGui::Button("Live")) h.pinned.reset();
        ImGui::SameLine();
        if (ImGui::Button("Worst") && h.worst) h.pinned = h.worst;
        ImGui::SameLine();
        if (h.last_3d_slow)
        {
            if (ImGui::Button("3D spike")) h.pinned = h.last_3d_slow;
            ImGui::SameLine();
        }
        if (ImGui::Button("Clear")) h.clear();

        ImGui::TextDisabled("Tracy %s   |   %zu / %zu frames   |   %zu slow   |   Click a bar to pin",
                            Profile::tracyStatus(), h.recent.size(), h.capacity, h.slow.size());
        framePlot(h);
        auto current = h.selected();
        // Follow the most recent completed submission, without blocking or
        // borrowing GPU data from another frame.
        if (current && !h.pinned && current->gpu && !current->result())
            for (auto it = h.recent.rbegin(); it != h.recent.rend(); ++it)
            {
                if ((*it)->workspace != current->workspace) break;
                if ((*it)->result()) { current = *it; break; }
            }
        if (!current)
        {
            ImGui::TextDisabled("No frames recorded. Enable Record and visit the 3D viewport.");
            ImGui::EndChild();
            return;
        }
        ImGui::SetNextItemWidth(174);
        if (ImGui::BeginCombo("##slow_frames", "Slow captures"))
        {
            if (h.slow.empty()) ImGui::TextDisabled("No slow frames");
            for (auto it = h.slow.rbegin(); it != h.slow.rend(); ++it)
            {
                char label[128];
                std::snprintf(label, sizeof(label), "#%llu  %s  %.2f ms", (unsigned long long)(*it)->index,
                              (*it)->workspace.c_str(), (*it)->wall_ms);
                if (ImGui::Selectable(label, *it == h.pinned)) h.pinned = *it;
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        if (ImGui::Button("Pin frame")) h.pinned = current;
        ImGui::SameLine();
        if (ImGui::Button("Copy JSON"))
        {
            auto doc = current->json();
            doc["backend"] = RHI::backendTypeName(engine_.device()->backend());
            ImGui::SetClipboardText(doc.dump(2).c_str());
        }
        const auto &f = *current;
        const auto *gpu = f.result();
        ImGui::TextColored(Theme::vec4(f.slow() ? slow : selected), "%s  #%llu   %s   %.2f ms",
            h.pinned ? "Pinned" : "Live", (unsigned long long)f.index, f.workspace.c_str(), f.wall_ms);
        ImGui::SameLine();
        if (gpu && gpu->ms >= 0) ImGui::Text("GPU %.2f ms", gpu->ms);
        else ImGui::TextDisabled("GPU %s", !f.gpu ? "unavailable" : !gpu ? "pending" : "invalid");
        ImGui::TextDisabled("%s  |  %s", RHI::backendTypeName(engine_.device()->backend()), f.gpu_note);
        ImGui::TextWrapped("Path   %s  >  %s     |     %u draws     |     Sim step %.2f ms",
            f.render.requested_pipeline, f.render.effective_pipeline, f.render.draw_calls, f.simulation_ms);
        if (f.render.overdraw.raw_fill_ratio > 0.001f || f.render.overdraw.transparent_draws > 0u)
            ImGui::TextWrapped("Transparent   Fill %.2fx -> %.2fx   Peak %u   Hot(>4x) %.1f%%   Draws %u   DepthSplits %u   HalfRes %s",
                f.render.overdraw.raw_fill_ratio, f.render.overdraw.effective_fill_ratio,
                f.render.overdraw.max_layers, f.render.overdraw.hot_tiles_pct,
                f.render.overdraw.transparent_draws, f.render.overdraw.depth_pass_splits,
                f.render.overdraw.half_res_active ? "ON" : "OFF");
        if (!f.render.pipeline_fallback.empty()) ImGui::TextWrapped("Fallback   %s", f.render.pipeline_fallback.c_str());
        if (!f.source_error.empty()) ImGui::TextWrapped("Source   %s", f.source_error.c_str());
        auto stage = f.largest(Profile::Input, Profile::Editor);
        auto wait = f.largest(Profile::Fence, Profile::Readback);
        ImGui::TextWrapped("Largest stage   %s %.2f ms     |     Longest wait site   %s %.2f ms",
            Profile::labels[stage], f.counters[stage].ms, f.waitSite(), f.counters[wait].ms);
        const auto &preview = f.counters[Profile::Preview];
        ImGui::TextWrapped("Upload %.1f KiB    |    Preview %u copies, %.1f kpx    |    Readbacks %u",
            f.counters[Profile::Upload].units / 1024., preview.calls, preview.units / 1000., f.counters[Profile::Readback].calls);
        if (!f.import_path.empty()) ImGui::TextWrapped("Last import   %s", f.import_path.c_str());
        for (auto &r : f.routes)
            ImGui::TextWrapped("Node %u   %s   %s / %s   %s", r.node, r.feature.label, RHI::supportName(r.feature.support),
                               r.feature.path, r.reason());

        if (ImGui::CollapsingHeader("Pass timings", ImGuiTreeNodeFlags_DefaultOpen))
        {
            ImGui::TextDisabled("GPU intervals can overlap. Dashes indicate missing samples.");
            if (f.dropped) ImGui::Text("Pass limit reached, omitted %u", f.dropped);
            if (ImGui::BeginTable("##passes", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable))
            {
                ImGui::TableSetupColumn("Pass");
                ImGui::TableSetupColumn("Node", ImGuiTableColumnFlags_WidthFixed, 52);
                ImGui::TableSetupColumn("CPU ms", ImGuiTableColumnFlags_WidthFixed, 78);
                ImGui::TableSetupColumn("GPU ms", ImGuiTableColumnFlags_WidthFixed, 78);
                ImGui::TableSetupColumn("Longest wait", ImGuiTableColumnFlags_WidthFixed, 168);
                ImGui::TableHeadersRow();
                for (size_t i = 0; i < f.passes.size(); ++i)
                {
                    const auto &p = f.passes[i];
                    ImGui::TableNextColumn(); ImGui::Text("%zu  %s", i, p.name.c_str());
                    ImGui::TableNextColumn(); if (p.node) ImGui::Text("%u", p.node);
                    ImGui::TableNextColumn(); ImGui::Text("%.3f", p.ms);
                    ImGui::TableNextColumn();
                    if (gpu && gpu->passes[i] >= 0) ImGui::Text("%.3f", gpu->passes[i]);
                    else ImGui::TextDisabled("-");
                    ImGui::TableNextColumn();
                    if (p.longest_wait != Profile::Count)
                        ImGui::Text("%s %.3f ms", Profile::labels[p.longest_wait], p.wait_ms);
                }
                ImGui::EndTable();
            }
        }
        if (ImGui::CollapsingHeader("CPU stages", ImGuiTreeNodeFlags_DefaultOpen))
            metricTable(f, Profile::Input, Profile::Fence, "##stages");
        if (ImGui::CollapsingHeader("Wait and resource details (included in stages)", ImGuiTreeNodeFlags_DefaultOpen))
            metricTable(f, Profile::Fence, Profile::Count, "##details");
        ImGui::EndChild();
    }
}
