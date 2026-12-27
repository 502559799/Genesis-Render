#include "editor/ui/pipeline_canvas.hpp"
#include "editor/ui/editor_theme.hpp"
#include "renderer/render_system.hpp"

namespace Genesis::Editor
{
    using namespace Render;
    using GraphCanvas::Port;

    Port PipelineCanvas::draw(PipelineGraph &pg, ImVec2 size, const std::vector<PassPreview> &previews,
                              bool thumbnails, std::string &error)
    {
        constexpr float width = 175.f;
        const auto origin = ImGui::GetCursorScreenPos();
        const ImVec2 end(origin.x + size.x, origin.y + size.y);
        ImGui::InvisibleButton("##pg_canvas", size, ImGuiButtonFlags_MouseButtonLeft |
            ImGuiButtonFlags_MouseButtonMiddle | ImGuiButtonFlags_MouseButtonRight);
        const bool hovered = ImGui::IsItemHovered();
        const auto &io = ImGui::GetIO();
        const auto mouse = io.MousePos;
        if (last_frame_ != ImGui::GetFrameCount() - 1 || (wire_ && !pg.findNode(wire_.node)))
        {
            wire_ = {};
            dragging_ = 0;
            panning_ = false;
        }
        last_frame_ = ImGui::GetFrameCount();
        auto thumbnail = [&](const GraphNode &n) -> const PassPreview * {
            if (thumbnails && n.live)
                for (auto it = previews.rbegin(); it != previews.rend(); ++it)
                    if (it->node == n.id && !it->depth && it->thumbnail) return &*it;
            return nullptr;
        };
        auto height = [&](const GraphNode &n) {
            const auto &spec = pg.nodeSpec(n.kind);
            return 42.f + 20.f * std::max({size_t(1), spec.inputs.size(), spec.outputs.size()}) + (thumbnail(n) ? 62.f : 0.f);
        };
        if (fit && !pg.nodes().empty())
        {
            auto lo = pg.nodes().front().pos, hi = lo;
            for (const auto &n : pg.nodes())
            {
                lo.x = std::min(lo.x, n.pos.x);
                lo.y = std::min(lo.y, n.pos.y);
                hi.x = std::max(hi.x, n.pos.x + width);
                hi.y = std::max(hi.y, n.pos.y + height(n));
            }
            zoom = std::clamp(std::min((size.x - 36) / (hi.x - lo.x), (size.y - 16) / (hi.y - lo.y)), .35f, 1.2f);
            pan = {.5f * (size.x - (lo.x + hi.x) * zoom), .5f * (size.y - (lo.y + hi.y) * zoom)};
        }
        // Docking resolves after the first frame, and thumbnails arrive one
        // frame later. Stay fitted until the user takes control of the canvas.
        if (hovered && (io.MouseWheel || ImGui::IsMouseClicked(0) || ImGui::IsMouseClicked(1) || ImGui::IsMouseClicked(2)))
            fit = false;
        if (hovered && !dragging_ && !wire_ && !panning_) GraphCanvas::zoomAtCursor(origin, zoom, pan.x, pan.y);
        if (ImGui::IsItemActive() && ((panning_ && ImGui::IsMouseDragging(0)) || ImGui::IsMouseDragging(2) ||
                                      (ImGui::IsMouseDragging(1) && !wire_)))
        {
            pan.x += io.MouseDelta.x;
            pan.y += io.MouseDelta.y;
        }
        if (dragging_ && ImGui::IsItemActive() && ImGui::IsMouseDragging(0))
            if (auto *n = pg.findNode(dragging_))
            {
                n->pos.x += io.MouseDelta.x / zoom;
                n->pos.y += io.MouseDelta.y / zoom;
            }
        auto screen = [&](const GraphNode &n, float x, float y) {
            return ImVec2(origin.x + pan.x + (n.pos.x + x) * zoom, origin.y + pan.y + (n.pos.y + y) * zoom);
        };
        auto pin = [&](Port p) {
            return screen(*pg.findNode(p.node), p.output() ? width : 0.f, 38.f + 20.f * p.index());
        };
        auto source = [&](Port p) {
            const auto *l = pg.findInputLink(p.node, p.slot);
            return l ? Port{int(l->from_node), -1 - int(l->from_slot)} : Port{};
        };
        auto eachLink = [&](auto visit) {
            for (const auto &l : pg.links())
                visit(Port{int(l.from_node), -1 - int(l.from_slot)}, Port{int(l.to_node), int(l.to_slot)});
        };

        Port port, line, inspect;
        uint32_t hit = 0;
        if (hovered && !dragging_ && !panning_)
        {
            float nearest = 11.f;
            for (const auto &n : pg.nodes())
            {
                const auto top = screen(n, 0, 0), bottom = screen(n, width, height(n));
                if (mouse.x < top.x - 11 || mouse.x > bottom.x + 11 || mouse.y < top.y - 11 || mouse.y > bottom.y + 11) continue;
                if (ImRect(top, bottom).Contains(mouse))
                {
                    hit = n.id;
                    port = {};
                    nearest = 11.f;
                }
                const auto &spec = pg.nodeSpec(n.kind);
                for (int i = -int(spec.outputs.size()); i < int(spec.inputs.size()); ++i)
                {
                    const Port candidate{int(n.id), i};
                    const auto pos = pin(candidate);
                    const char *label = i < 0 ? spec.outputs[candidate.index()].name : spec.inputs[i].name;
                    const float length = std::min(width * .45f, 10.f + ImGui::CalcTextSize(label).x) * zoom;
                    const float dx = (mouse.x - pos.x) * (i < 0 ? -1.f : 1.f);
                    const float distance = std::hypot(dx - std::clamp(dx, 0.f, length), mouse.y - pos.y);
                    if (distance < nearest) { nearest = distance; port = candidate; }
                }
            }
            if (!hit && !port && !wire_)
            {
                nearest = 7.f;
                eachLink([&](Port a, Port b) {
                    const float d = GraphCanvas::distanceToLink(pin(a), pin(b), mouse);
                    if (d < nearest) { nearest = d; line = b; }
                });
            }
        }
        const auto handle = port ? port : line;
        if (hovered && ImGui::IsMouseClicked(0))
        {
            wire_ = handle;
            dragging_ = wire_ ? 0 : hit;
            panning_ = !wire_ && !hit;
            if (hit && !wire_) selected = hit;
            if (wire_) error.clear();
        }
        if (wire_ && GraphCanvas::cancelled()) wire_ = {};
        else if (handle && ImGui::IsMouseClicked(1))
        {
            if (handle.output()) { inspect = handle; selected = handle.node; }
            else if (pg.disconnectInput(handle.node, handle.slot)) { error.clear(); pg.compile(&error); }
        }
        else if (wire_ && ImGui::IsMouseReleased(0))
        {
            const auto edit = GraphCanvas::drop(wire_, port, source);
            // addLink validates before replacing. Keep the old input intact on
            // cancel, type mismatch or cycle, including on a shared source.
            if (edit.dest && pg.addLink(edit.source.node, edit.source.index(), edit.dest.node, edit.dest.slot, &error))
            {
                if (edit.move) pg.disconnectInput(wire_.node, wire_.slot);
                pg.compile(&error);
            }
        }
        if (!ImGui::IsMouseDown(0))
        {
            dragging_ = 0;
            panning_ = false;
            wire_ = {};
        }
        auto *dl = ImGui::GetWindowDrawList();
        dl->PushClipRect(origin, end, true);
        dl->AddRectFilled(origin, end, Theme::kBgViewport);
        const float step = zoom * 32.f;
        for (float x = std::fmod(pan.x, step); x < size.x; x += step)
            dl->AddLine({origin.x + x, origin.y}, {origin.x + x, end.y}, IM_COL32(255,255,255,13));
        for (float y = std::fmod(pan.y, step); y < size.y; y += step)
            dl->AddLine({origin.x, origin.y + y}, {end.x, origin.y + y}, IM_COL32(255,255,255,13));
        eachLink([&](Port a, Port b) {
            if (wire_ == b) return;
            const bool active = handle == b || handle == a;
            GraphCanvas::drawLink(pin(a), pin(b), active ? Theme::kGizmoActive : Theme::kAccentBright, active ? 3.5f : 2.4f);
        });
        GraphCanvas::feedback(wire_, port, handle, pin, source, Theme::kGizmoActive, true);
        for (const auto &n : pg.nodes())
        {
            const auto &spec = pg.nodeSpec(n.kind);
            const auto top = screen(n, 0, 0), bottom = screen(n, width, height(n));
            const auto &c = spec.header_color;
            const auto color = ImGui::ColorConvertFloat4ToU32({c.r, c.g, c.b, n.live ? .92f : .42f});
            dl->AddRectFilled(top, bottom, n.live ? IM_COL32(36,42,52,240) : IM_COL32(28,31,36,190), 5);
            dl->AddRectFilled(top, screen(n, width, 24), color, 5, ImDrawFlags_RoundCornersTop);
            dl->AddRect(top, bottom, selected == n.id ? Theme::kAccentBright : Theme::kBorder, 5);
            const float font = ImGui::GetFontSize() * zoom;
            dl->PushClipRect(top, bottom, true);
            const char *title = n.title.empty() ? spec.display_name : n.title.c_str();
            const float scale = std::clamp((width - 16) / std::max(1.f, ImGui::CalcTextSize(title).x), .75f, 1.f);
            dl->AddText(ImGui::GetFont(), font * scale, screen(n, 8, 4), Theme::kTextBright, title);
            dl->PopClipRect();
            if (hit == n.id && !handle && !wire_ && !dragging_) ImGui::SetTooltip("%s", spec.tooltip);
            if (auto *t = thumbnail(n))
            {
                const float w = std::min(width - 8, 62.f * t->width / std::max(1u, t->height));
                dl->AddImage((ImTextureID)t->thumbnail->color(), screen(n, 4, height(n) - 64),
                             screen(n, 4 + w, height(n) - 2), {0, 1}, {1, 0});
            }
            for (int i = -int(spec.outputs.size()); i < int(spec.inputs.size()); ++i)
            {
                const Port p{int(n.id), i};
                const auto pos = pin(p);
                const bool active = port == p;
                const char *label = i < 0 ? spec.outputs[p.index()].name : spec.inputs[i].name;
                dl->AddCircleFilled(pos, active ? 7.f : 4.8f, active ? Theme::kGizmoActive : i < 0 ? Theme::kNodeVfx : Theme::kNode2D);
                const bool shared = size_t(p.index()) < std::min(spec.inputs.size(), spec.outputs.size());
                const float length = std::max(1.f, ImGui::CalcTextSize(label).x);
                const float factor = std::min(1.f, (shared ? .5f * width - 12.f : width - 16.f) / length);
                const float x = i < 0 ? -8.f - length * factor : 8.f;
                dl->AddText(ImGui::GetFont(), font * factor, {pos.x + x * zoom, pos.y - .5f * font * factor},
                            active ? Theme::kTextBright : Theme::kTextDim, label);
            }
        }
        dl->PopClipRect();
        dl->AddRect(origin, end, Theme::kBorder);
        return inspect;
    }
}
