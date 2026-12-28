#include "editor/ui/material_graph_panel.hpp"
#include "editor/ui/material_pass_info.hpp"
#include "editor/core/component_registry.hpp"
#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace Genesis::Editor
{
    using namespace Render;

    namespace
    {
        MaterialNode *findNode(MaterialGraph &graph, int id)
        {
            for (auto &node : graph.nodes) if (node.id == id) return &node;
            return nullptr;
        }

        MaterialGraph rimPreset()
        {
            MaterialGraph graph;
            graph.nodes = {{1, "rim", {0, 0}}, {2, "color", {0, 94}, {}, {.03f, .58f, 1.f}},
                           {3, "expression", {193, 36}, {1, 2}, {}, "a * a * b * 3"}};
            graph.outputs[1] = 3;
            graph.output_position = {390, 16};
            return graph;
        }

        void help(const char *message)
        {
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", message);
        }
    }

    bool MaterialGraphPanel::edit(const MaterialPtr &material, const MaterialGraph *next,
                                  UndoRedoManager &undo, const char *label, std::string &error, bool gesture)
    {
        error.clear();
        auto after = next ? compileMaterialGraph(*next, error) : nullptr;
        if (!material || (next && !after)) return false;
        auto before = material->graph();
        auto restore = [weak = std::weak_ptr<Material>(material)](const MaterialProgramPtr &program) {
            auto target = weak.lock();
            if (!target) return false;
            target->setGraph(program);
            return true;
        };
        material->setGraph(after);
        undo.pushChecked(label, [restore, before] { return restore(before); },
                         [restore, after] { return restore(after); },
                         gesture ? std::string(label) + "/" + std::to_string(material->index) : "");
        return true;
    }

    void MaterialGraphPanel::select(const MaterialNode *node)
    {
        selected_ = node ? node->id : 0;
        std::snprintf(expression_, sizeof(expression_), "%s", node ? node->expression.c_str() : "");
        error_.clear();
    }

    void MaterialGraphPanel::draw(Engine &engine, SelectionManager &selection, UndoRedoManager &undo)
    {
        bool editing = false;
        if (ImGui::Begin("Material Graph", nullptr, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
        {
            const auto entity = selection.primaryEntity(engine.world());
            const auto *mesh = entity.valid() ? engine.world().getComponent<ECS::MeshComponent>(entity) : nullptr;
            auto material = mesh ? activeEntityMaterial(engine, entity) : nullptr;
            if (!material)
                ImGui::TextWrapped("Select a mesh with an editable material. The viewport previews changes on the actual surface.");
            else if (usesModelMaterials(*mesh))
                ImGui::TextWrapped("Original model materials are preserved. Use Override all slots in the Inspector to edit a copy.");
            else if (!material->isLit() && material->shading != MaterialShading::Unlit)
                ImGui::TextWrapped("Cloth, Subsurface and Surface FX bypass the graph. Choose Cook-Torrance, Blinn-Phong or Unlit in the Inspector.");
            else
            {
                editing = true;
                drawMaterial(material, undo, &engine.render());
            }
        }
        if (!editing) preview_ = false;
        ImGui::End();
    }

    void MaterialGraphPanel::drawMaterial(const MaterialPtr &mat, UndoRedoManager &undo, RenderSystem *render)
    {
        if (!mat) return;
        const bool switched = target_.lock() != mat;
        if (switched || !mat->usesGraph()) preview_ = false;
        const auto &program = mat->graph();
        if (switched || displayed_.lock() != program)
        {
            target_ = mat;
            wire_ = {};
            dragging_ = 0;
            panning_ = false;
            fit_ = true;
            const MaterialNode *pick = nullptr;
            if (program)
                for (const auto &node : program->graph.nodes)
                    if (switched ? (!pick && node.op == "expression") : node.id == selected_) pick = &node;
            select(pick);
        }
        if (!program)
        {
            ImGui::Text("Material   %s", mat->name.c_str());
            ImGui::TextWrapped("Connect nodes to replace selected inputs. Unconnected outputs keep the material and its textures.");
            MaterialGraph start;
            if (ImGui::Button("Rim glow")) start = rimPreset();
            else
            {
                ImGui::SameLine();
                bool create = ImGui::Button("Empty graph");
                if (clipboard_)
                {
                    ImGui::SameLine();
                    if (ImGui::Button("Paste graph")) { start = clipboard_->graph; create = true; }
                }
                if (!create) return;
            }
            edit(mat, &start, undo, "Create material graph", error_);
            fit_ = true;
            displayed_ = mat->graph();
            return;
        }

        // Keep the compiled program immutable during a gesture. A failed edit
        // leaves the last working material and its undo history intact.
        MaterialGraph graph = program->graph;
        if (ImGui::Checkbox("Enabled", &graph.enabled)) edit(mat, &graph, undo, "Toggle material graph", error_);
        help("Bypass the graph to see the original material. All nodes and wires are kept.");
        ImGui::SameLine();
        if (ImGui::Button("+ Node")) ImGui::OpenPopup("Add node");
        if (ImGui::BeginPopup("Add node"))
        {
            for (const auto &op : materialOps())
            {
                if (ImGui::MenuItem(op.label))
                {
                    MaterialNode node;
                    node.id = 1;
                    while (findNode(graph, node.id)) ++node.id;
                    node.op = op.name;
                    if (!op.opcode) node.expression = "a * b";
                    if (node.op == "value") node.value[0] = .5f;
                    node.position = {0, 0};
                    // Fill the nearest free cell rather than growing a single tall column.
                    for (int cell = 0; ; ++cell)
                    {
                        node.position = {float(cell % 4 * 190), float(cell / 4 * 115)};
                        auto overlaps = [&](Math::Vec2 p) {
                            return std::abs(p.x - node.position.x) < 165.f && std::abs(p.y - node.position.y) < 110.f;
                        };
                        if (!overlaps(graph.output_position) && std::none_of(graph.nodes.begin(), graph.nodes.end(),
                            [&](const auto &n) { return overlaps(n.position); })) break;
                    }
                    graph.nodes.push_back(node);
                    if (edit(mat, &graph, undo, "Add material node", error_))
                    {
                        select(&node);
                        fit_ = true;
                    }
                    else graph.nodes.pop_back();
                }
                help(op.help);
            }
            ImGui::EndPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Fit")) fit_ = true;
        help("Fit all nodes. Drag the background to pan, scroll to zoom.");
        ImGui::SameLine();
        if (ImGui::Button("Graph...")) ImGui::OpenPopup("Graph options");
        if (ImGui::BeginPopup("Graph options"))
        {
            if (ImGui::MenuItem("Copy graph")) clipboard_ = program;
            if (ImGui::MenuItem("Paste graph", nullptr, false, bool(clipboard_)))
            {
                graph = clipboard_->graph;
                edit(mat, &graph, undo, "Paste material graph", error_);
                select(nullptr);
                fit_ = true;
            }
            if (ImGui::MenuItem("Remove graph"))
            {
                edit(mat, nullptr, undo, "Remove material graph", error_);
                ImGui::EndPopup();
                return;
            }
            ImGui::EndPopup();
        }
        ImGui::SameLine();
        ImGui::TextDisabled("%d/%d ops", mat->graph()->count, GS_GRAPH_LIMIT);
        help("Only operations connected to surface outputs run on the GPU. Shared computations count once.");
        ImGui::SameLine();
        if (ImGui::SmallButton("Help")) ImGui::OpenPopup("Graph help");
        if (ImGui::BeginPopup("Graph help"))
        {
            ImGui::PushTextWrapPos(420.f);
            ImGui::TextWrapped("Drag between an output and an input in either direction. Drag a wire or its input to a new input to move it, or to an output to change its source. Right-click a wire or input to disconnect. Drop on empty space or press Esc to cancel.");
            ImGui::TextWrapped("Drag cards to move them, drag empty space to pan, scroll to zoom.");
            ImGui::TextWrapped("Pass details shows the effective shading and which outputs are used. Preview node displays the selected result on every mesh sharing this material. Post effects still apply.");
            ImGui::Separator();
            ImGui::TextWrapped("Click a node to edit it below. Expressions use RGB values and broadcast numbers. Inputs a and b default to 0. Example: a * (0.5 + 0.5 * sin(time * 3))");
            ImGui::TextWrapped("Inputs: base, emission, roughness, metallic, u, v, time, rim, normal, position. Operators: + - * /. Functions: sin, abs, fract, saturate, mix, step, dot, red, green, blue.");
            ImGui::TextWrapped("Roughness and Metallic use the red channel. Disconnected surface ports keep the original material. Make Unique in the Inspector to isolate a shared material.");
            ImGui::PopTextWrapPos();
            ImGui::EndPopup();
        }
        if (render)
        {
            ImGui::SameLine();
            drawMaterialPassInfo(*mat, *render);
        }
        if (ImGui::GetContentRegionAvail().x > 610.f)
        {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(.45f, .84f, .98f, 1), "%s", mat->name.c_str());
        }
        canvas(graph, mat, undo);
        if (auto *node = findNode(graph, selected_))
        {
            ImGui::PushID(selected_);
            if (ImGui::Button("Remove"))
            {
                graph.remove(selected_);
                if (edit(mat, &graph, undo, "Remove material node", error_)) select(nullptr);
            }
            else
            {
                ImGui::SameLine();
                if (render)
                {
                    ImGui::BeginDisabled(!mat->usesGraph());
                    ImGui::Checkbox("Preview node", &preview_);
                    ImGui::EndDisabled();
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                        ImGui::SetTooltip("%s", mat->usesGraph() ?
                            "Show this node as unlit RGB on all meshes sharing this material. Preview bypasses Surface FX Layer. Negative values display as black. Post effects still apply." :
                            "Enable the graph and connect a Surface output first.");
                    ImGui::SameLine();
                }
                ImGui::Text("#%d  %s", node->id, materialOp(node->op)->label);
                ImGui::SameLine();
                if (node->op == "expression")
                {
                    ImGui::SetNextItemWidth(std::max(80.f, ImGui::GetContentRegionAvail().x - 72.f));
                    bool apply = ImGui::InputText("##formula", expression_, sizeof(expression_), ImGuiInputTextFlags_EnterReturnsTrue);
                    ImGui::SameLine();
                    if (ImGui::Button("Apply") || apply)
                    {
                        if (node->expression == expression_) error_.clear();
                        else
                        {
                            node->expression = expression_;
                            edit(mat, &graph, undo, "Edit shader expression", error_);
                        }
                    }
                }
                else if (node->op == "color" || node->op == "value")
                {
                    ImGui::SetNextItemWidth(std::min(310.f, ImGui::GetContentRegionAvail().x));
                    const bool changed = node->op == "color" ? ImGui::ColorEdit3("##rgb", node->value.data(), ImGuiColorEditFlags_Float)
                        : ImGui::DragFloat("##value", &node->value[0], .01f);
                    if (changed) edit(mat, &graph, undo, "Edit material value", error_, true);
                }
                else ImGui::TextDisabled("%s", materialOp(node->op)->help);
            }
            ImGui::PopID();
        }
        else ImGui::TextDisabled("Drag a port or wire to connect. Right-click a wire or input to disconnect.");
        if (preview_)
        {
            std::string error;
            if (!render || !mat->usesGraph() || !selected_) preview_ = false;
            else if (!render->previewMaterialNode(mat, selected_, error))
            {
                error_ = error;
                preview_ = false;
            }
        }
        displayed_ = mat->graph();
    }

    void MaterialGraphPanel::canvas(MaterialGraph &g, const MaterialPtr &mat, UndoRedoManager &undo)
    {
        constexpr float width = 148.f;
        auto height = [](int inputs) { return 30.f + std::max(1, inputs) * 20.f; };
        const auto origin = ImGui::GetCursorScreenPos();
        ImVec2 size = ImGui::GetContentRegionAvail();
        size.x = std::max(50.f, size.x);
        size.y = std::max(48.f, size.y - ImGui::GetFrameHeightWithSpacing());
        // The first frame can still have the pre-docking host dimensions.
        if (fit_ || last_width_ != size.x || last_height_ != size.y)
        {
            last_width_ = size.x;
            last_height_ = size.y;
            float x0 = g.output_position.x, y0 = g.output_position.y;
            float x1 = x0 + width, y1 = y0 + height(4);
            for (const auto &n : g.nodes)
            {
                x0 = std::min(x0, n.position.x);
                y0 = std::min(y0, n.position.y);
                x1 = std::max(x1, n.position.x + width);
                y1 = std::max(y1, n.position.y + height(materialOp(n.op)->inputs));
            }
            zoom_ = std::clamp(std::min((size.x - 36) / (x1 - x0), (size.y - 16) / (y1 - y0)), .35f, 1.2f);
            pan_x_ = .5f * (size.x - (x0 + x1) * zoom_);
            pan_y_ = .5f * (size.y - (y0 + y1) * zoom_);
            fit_ = false;
        }

        ImGui::InvisibleButton("##surface-canvas", size, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
        const bool hovered = ImGui::IsItemHovered();
        const bool pressed = hovered && ImGui::IsMouseClicked(0);
        const bool released = ImGui::IsMouseReleased(0);
        const auto &io = ImGui::GetIO();
        auto mouse = io.MousePos;
        if (hovered && !dragging_ && !wire_ && !panning_)
            GraphCanvas::zoomAtCursor(origin, zoom_, pan_x_, pan_y_);
        if (dragging_)
        {
            auto *n = findNode(g, dragging_);
            auto &pos = n ? n->position : g.output_position;
            if (ImGui::IsItemActive() && ImGui::IsMouseDragging(0))
            {
                const auto delta = ImGui::GetMouseDragDelta(0);
                drag_delta_ = {delta.x / zoom_, delta.y / zoom_};
            }
            pos.x += drag_delta_.x;
            pos.y += drag_delta_.y;
            if (released && (drag_delta_.x || drag_delta_.y)) edit(mat, &g, undo, "Move material node", error_);
        }
        auto screen = [&](Math::Vec2 pos, float dx, float dy) {
            return ImVec2(origin.x + pan_x_ + (pos.x + dx) * zoom_, origin.y + pan_y_ + (pos.y + dy) * zoom_);
        };
        auto *dl = ImGui::GetWindowDrawList();
        const ImVec2 corner{origin.x + size.x, origin.y + size.y};
        dl->PushClipRect(origin, corner, true);
        dl->AddRectFilled(origin, corner, IM_COL32(16, 21, 30, 255), 4);
        const float step = 32.f * zoom_;
        for (float x = std::fmod(pan_x_, step); x < size.x; x += step)
            dl->AddLine({origin.x + x, origin.y}, {origin.x + x, corner.y}, IM_COL32(31, 39, 52, 160));
        for (float y = std::fmod(pan_y_, step); y < size.y; y += step)
            dl->AddLine({origin.x, origin.y + y}, {corner.x, origin.y + y}, IM_COL32(31, 39, 52, 160));
        const auto cyan = IM_COL32(89, 207, 236, 255);
        const auto muted = IM_COL32(126, 145, 167, 255);
        const auto accent = IM_COL32(248, 193, 104, 255);
        const char *ports[] = {"Base Color", "Emission", "Roughness", "Metallic"};
        const char *args[] = {"A", "B", "T"};
        auto input = [&](Port p) -> int & {
            return p.node == -1 ? g.outputs[p.slot] : findNode(g, p.node)->inputs[p.slot];
        };
        auto pin = [&](Port p) {
            const auto pos = p.node == -1 ? g.output_position : findNode(g, p.node)->position;
            return p.slot < 0 ? screen(pos, width, 13.f) : screen(pos, 0, 36.f + 20.f * p.slot);
        };
        auto forEachLink = [&](auto visit) {
            for (const auto &n : g.nodes)
                for (int i = 0; i < 3; ++i) if (n.inputs[i]) visit(n.inputs[i], Port{n.id, i});
            for (int i = 0; i < 4; ++i) if (g.outputs[i]) visit(g.outputs[i], Port{-1, i});
        };
        auto sourceOf = [&](Port port) { return Port{input(port)}; };

        // Resolve the topmost card and nearest port before testing curves.
        // At small zoom levels adjacent input hit areas can overlap.
        int hit = 0;
        Port port, line;
        if (hovered && !panning_ && !dragging_)
        {
            float nearest = 11.f;
            auto hitCard = [&](int id, Math::Vec2 pos, int count) {
                const auto top = screen(pos, 0, 0), end = screen(pos, width, height(count));
                if (mouse.x < top.x - 11.f || mouse.x > end.x + 11.f ||
                    mouse.y < top.y - 11.f || mouse.y > end.y + 11.f) return;
                if (mouse.x >= top.x && mouse.x <= end.x && mouse.y >= top.y && mouse.y <= end.y)
                {
                    hit = id;
                    port = {};
                    nearest = 11.f;
                }
                for (int i = id == -1 ? 0 : -1; i < count; ++i)
                {
                    const auto p = pin({id, i});
                    // The input name is part of its handle, including at high DPI.
                    float dx = mouse.x - p.x;
                    if (i >= 0 && dx > 0)
                    {
                        const char *label = id == -1 ? ports[i] : args[i];
                        dx = std::max(0.f, dx - (12.f + ImGui::CalcTextSize(label).x) * zoom_);
                    }
                    const float d = std::hypot(dx, mouse.y - p.y);
                    if (d < nearest)
                    {
                        port = {id, i};
                        nearest = d;
                    }
                }
            };
            for (const auto &n : g.nodes) hitCard(n.id, n.position, materialOp(n.op)->inputs);
            hitCard(-1, g.output_position, 4);
            if (!hit && !port && !wire_)
            {
                nearest = 7.f;
                forEachLink([&](int source, Port dest) {
                    const float d = GraphCanvas::distanceToLink(pin({source}), pin(dest), mouse);
                    if (d < nearest)
                    {
                        nearest = d;
                        line = dest;
                    }
                });
            }
        }

        const Port handle = port ? port : line;
        if (pressed)
        {
            wire_ = handle;
            dragging_ = wire_ ? 0 : hit;
            panning_ = !wire_ && !hit;
            if (wire_) error_.clear();
            else
            {
                select(findNode(g, hit));
                drag_delta_ = {0, 0};
            }
        }
        const bool right = ImGui::IsMouseClicked(ImGuiMouseButton_Right);
        if (wire_ && GraphCanvas::cancelled())
            wire_ = {};
        else if (right && handle && handle.slot >= 0 && input(handle))
        {
            input(handle) = 0;
            edit(mat, &g, undo, "Disconnect material input", error_);
        }
        else if (wire_ && released)
        {
            const auto link = GraphCanvas::drop(wire_, port, sourceOf);
            if (link.dest)
            {
                if (link.move) input(wire_) = 0;
                input(link.dest) = link.source.node;
                if (!edit(mat, &g, undo, link.move ? "Move material input" : "Connect material input", error_))
                    g = mat->graph()->graph;
            }
        }
        if (panning_ && ImGui::IsItemActive() && ImGui::IsMouseDragging(0))
        {
            pan_x_ += io.MouseDelta.x;
            pan_y_ += io.MouseDelta.y;
        }
        if (released || !ImGui::IsMouseDown(0))
        {
            dragging_ = 0;
            wire_ = {};
            panning_ = false;
        }

        forEachLink([&](int source, Port dest) {
            if (wire_ == dest) return;
            const bool active = line == dest || port == dest;
            GraphCanvas::drawLink(pin({source}), pin(dest), active || selected_ == source ? accent : cyan, active ? 3.5f : 2.f);
        });
        GraphCanvas::feedback(wire_, port, handle, pin, sourceOf, accent);

        auto card = [&](MaterialNode *node) {
            const auto *op = node ? materialOp(node->op) : nullptr;
            const int id = node ? node->id : -1;
            const auto pos = node ? node->position : g.output_position;
            const int inputs = op ? op->inputs : 4;
            const auto top = screen(pos, 0, 0), end = screen(pos, width, height(inputs));
            auto text = [&](float x, float y, const char *str, ImU32 color) {
                dl->AddText(ImGui::GetFont(), ImGui::GetFontSize() * zoom_, screen(pos, x, y), color, str);
            };
            const bool over = hit == id;
            const ImU32 title = !node ? IM_COL32(39, 105, 91, 255) :
                !op->opcode ? IM_COL32(86, 65, 134, 255) :
                inputs ? IM_COL32(61, 83, 121, 255) : IM_COL32(36, 92, 122, 255);
            dl->AddRectFilled(top, end, IM_COL32(36, 45, 60, 255), 5);
            dl->AddRectFilled(top, screen(pos, width, 25), title, 5, ImDrawFlags_RoundCornersTop);
            dl->AddRect(top, end, selected_ == id ? cyan : over ? muted : IM_COL32(70, 85, 105, 255), 5, 0, 1.5f);
            text(10, 5, op ? op->label : "Surface", IM_COL32_WHITE);
            if (node)
            {
                const bool active = port == Port{id};
                dl->AddCircleFilled(pin({id}), active ? 7.f : 5.f, active ? accent : cyan);
                if (node->op == "color")
                    dl->AddRectFilled(screen(pos, 9, 31), screen(pos, width - 9, 44),
                        ImGui::ColorConvertFloat4ToU32({node->value[0], node->value[1], node->value[2], 1.f}), 2.f);
                else if (!inputs)
                {
                    char value[40];
                    std::snprintf(value, sizeof(value), "%.3f", node->value[0]);
                    text(10, 30, node->op == "value" ? value : op->name, muted);
                }
                if (over && !handle && !wire_ && !dragging_) ImGui::SetTooltip("#%d  %s", id, op->help);
            }
            for (int i = 0; i < inputs; ++i)
            {
                int &ref = node ? node->inputs[i] : g.outputs[i];
                const float y = 36.f + i * 20.f;
                const bool active = port == Port{id, i};
                dl->AddCircleFilled(pin({id, i}), active ? 7.f : 4.5f, active ? accent : ref ? cyan : muted);
                text(12, y - 7, node ? args[i] : ports[i], active ? accent : ref ? IM_COL32_WHITE : muted);
            }
        };
        for (auto &node : g.nodes) card(&node);
        card(nullptr);
        if (preview_ && selected_)
        {
            char label[80];
            std::snprintf(label, sizeof(label), "Preview #%d  /  Unlit RGB", selected_);
            const auto w = ImGui::CalcTextSize(label).x + 16.f;
            dl->AddRectFilled({corner.x - w, origin.y}, {corner.x, origin.y + 22.f}, IM_COL32(30, 61, 78, 248), 3);
            dl->AddText({corner.x - w + 8.f, origin.y + 3.f}, cyan, label);
        }
        if (!error_.empty())
        {
            dl->AddRectFilled({origin.x, corner.y - 23}, corner, IM_COL32(68, 30, 36, 250));
            dl->AddText({origin.x + 8, corner.y - 20}, IM_COL32(255, 180, 159, 255), error_.c_str());
        }
        dl->PopClipRect();
    }
}
