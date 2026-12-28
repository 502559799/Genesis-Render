// Exercise the real canvas, expression field, Apply and undo without a window,
// editor project, OS input injection or a graphics device.
#include "editor/ui/material_graph_panel.hpp"
#include "editor/ui/pipeline_canvas.hpp"
#include "editor/ui/material_pass_info.hpp"
#include "renderer/render_system.hpp"
#include "editor/ui/vfx_editor_widgets.hpp"
#include "imgui.h"
#include "imgui_internal.h"

#include <cstdio>

using namespace Genesis;

namespace
{
    bool exerciseSurfaceFx()
    {
        Editor::SurfaceFxEditor panel;
        Editor::UndoRedoManager history;
        auto mat = std::make_shared<Render::Material>("Coated metal");
        mat->shading = Render::MaterialShading::CookTorrance;
        mat->clearcoat = .5f;
        auto &io = ImGui::GetIO();
        io.DisplaySize = {360, 800};
        io.MousePos = {-100, -100};
        auto frame = [&](const char *action = nullptr, bool curve = false) {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos({0, 0});
            ImGui::SetNextWindowSize(io.DisplaySize);
            ImGui::Begin("FX", nullptr, ImGuiWindowFlags_NoDecoration);
            panel.draw(mat, &history, 1.f);
            if (action)
            {
                const bool layer = std::string(action) == "Surface FX Layer";
                if (!layer) ImGui::PushID("surface_fx");
                if (curve)
                {
                    ImGui::PushID("Strength Curve");
                    ImGui::PushID("##strength");
                }
                ImGui::ActivateItem(ImGui::GetID(action));
                if (curve) { ImGui::PopID(); ImGui::PopID(); }
                if (!layer) ImGui::PopID();
            }
            ImGui::End();
            ImGui::Render();
        };
        auto press = [&](const char *label, bool curve = false) { frame(label, curve); frame(); frame(); };
        bool ok = true;
        auto check = [&](bool condition, const char *label) {
            if (!condition) std::printf("  FAIL Surface FX: %s\n", label);
            ok &= condition;
        };
        press("Surface FX Layer");
        check(mat->fx.layer && !mat->usesSurfaceLayer(), "opt in without changing the render path");
        press("Pulse");
        check(mat->usesSurfaceLayer() && mat->fx.loop && mat->fx.curve.size() == 3 && !mat->isTransparent(), "pulse");
        press("+ Key", true);
        check(mat->fx.curve.size() == 4 && history.size() == 3, "add a key");
        check(history.undo() && mat->fx.curve.size() == 3 && history.redo() && mat->fx.curve.size() == 4, "undo curve");
        press("X##del_k", true);
        check(mat->fx.curve.size() == 3 && history.undo() && mat->fx.curve.size() == 4, "delete and restore a key");
        press("Copy FX");
        press("Warp");
        check(mat->isTransparent() && mat->fx.distortion > 0 && mat->fx.curve.empty(), "warp");
        press("Reset FX");
        check(mat->fx.layer && !mat->usesSurfaceLayer(), "reset");
        press("Paste FX");
        check(mat->fx.curve.size() == 4 && mat->clearcoat == .5f, "paste");
        press("Surface FX Layer");
        check(!mat->fx.layer && !mat->usesSurfaceLayer() && mat->fx.curve.size() == 4, "disable without losing keys");
        mat = std::make_shared<Render::Material>("Cloth");
        mat->shading = Render::MaterialShading::Cloth;
        press("Surface FX Layer");
        press("Paste FX");
        check(mat->usesSurfaceLayer() && mat->fx.curve.size() == 4 && mat->shading == Render::MaterialShading::Cloth, "reuse");
        press("Burn");
        check(mat->fx.dissolve > 0 && !mat->isTransparent(), "burn");
        press("Fade");
        check(mat->fx.depth_fade > 0 && mat->isTransparent(), "depth fade");
        std::printf("Surface FX UI: %s\n", ok ? "PASS" : "FAIL");
        return ok;
    }

