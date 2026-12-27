#pragma once

#include "imgui.h"
#include "imgui_internal.h"
#include <algorithm>
#include <array>
#include <cmath>

namespace Genesis::Editor::GraphCanvas
{
    // Store addresses, never pointers into a graph that undo may replace.
    // Inputs use their slot number. Outputs use -1, -2, ... in slot order.
    struct Port
    {
        int node = 0;
        int slot = -1;
        explicit operator bool() const { return node != 0; }
        bool operator==(Port other) const { return node == other.node && slot == other.slot; }
        bool output() const { return slot < 0; }
        int index() const { return output() ? -1 - slot : slot; }
    };

    struct Connection
    {
        Port source, dest;
        bool move = false;
    };

    // The grabbed curve is addressed by its unique destination. Moving the
    // destination and replacing its incoming edge form one undoable edit.
    template<class Lookup>
    Connection drop(Port start, Port end, Lookup source)
    {
        if (!start || !end || start == end) return {};
        if (start.output() && !end.output() && !(source(end) == start)) return {start, end};
        if (!start.output() && end.output() && !(source(start) == end)) return {end, start};
        if (!start.output() && !end.output() && source(start)) return {source(start), end, true};
        return {};
    }

    inline bool cancelled()
    {
        return ImGui::IsMouseClicked(ImGuiMouseButton_Right) || !ImGui::IsMousePosValid() ||
               ImGui::IsKeyPressedMap(ImGuiKey_Escape, false);
    }

    inline void zoomAtCursor(ImVec2 origin, float &zoom, float &x, float &y)
    {
        const auto &io = ImGui::GetIO();
        if (!io.MouseWheel) return;
        const float prev = zoom;
        zoom = std::clamp(zoom * std::pow(1.12f, io.MouseWheel), .35f, 1.75f);
        x += (io.MousePos.x - origin.x - x) * (1.f - zoom / prev);
        y += (io.MousePos.y - origin.y - y) * (1.f - zoom / prev);
    }

    inline std::array<ImVec2, 4> curve(ImVec2 a, ImVec2 b)
    {
        const float offset = std::max(18.f, .45f * std::abs(b.x - a.x));
        return {a, ImVec2(a.x + offset, a.y), ImVec2(b.x - offset, b.y), b};
    }

    inline void drawLink(ImVec2 a, ImVec2 b, ImU32 color, float thickness)
    {
        const auto c = curve(a, b);
        ImGui::GetWindowDrawList()->AddBezierCubic(c[0], c[1], c[2], c[3], color, thickness);
    }

    inline float distanceToLink(ImVec2 a, ImVec2 b, ImVec2 mouse)
    {
        const auto c = curve(a, b);
        const auto p = ImBezierCubicClosestPointCasteljau(c[0], c[1], c[2], c[3], mouse,
                                                         ImGui::GetStyle().CurveTessellationTol);
        return std::hypot(mouse.x - p.x, mouse.y - p.y);
    }

    template<class Pin, class Lookup>
    void feedback(Port start, Port port, Port handle, Pin pin, Lookup source, ImU32 accent, bool inspect = false)
    {
        if (!start && !handle) return;
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (start)
        {
            const auto mouse = ImGui::GetIO().MousePos;
            const Port from = start.output() ? start : source(start);
            if (!start.output() && (!from || (port && port.output())))
                drawLink(port && port.output() ? pin(port) : mouse, pin(start), accent, 2.5f);
            else drawLink(pin(from), port && !port.output() ? pin(port) : mouse, accent, 2.5f);
        }
        else if (handle.output()) ImGui::SetTooltip("Drag to an input to connect or replace its source.%s",
                                                    inspect ? " Right-click to inspect this output." : "");
        else if (!source(handle)) ImGui::SetTooltip("Drag to an output to connect.");
        else ImGui::SetTooltip("Drag to another input to move, or to an output to replace. Right-click to disconnect.");
    }
}
