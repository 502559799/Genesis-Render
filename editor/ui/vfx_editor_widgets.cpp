#include "editor/ui/vfx_editor_widgets.hpp"
#include "editor/ui/editor_theme.hpp"

#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace Genesis::Editor
{
    namespace
    {
        Math::Color evalGrad(const std::vector<ECS::ParticleGradientStop> &stops, float t)
        {
            if (stops.empty()) return Math::Color::white();
            t = Math::saturate(t);
            if (t <= stops.front().time) return stops.front().color;
            for (size_t i = 1; i < stops.size(); ++i)
            {
                if (t > stops[i].time) continue;
                const auto &a = stops[i - 1];
                const auto &b = stops[i];
                const float f = Math::saturate((t - a.time) / std::max(1e-6f, b.time - a.time));
                return Math::Color(Math::lerpf(a.color.r, b.color.r, f), Math::lerpf(a.color.g, b.color.g, f),
                                   Math::lerpf(a.color.b, b.color.b, f), Math::lerpf(a.color.a, b.color.a, f));
            }
            return stops.back().color;
        }

        float evalCurveLocal(const std::vector<ECS::ParticleSizeStop> &stops, float t)
        {
            if (stops.empty()) return 1.0f;
            t = Math::saturate(t);
            if (t <= stops.front().time) return stops.front().size;
            for (size_t i = 1; i < stops.size(); ++i)
            {
                if (t > stops[i].time) continue;
                const auto &a = stops[i - 1];
                const auto &b = stops[i];
                return Math::lerpf(a.size, b.size, Math::saturate((t - a.time) / std::max(1e-6f, b.time - a.time)));
            }
            return stops.back().size;
        }

        void sortGradientKeepingSelection(std::vector<ECS::ParticleGradientStop> &stops, int &selected)
        {
            if (stops.size() < 2) return;
            const float sel_t = (selected >= 0 && selected < (int)stops.size()) ? stops[(size_t)selected].time : -1.0f;
            const Math::Color sel_c = (selected >= 0 && selected < (int)stops.size()) ? stops[(size_t)selected].color : Math::Color::white();
            std::stable_sort(stops.begin(), stops.end(),
                             [](const auto &a, const auto &b) { return a.time < b.time; });
            if (sel_t >= 0.0f)
            {
                for (size_t i = 0; i < stops.size(); ++i)
                {
                    if (std::fabs(stops[i].time - sel_t) < 1e-6f &&
                        std::fabs(stops[i].color.r - sel_c.r) < 1e-6f &&
                        std::fabs(stops[i].color.g - sel_c.g) < 1e-6f &&
                        std::fabs(stops[i].color.b - sel_c.b) < 1e-6f &&
                        std::fabs(stops[i].color.a - sel_c.a) < 1e-6f)
                    {
                        selected = (int)i;
                        break;
                    }
                }
            }
        }

        void sortCurveKeepingSelection(std::vector<ECS::ParticleSizeStop> &stops, int &selected)
        {
            if (stops.size() < 2) return;
            const float sel_t = (selected >= 0 && selected < (int)stops.size()) ? stops[(size_t)selected].time : -1.0f;
            const float sel_v = (selected >= 0 && selected < (int)stops.size()) ? stops[(size_t)selected].size : 0.0f;
            std::stable_sort(stops.begin(), stops.end(),
                             [](const auto &a, const auto &b) { return a.time < b.time; });
            if (sel_t >= 0.0f)
            {
                for (size_t i = 0; i < stops.size(); ++i)
                {
                    if (std::fabs(stops[i].time - sel_t) < 1e-6f && std::fabs(stops[i].size - sel_v) < 1e-6f)
                    {
                        selected = (int)i;
                        break;
                    }
                }
            }
        }
    } // namespace

    VfxWidgetEditResult drawVfxColorGradientEditor(const char *id,
                                                   std::vector<ECS::ParticleGradientStop> &stops,
                                                   int &selected_index)
    {
        VfxWidgetEditResult res;
        ImGui::PushID(id);

        const ImVec2 g0 = ImGui::GetCursorScreenPos();
        const float gw = std::max(100.0f, ImGui::GetContentRegionAvail().x);
        const float bar_h = 20.0f;
        const float handle_h = 12.0f;
        ImDrawList *dl = ImGui::GetWindowDrawList();

        // Checkerboard background to make alpha fade clearly visible.
        const float cell = 6.0f;
        for (float y = 0.0f; y < bar_h; y += cell)
        {
            for (float x = 0.0f; x < gw; x += cell)
            {
                const bool dark = (((int)(x / cell) + (int)(y / cell)) & 1) == 0;
                dl->AddRectFilled(
                    ImVec2(g0.x + x, g0.y + y),
                    ImVec2(g0.x + std::min(gw, x + cell), g0.y + std::min(bar_h, y + cell)),
                    dark ? IM_COL32(46, 50, 58, 255) : IM_COL32(78, 84, 96, 255));
            }
        }

        const int segs = 36;
        for (int i = 0; i < segs; ++i)
        {
            const float t0 = (float)i / (float)segs;
            const float t1 = (float)(i + 1) / (float)segs;
            const Math::Color c0 = evalGrad(stops, t0);
            const Math::Color c1 = evalGrad(stops, t1);
            const ImU32 u0 = ImGui::ColorConvertFloat4ToU32(ImVec4(c0.r, c0.g, c0.b, c0.a));
            const ImU32 u1 = ImGui::ColorConvertFloat4ToU32(ImVec4(c1.r, c1.g, c1.b, c1.a));
            dl->AddRectFilledMultiColor(
                ImVec2(g0.x + gw * t0, g0.y),
                ImVec2(g0.x + gw * t1, g0.y + bar_h),
                u0, u1, u1, u0);
        }
        dl->AddRect(g0, ImVec2(g0.x + gw, g0.y + bar_h), Theme::kBorder);

        // Interactive hit surface covering gradient bar + handle track.
        ImGui::InvisibleButton("##grad_canvas", ImVec2(gw, bar_h + handle_h));
        const bool hovered = ImGui::IsItemHovered();
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        const float mouse_t = Math::saturate((mouse.x - g0.x) / gw);

        static int dragging_stop = -1;
        static ImGuiID dragging_widget = 0;
        const ImGuiID my_id = ImGui::GetID("##grad_canvas");

        if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            int hit = -1;
            float best_px = 10.0f;
            for (size_t i = 0; i < stops.size(); ++i)
            {
                const float hx = g0.x + stops[i].time * gw;
                const float dist = std::fabs(mouse.x - hx);
                if (dist < best_px) { best_px = dist; hit = (int)i; }
            }
            if (hit >= 0)
            {
                selected_index = hit;
                dragging_stop = hit;
                dragging_widget = my_id;
                res.started = true;
            }
            else if (mouse.y <= g0.y + bar_h + 2.0f)
            {
                res.started = true;
                stops.push_back({mouse_t, evalGrad(stops, mouse_t)});
                selected_index = (int)stops.size() - 1;
                sortGradientKeepingSelection(stops, selected_index);
                res.changed = true;
                res.finished = true;
            }
        }
        if (dragging_widget == my_id && dragging_stop >= 0)
        {
            if (ImGui::IsMouseDown(ImGuiMouseButton_Left))
            {
                if (selected_index >= 0 && selected_index < (int)stops.size())
                {
                    if (std::fabs(stops[(size_t)selected_index].time - mouse_t) > 1e-4f)
                    {
                        stops[(size_t)selected_index].time = mouse_t;
                        sortGradientKeepingSelection(stops, selected_index);
                        res.changed = true;
                    }
                }
            }
            else
            {
                dragging_stop = -1;
                dragging_widget = 0;
                res.finished = true;
            }
        }

        if (selected_index >= (int)stops.size()) selected_index = (int)stops.size() - 1;
        if (selected_index < 0 && !stops.empty()) selected_index = 0;

        // Draw triangular handles below the bar.
        for (size_t i = 0; i < stops.size(); ++i)
        {
            const float hx = g0.x + stops[i].time * gw;
            const float hy = g0.y + bar_h + 1.0f;
            const bool sel = ((int)i == selected_index);
            const ImU32 fill = ImGui::ColorConvertFloat4ToU32(
                ImVec4(stops[i].color.r, stops[i].color.g, stops[i].color.b, 1.0f));
            const ImU32 rim = sel ? Theme::kAccentBright : IM_COL32(210, 215, 224, 210);
            dl->AddTriangleFilled(ImVec2(hx, hy), ImVec2(hx - 5.5f, hy + 10.0f), ImVec2(hx + 5.5f, hy + 10.0f), fill);
            dl->AddTriangle(ImVec2(hx, hy), ImVec2(hx - 5.5f, hy + 10.0f), ImVec2(hx + 5.5f, hy + 10.0f), rim, sel ? 1.8f : 1.0f);
        }

        // Quick gradient presets.
        struct GradPreset { const char *name; std::vector<ECS::ParticleGradientStop> stops; };
        static const GradPreset kPresets[] = {
            {"Fire", {{0.0f, {1.0f, 0.96f, 0.65f, 1.0f}}, {0.38f, {1.0f, 0.42f, 0.06f, 0.9f}}, {1.0f, {0.25f, 0.02f, 0.01f, 0.0f}}}},
            {"Arcane", {{0.0f, {0.42f, 0.95f, 1.0f, 1.0f}}, {0.5f, {0.55f, 0.30f, 1.0f, 0.85f}}, {1.0f, {1.0f, 0.18f, 0.72f, 0.0f}}}},
            {"Smoke", {{0.0f, {0.42f, 0.44f, 0.48f, 0.0f}}, {0.25f, {0.45f, 0.47f, 0.52f, 0.5f}}, {1.0f, {0.2f, 0.22f, 0.25f, 0.0f}}}},
            {"Gold", {{0.0f, {1.0f, 0.98f, 0.82f, 1.0f}}, {0.55f, {1.0f, 0.75f, 0.20f, 0.85f}}, {1.0f, {0.65f, 0.32f, 0.05f, 0.0f}}}},
        };
        for (int i = 0; i < 4; ++i)
        {
            if (i > 0) ImGui::SameLine();
            if (ImGui::SmallButton(kPresets[i].name))
            {
                res.started = true;
                stops = kPresets[i].stops;
                selected_index = 0;
                res.changed = true;
                res.finished = true;
            }
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("+ Stop"))
        {
            res.started = true;
            stops.push_back({0.5f, evalGrad(stops, 0.5f)});
            selected_index = (int)stops.size() - 1;
            sortGradientKeepingSelection(stops, selected_index);
            res.changed = true;
            res.finished = true;
        }

        if (selected_index >= 0 && selected_index < (int)stops.size())
        {
            auto &st = stops[(size_t)selected_index];
            ImGui::SetNextItemWidth(72.0f);
            if (ImGui::SliderFloat("##sel_gt", &st.time, 0.0f, 1.0f, "t=%.2f"))
            {
                sortGradientKeepingSelection(stops, selected_index);
                res.changed = true;
            }
            if (ImGui::IsItemActivated()) res.started = true;
            if (ImGui::IsItemDeactivatedAfterEdit()) res.finished = true;
            ImGui::SameLine();
            ImGui::SetNextItemWidth(std::max(90.0f, ImGui::GetContentRegionAvail().x - 30.0f));
            if (ImGui::ColorEdit4("##sel_gc", &stops[(size_t)selected_index].color.r))
                res.changed = true;
            if (ImGui::IsItemActivated()) res.started = true;
            if (ImGui::IsItemDeactivatedAfterEdit()) res.finished = true;
            ImGui::SameLine();
            if (stops.size() > 1 && ImGui::SmallButton("X##del_g"))
            {
                res.started = true;
                stops.erase(stops.begin() + selected_index);
                selected_index = std::min(selected_index, (int)stops.size() - 1);
                res.changed = true;
                res.finished = true;
            }
        }

        ImGui::PopID();
        return res;
    }

    VfxWidgetEditResult drawVfxCurveEditor(const char *id,
                                           const char *label,
                                           std::vector<ECS::ParticleSizeStop> &stops,
                                           float min_val,
                                           float max_val,
                                           int &selected_index)
    {
        VfxWidgetEditResult res;
        ImGui::PushID(id);
        if (label && *label) ImGui::TextDisabled("%s", label);

        const ImVec2 c0 = ImGui::GetCursorScreenPos();
        const float cw = std::max(100.0f, ImGui::GetContentRegionAvail().x);
        const float ch = 68.0f;
        const float span = std::max(1e-4f, max_val - min_val);
        ImDrawList *dl = ImGui::GetWindowDrawList();

        dl->AddRectFilled(c0, ImVec2(c0.x + cw, c0.y + ch), Theme::kBgDarkest, 3.0f);
        for (int g = 1; g <= 3; ++g)
        {
            const float fx = c0.x + cw * (0.25f * (float)g);
            const float fy = c0.y + ch * (0.25f * (float)g);
            dl->AddLine(ImVec2(fx, c0.y), ImVec2(fx, c0.y + ch), IM_COL32(255, 255, 255, 16));
            dl->AddLine(ImVec2(c0.x, fy), ImVec2(c0.x + cw, fy), IM_COL32(255, 255, 255, 16));
        }

        auto toScreen = [&](float t, float v) -> ImVec2 {
            const float ny = Math::saturate((v - min_val) / span);
            return ImVec2(c0.x + Math::saturate(t) * cw, c0.y + ch - ny * ch);
        };

        ImVec2 prev = toScreen(0.0f, evalCurveLocal(stops, 0.0f));
        for (int i = 1; i <= 36; ++i)
        {
            const float t = (float)i / 36.0f;
            const ImVec2 cur = toScreen(t, evalCurveLocal(stops, t));
            dl->AddLine(prev, cur, Theme::kAccentBright, 2.0f);
            prev = cur;
        }
        dl->AddRect(c0, ImVec2(c0.x + cw, c0.y + ch), Theme::kBorder, 3.0f);

        char max_lbl[16];
        std::snprintf(max_lbl, sizeof(max_lbl), "%.1f", max_val);
        dl->AddText(ImVec2(c0.x + 3.0f, c0.y + 2.0f), Theme::kTextDisabled, max_lbl);

        ImGui::InvisibleButton("##curve_canvas", ImVec2(cw, ch));
        const bool hovered = ImGui::IsItemHovered();
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        const float mouse_t = Math::saturate((mouse.x - c0.x) / cw);
        const float mouse_v = min_val + Math::saturate((c0.y + ch - mouse.y) / ch) * span;

        static int dragging_key = -1;
        static ImGuiID dragging_curve = 0;
        const ImGuiID my_id = ImGui::GetID("##curve_canvas");

        auto findHit = [&]() -> int {
            int hit = -1;
            float best = 11.0f;
            for (size_t i = 0; i < stops.size(); ++i)
            {
                const ImVec2 pt = toScreen(stops[i].time, stops[i].size);
                const float d = std::hypot(mouse.x - pt.x, mouse.y - pt.y);
                if (d < best) { best = d; hit = (int)i; }
            }
            return hit;
        };

        if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
        {
            res.started = true;
            stops.push_back({mouse_t, mouse_v});
            selected_index = (int)stops.size() - 1;
            sortCurveKeepingSelection(stops, selected_index);
            res.changed = true;
            res.finished = true;
        }
        else if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            const int hit = findHit();
            if (hit >= 0)
            {
                selected_index = hit;
                dragging_key = hit;
                dragging_curve = my_id;
                res.started = true;
            }
        }
        else if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right) && stops.size() > 1)
        {
            const int hit = findHit();
            if (hit >= 0)
            {
                res.started = true;
                stops.erase(stops.begin() + hit);
                selected_index = std::min(selected_index, (int)stops.size() - 1);
                res.changed = true;
                res.finished = true;
            }
        }

        if (dragging_curve == my_id && dragging_key >= 0)
        {
            if (ImGui::IsMouseDown(ImGuiMouseButton_Left))
            {
                if (selected_index >= 0 && selected_index < (int)stops.size())
                {
                    auto &k = stops[(size_t)selected_index];
                    if (std::fabs(k.time - mouse_t) > 1e-4f || std::fabs(k.size - mouse_v) > 1e-4f)
                    {
                        k.time = mouse_t;
                        k.size = mouse_v;
                        sortCurveKeepingSelection(stops, selected_index);
                        res.changed = true;
                    }
                }
            }
            else
            {
                dragging_key = -1;
                dragging_curve = 0;
                res.finished = true;
            }
        }

        if (selected_index >= (int)stops.size()) selected_index = (int)stops.size() - 1;
        if (selected_index < 0 && !stops.empty()) selected_index = 0;

        for (size_t i = 0; i < stops.size(); ++i)
        {
            const ImVec2 pt = toScreen(stops[i].time, stops[i].size);
            const bool sel = ((int)i == selected_index);
            dl->AddCircleFilled(pt, sel ? 5.0f : 3.8f, sel ? Theme::kNodeVfx : Theme::kAccentBright);
            dl->AddCircle(pt, sel ? 5.5f : 4.2f, IM_COL32(245, 248, 255, 230), 0, 1.3f);
        }

        // Curve presets.
        struct CurvePreset { const char *name; std::vector<ECS::ParticleSizeStop> stops; };
        static const CurvePreset kPresets[] = {
            {"Flat", {{0.0f, 1.0f}, {1.0f, 1.0f}}},
            {"Fade", {{0.0f, 1.0f}, {1.0f, 0.05f}}},
            {"Bell", {{0.0f, 0.25f}, {0.38f, 1.0f}, {1.0f, 0.05f}}},
            {"Grow", {{0.0f, 0.3f}, {0.5f, 1.1f}, {1.0f, 1.85f}}},
        };
        for (int i = 0; i < 4; ++i)
        {
            if (i > 0) ImGui::SameLine();
            if (ImGui::SmallButton(kPresets[i].name))
            {
                res.started = true;
                stops = kPresets[i].stops;
                selected_index = 0;
                res.changed = true;
                res.finished = true;
            }
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("+ Key"))
        {
            res.started = true;
            stops.push_back({0.5f, evalCurveLocal(stops, 0.5f)});
            selected_index = (int)stops.size() - 1;
            sortCurveKeepingSelection(stops, selected_index);
            res.changed = true;
            res.finished = true;
        }

        if (selected_index >= 0 && selected_index < (int)stops.size())
        {
            auto &k = stops[(size_t)selected_index];
            ImGui::SetNextItemWidth(76.0f);
            if (ImGui::SliderFloat("##kt", &k.time, 0.0f, 1.0f, "t=%.2f"))
            {
                sortCurveKeepingSelection(stops, selected_index);
                res.changed = true;
            }
            if (ImGui::IsItemActivated()) res.started = true;
            if (ImGui::IsItemDeactivatedAfterEdit()) res.finished = true;
            ImGui::SameLine();
            ImGui::SetNextItemWidth(92.0f);
            if (ImGui::DragFloat("##kv", &stops[(size_t)selected_index].size, 0.02f, min_val, max_val, "v=%.2f"))
                res.changed = true;
            if (ImGui::IsItemActivated()) res.started = true;
            if (ImGui::IsItemDeactivatedAfterEdit()) res.finished = true;
            ImGui::SameLine();
            if (stops.size() > 1 && ImGui::SmallButton("X##del_k"))
            {
                res.started = true;
                stops.erase(stops.begin() + selected_index);
                selected_index = std::min(selected_index, (int)stops.size() - 1);
                res.changed = true;
                res.finished = true;
            }
        }

        ImGui::PopID();
        return res;
    }

    bool drawVfxBuiltinTextureBar(const char *id, std::string &texture_path)
    {
        bool changed = false;
        ImGui::PushID(id);
        struct TexBtn { const char *label; const char *uri; };
        static const TexBtn kTex[] = {
            {"Soft", "builtin:soft"},
            {"Spark", "builtin:spark"},
            {"Ring", "builtin:ring"},
            {"Smoke", "builtin:smoke"},
            {"Star", "builtin:star"},
        };
        for (int i = 0; i < 5; ++i)
        {
            if (i > 0) ImGui::SameLine();
            const bool active = (texture_path == kTex[i].uri);
            if (active) ImGui::PushStyleColor(ImGuiCol_Button, Theme::kAccent);
            if (ImGui::SmallButton(kTex[i].label))
            {
                texture_path = kTex[i].uri;
                changed = true;
            }
            if (active) ImGui::PopStyleColor();
        }
        ImGui::PopID();
        return changed;
    }
} // namespace Genesis::Editor