    bool exercisePipeline()
    {
        using namespace Render;
        PipelineGraph graph;
        graph.clear();
        const auto a = graph.addNode(GraphNodeKind::ScenePass, {0, 0});
        const auto b = graph.addNode(GraphNodeKind::ScenePass, {0, 130});
        const auto bloom = graph.addNode(GraphNodeKind::Bloom, {300, 0});
        const auto comp = graph.addNode(GraphNodeKind::HdrComposite, {300, 130});
        const auto out = graph.addNode(GraphNodeKind::ViewportOutput, {600, 130});
        graph.addLink(a, 0, bloom, 0);
        graph.addLink(a, 0, comp, 0);
        graph.addLink(bloom, 0, comp, 2);
        graph.addLink(comp, 0, out, 0);
        graph.compile();
        bool ok = true;
        auto check = [&](bool condition, const char *label) {
            if (!condition) std::printf("  FAIL pipeline: %s\n", label);
            ok &= condition;
        };
        using Editor::BloomRoute;
        check(Editor::materialBloomRoute(graph, a) == BloomRoute::Composited, "connected Bloom");
        check(Editor::materialBloomRoute(graph, b) == BloomRoute::Missing, "other branch");
        graph.findNode(comp)->params.y = 0;
        check(Editor::materialBloomRoute(graph, a) == BloomRoute::ZeroWeight, "zero weight");
        graph.findNode(comp)->params.y = .6f;
        auto &io = ImGui::GetIO();
        Editor::PipelineCanvas canvas;
        canvas.fit = false;
        std::string error;
        Editor::GraphCanvas::Port inspected;
        ImVec2 origin;
        auto frame = [&] {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos({0, 0});
            ImGui::SetNextWindowSize(io.DisplaySize);
            ImGui::Begin("Pipeline", nullptr, ImGuiWindowFlags_NoDecoration);
            origin = ImGui::GetCursorScreenPos();
            auto port = canvas.draw(graph, ImGui::GetContentRegionAvail(), {}, false, error);
            if (port) inspected = port;
            ImGui::End();
            ImGui::Render();
        };
        auto point = [&](float x, float y) {
            return ImVec2(origin.x + canvas.pan.x + x * canvas.zoom, origin.y + canvas.pan.y + y * canvas.zoom);
        };
        auto drag = [&](ImVec2 from, ImVec2 to, bool cancel = false) {
            io.MousePos = from;
            frame();
            io.MouseDown[0] = true;
            frame();
            io.MousePos = to;
            io.KeysDown[41] = cancel;
            frame();
            io.MouseDown[0] = io.KeysDown[41] = false;
            frame();
        };
        auto right = [&](ImVec2 p) {
            io.MousePos = p;
            frame();
            io.MouseDown[1] = true;
            frame();
            io.MouseDown[1] = false;
            frame();
        };
        auto connected = [&](uint32_t dst, uint32_t src) {
            auto *l = graph.findInputLink(dst, 0);
            return l && l->from_node == src;
        };
        frame();
        frame();
        const auto wire = point(237.5f, 38), scene = point(175, 38), depth = point(175, 58);
        const auto glow = point(300, 38), hdr = point(300, 168), other = point(175, 168);
        const auto original = graph.saveToJson();
        drag(wire, depth);
        check(!error.empty() && graph.saveToJson() == original, "reject depth to HDR");
        drag(wire, point(475, 168));
        check(!error.empty() && graph.saveToJson() == original, "reject cycle");
        drag(wire, other, true);
        drag(wire, point(600, 22));
        check(graph.saveToJson() == original, "Escape and blank cancel");
        drag(wire, other);
        check(connected(bloom, b) && connected(comp, a), "replace one branch source");
        drag(glow, hdr);
        check(connected(comp, b) && !graph.findInputLink(bloom, 0), "move to occupied input");
        drag(glow, scene);
        check(connected(bloom, a), "reverse connect");
        right(wire);
        check(!graph.findInputLink(bloom, 0), "disconnect curve");
        drag(scene, glow);
        check(connected(bloom, a), "forward connect");
        right(depth);
        check(inspected.node == int(a) && inspected.index() == 1 && inspected.output(), "inspect depth");
        io.MousePos = glow;
        io.MouseWheel = -3.f;
        frame();
        right(glow);
        check(canvas.zoom < 1 && !graph.findInputLink(bloom, 0), "zoom around pin");
        canvas.fit = true;
        frame();
        drag(point(300, 38), point(175, 38));
        check(connected(bloom, a), "reconnect after Fit");

        Material mat;
        MaterialGraph g;
        g.nodes = {{1, "value"}};
        g.outputs = {1, 0, 1, 1};
        mat.setGraph(compileMaterialGraph(g, error));
        mat.transmission = .5f;
        auto unlit = Editor::materialPassInfo(mat, ShadingMode::Unlit, SceneOpaque);
        check(unlit.included && unlit.outputs == 1 && unlit.shading == MaterialShading::Unlit, "Unlit channels");
        mat.shading = MaterialShading::BlinnPhong;
        auto lit = Editor::materialPassInfo(mat, ShadingMode::Unlit, SceneTransparent);
        check(lit.included && lit.outputs == 13 && lit.shading == MaterialShading::BlinnPhong, "override and channels");
        check(!Editor::materialPassInfo(mat, ShadingMode::Unlit, SceneOpaque).included, "excluded layer");
        mat.shading = MaterialShading::Cloth;
        auto cloth = Editor::materialPassInfo(mat, ShadingMode::Unlit);
        check(cloth.included && cloth.reason && !cloth.outputs, "Cloth bypass");
        mat.shading = MaterialShading::SurfaceFx;
        auto fx = Editor::materialPassInfo(mat, ShadingMode::CookTorrance, SceneTransparent);
        check(fx.included && fx.reason && !fx.outputs && !mat.usesGraph(), "Surface FX bypass");
        check(!Editor::materialPassInfo(mat, ShadingMode::CookTorrance, SceneOpaque).included, "Surface FX transparent only");
        std::printf("Pipeline graph UI and diagnostics: %s\n", ok ? "PASS" : "FAIL");
        return ok;
    }

    bool exercise(bool mac_shortcuts)
    {
        ImGui::CreateContext();
        auto &io = ImGui::GetIO();
        io.DisplaySize = ImVec2(960, 320);
        io.IniFilename = nullptr;
        io.ConfigMacOSXBehaviors = mac_shortcuts;
        io.KeyMap[ImGuiKey_A] = 4;
        io.KeyMap[ImGuiKey_Escape] = 41;
        unsigned char *pixels;
        int w, h;
        io.Fonts->GetTexDataAsRGBA32(&pixels, &w, &h);

        Editor::MaterialGraphPanel panel;
        Editor::UndoRedoManager history;
        auto mat = std::make_shared<Render::Material>("Rim");
        Render::MaterialGraph graph;
        graph.nodes = {{1, "rim"}, {2, "expression", {200, 0}, {1, 0}, {}, "a * a * 2.5"}};
        graph.outputs[1] = 2;
        std::string error;
        auto original = Render::compileMaterialGraph(graph, error);
        mat->setGraph(original);

        ImVec2 apply;
        auto frame = [&]() {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos({0, 0});
            ImGui::SetNextWindowSize(io.DisplaySize);
            ImGui::Begin("Graph", nullptr, ImGuiWindowFlags_NoDecoration);
            panel.drawMaterial(mat, history);
            // The Apply button follows the expression input on the last row.
            apply = ImGui::GetItemRectMin();
            apply.x += 10.f;
            apply.y += 8.f;
            ImGui::End();
            ImGui::Render();
        };
        auto click = [&](ImVec2 where, int button = 0) {
            io.MousePos = where;
            frame();
            io.MouseDown[button] = true;
            frame();
            io.MouseDown[button] = false;
            frame();
        };
        auto replace = [&](const char *formula) {
            click({apply.x - 64.f, apply.y});
            io.KeyCtrl = !mac_shortcuts;
            io.KeySuper = mac_shortcuts;
            io.KeysDown[4] = true;
            frame();
            io.KeyCtrl = io.KeySuper = io.KeysDown[4] = false;
            frame();
            io.AddInputCharactersUTF8(formula);
            frame();
            click(apply);
        };
        frame();
        replace("sin(");
        bool ok = original && mat->graph() == original && !history.isDirty();
        replace("a * 0.35");
        const auto changed = mat->graph();
        ok = ok && changed && changed != original && changed->graph.nodes[1].expression == "a * 0.35"
             && history.size() == 1 && history.undo() && mat->graph() == original
             && history.redo() && mat->graph() == changed;
        graph.nodes[1].inputs[0] = 2;
        ok = ok && !Editor::MaterialGraphPanel::edit(mat, &graph, history, "Cycle", error)
             && !error.empty() && mat->graph() == changed && history.size() == 1;

        // With this window the fitted two-node graph is centered at (314,59)
        // in graph units and the canvas has one toolbar row above and below.
        auto point = [&](float x, float y) {
            return ImVec2(io.DisplaySize.x / 2 + (x - 314) * 1.2f, io.DisplaySize.y / 2 + (y - 59) * 1.2f);
        };
        const auto rim = point(148, 13), expression = point(348, 13);
        const auto a = point(200, 36), b = point(200, 56);
        const auto base = point(480, 44), emission = point(480, 64);
        const auto wire = point(414, 38.5f); // midpoint of Expression -> Emission
        auto reset = [&] {
            history.clear();
            mat->setGraph(original);
            panel = Editor::MaterialGraphPanel();
            frame();
        };
        auto drag = [&](ImVec2 from, ImVec2 to, bool cancel = false) {
            io.MousePos = from;
            frame();
            io.MouseDown[0] = true;
            frame();
            io.MousePos = ImVec2((from.x + to.x) / 2, (from.y + to.y) / 2);
            frame();
            io.MousePos = to;
            io.KeysDown[41] = cancel;
            frame();
            io.MouseDown[0] = io.KeysDown[41] = false;
            frame();
            frame();
        };
        auto check = [&](bool passed, const char *label) {
            if (!passed) std::printf("  FAIL: %s\n", label);
            ok &= passed;
        };
        reset();
        drag(rim, emission);
        check(mat->graph()->graph.outputs[1] == 1 && history.size() == 1, "replace from output");
        reset();
        drag(base, rim);
        check(mat->graph()->graph.outputs[0] == 1 && history.size() == 1, "connect from empty input");
        const auto both = mat->graph();
        drag(point(510, 64), point(510, 44)); // drag the input labels, replacing an occupied socket
        check(mat->graph()->graph.outputs[0] == 2 && mat->graph()->graph.outputs[1] == 0 &&
              history.size() == 2 && history.undo() && mat->graph() == both, "move to occupied input and undo");
        reset();
        drag(emission, rim);
        check(mat->graph()->graph.outputs[1] == 1 && history.size() == 1, "replace from connected input");
        reset();
        drag(a, b);
        check(mat->graph()->graph.nodes[1].inputs[0] == 0 && mat->graph()->graph.nodes[1].inputs[1] == 1,
              "move node input without panning");
        reset();
        drag(wire, base);
        check(mat->graph()->graph.outputs[0] == 2 && mat->graph()->graph.outputs[1] == 0 &&
              history.size() == 1 && history.undo() && mat->graph() == original && history.redo() &&
              mat->graph()->graph.outputs[0] == 2, "move wire in one undo step");
        reset();
        drag(wire, rim);
        check(mat->graph()->graph.outputs[1] == 1 && history.size() == 1, "change wire source");
        reset();
        click(wire, 1);
        check(!mat->usesGraph() && history.size() == 1, "disconnect wire");
        reset();
        drag(wire, a);
        check(mat->graph() == original && !history.isDirty(), "reject cycle without disconnecting");
        drag(wire, point(400, 115));
        drag(emission, base, true);
        check(mat->graph() == original && !history.isDirty(), "cancel blank drop and Escape");
        click(emission, 1);
        check(!mat->usesGraph() && history.size() == 1, "disconnect input after canceled drag");
        drag(expression, emission);
        check(mat->usesGraph() && mat->graph()->graph.outputs == original->graph.outputs &&
              history.size() == 2, "reconnect input");
        reset();
        drag(expression, base);
        click(emission, 1);
        check(mat->graph()->graph.outputs[0] == 2 && mat->graph()->graph.outputs[1] == 0,
              "disconnect only one branch of a shared output");
        reset();
        io.MousePos = emission;
        io.MouseWheel = -10.f;
        frame(); // zoom around Emission until the input hit areas overlap
        click(emission, 1);
        check(!mat->usesGraph() && history.size() == 1, "closest port at small zoom");
        std::printf("Material graph UI (%s+A): %s\n", mac_shortcuts ? "Cmd" : "Ctrl", ok ? "PASS" : "FAIL");
        ok &= exercisePipeline();
        ok &= exerciseSurfaceFx();
        ImGui::DestroyContext();
        return ok;
    }
}

int main()
{
    bool ok = exercise(true);
    return exercise(false) && ok ? 0 : 1;
}
