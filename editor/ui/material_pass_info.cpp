#include "editor/ui/material_pass_info.hpp"
#include "renderer/material_graph.hpp"
#include "renderer/render_system.hpp"
#include "imgui.h"
#include <cstdio>

namespace Genesis::Editor
{
    using namespace Render;

    MaterialPassInfo materialPassInfo(const Material &mat, ShadingMode fallback, uint32_t layers)
    {
        const auto shading = mat.effectiveShading(fallback);
        const bool transparent = mat.isTransparent(fallback);
        if (!(layers & (transparent ? SceneTransparent : SceneOpaque)))
            return {shading, false, 0, transparent ? "Transparent layer excluded" : "Opaque layer excluded"};
        if (!mat.graph()) return {shading, true, 0, "No graph"};
        if (!mat.graph()->graph.enabled) return {shading, true, 0, "Graph disabled"};
        if (shading == MaterialShading::Cloth || shading == MaterialShading::Subsurface || shading == MaterialShading::SurfaceFx)
            return {shading, true, 0, "This model bypasses material graphs"};
        unsigned mask = 0;
        for (int i = 0; i < 4; ++i)
            if (mat.graph()->graph.outputs[i]) mask |= 1u << i;
        if (!mask) return {shading, true, 0, "No Surface connections"};
        if (shading == MaterialShading::Unlit) mask &= 3u;
        return {shading, true, mask, mask ? nullptr : "Only unused Unlit outputs are connected"};
    }

    BloomRoute materialBloomRoute(const PipelineGraph &pg, uint32_t scene)
    {
        // Propagate colour provenance in topological order. A depth-only path
        // (e.g. SSAO) or a separate scene feeding Bloom cannot light this mesh.
        std::vector<bool> color(pg.nodes().size());
        auto result = BloomRoute::Missing;
        for (auto id : pg.compiledOrder())
        {
            const auto &n = pg.nodes()[pg.compiledIndex(id)];
            bool carries = id == scene;
            for (const auto &link : pg.links())
            {
                if (link.to_node != id || link.from_slot != 0) continue;
                const auto from = pg.compiledIndex(link.from_node);
                if (from < 0 || !color[from]) continue;
                const auto &src = pg.nodes()[from];
                if (src.kind == GraphNodeKind::Bloom)
                {
                    if (n.kind == GraphNodeKind::HdrComposite && link.to_slot == 2)
                    {
                        if (src.params.z > 0 && n.params.y > 0) return BloomRoute::Composited;
                        result = BloomRoute::ZeroWeight;
                    }
                }
                else carries = true;
            }
            color[pg.compiledIndex(id)] = carries;
            if (carries && n.kind == GraphNodeKind::Bloom && result == BloomRoute::Missing)
                result = BloomRoute::Uncomposited;
        }
        return result;
    }

    namespace
    {
        const char *label(MaterialShading model)
        {
            switch (model)
            {
            case MaterialShading::CookTorrance: return "PBR";
            case MaterialShading::BlinnPhong: return "Blinn-Phong";
            case MaterialShading::Unlit: return "Unlit";
            case MaterialShading::Cloth: return "Cloth";
            case MaterialShading::SurfaceFx: return "Surface FX";
            case MaterialShading::Subsurface: return "Subsurface";
            default: return "Renderer Default";
            }
        }

        void describe(const Material &mat, ShadingMode fallback, uint32_t layers, BloomRoute bloom)
        {
            const auto info = materialPassInfo(mat, fallback, layers);
            const auto source = mat.shading == MaterialShading::Default ? "inherited" : "material override";
            ImGui::Text("%s  /  %s  /  %s", label(info.shading), source, mat.isTransparent(fallback) ? "Transparent" : "Opaque");
            if (info.reason) ImGui::TextWrapped("%s", info.reason);
            if (info.included && mat.usesGraph())
            {
                constexpr const char *ports[] = {"Base Color", "Emission", "Roughness", "Metallic"};
                for (int i = 0; i < 4; ++i)
                {
                    if (i >= 2 && info.shading == MaterialShading::Unlit)
                        ImGui::TextDisabled("%s   Ignored by Unlit", ports[i]);
                    else if (info.outputs & (1u << i))
                        ImGui::TextColored({.39f,.89f,.74f,1}, "%s   Node #%d", ports[i], mat.graph()->graph.outputs[i]);
                    else ImGui::TextDisabled("%s   Material / texture", ports[i]);
                }
                if (info.outputs & 2u)
                {
                    switch (bloom)
                    {
                    case BloomRoute::Composited: ImGui::TextWrapped("Bloom connected. Check the bright threshold and exposure."); break;
                    case BloomRoute::ZeroWeight: ImGui::TextWrapped("Bloom intensity or composite weight is zero."); break;
                    case BloomRoute::Uncomposited: ImGui::TextWrapped("Bloom is live without an HDR Composite connection."); break;
                    case BloomRoute::Missing: ImGui::TextWrapped("Surface emission only. Enable FrameGraph Bloom or connect HDR Color to Bloom and Bloom Glow to HDR Composite."); break;
                    }
                }
            }
        }
    }

    void drawMaterialPassInfo(const Material &mat, const RenderSystem &render)
    {
        const auto &s = render.settings();
        const auto &pg = render.pipelineGraph();
        const bool custom = s.pipeline_mode == PipelineMode::Custom;
        const bool visual = !custom && s.use_pipeline_graph;
        const bool fallback = !render.stats().pipeline_fallback.empty();
        const GraphNode *scene = nullptr;
        int passes = 0;
        if (visual && !fallback && !pg.isDirty())
            for (const auto &n : pg.nodes())
                if (n.live && n.kind == GraphNodeKind::ScenePass) { ++passes; scene = &n; }
        const auto info = materialPassInfo(mat, scene ? scene->sceneShading() : s.shading_mode,
                                         scene ? scene->scene_layers : AllSceneLayers);
        const char *summary = custom ? "Custom" : fallback ? "Forward fallback" :
            visual && pg.isDirty() ? "Pending" : passes > 1 ? "Multiple passes" :
            visual && !passes ? "No Scene Geometry" : !info.included ? "Layer off" :
            !info.outputs ? "Bypassed" : label(info.shading);
        ImGui::PushID(&mat);
        char caption[80];
        std::snprintf(caption, sizeof(caption), "Pass details  /  %s", summary);
        if (ImGui::SmallButton(caption)) ImGui::OpenPopup("Pass details");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Pass details\nEffective shading, active outputs and Bloom");
        if (ImGui::BeginPopup("Pass details"))
        {
            ImGui::PushTextWrapPos(390.f);
            ImGui::Text("Game  /  %s", custom ? "Custom buffers" : fallback ? "Forward fallback" :
                        visual ? "Visual graph" : s.framegraph ? "FrameGraph" : "Forward");
            ImGui::Separator();
            if (fallback) ImGui::TextWrapped("%s", render.stats().pipeline_fallback.c_str());
            if (custom) ImGui::TextWrapped("Custom commands choose which meshes and effects run.");
            else if (visual && !fallback)
            {
                if (pg.isDirty()) ImGui::TextWrapped("Waiting for the graph to compile.");
                else if (!passes) ImGui::TextWrapped("No live Scene Geometry pass. Check connections, Enabled and Solo.");
                for (auto id : pg.compiledOrder())
                {
                    if (pg.isDirty()) break;
                    const auto &n = pg.nodes()[pg.compiledIndex(id)];
                    if (n.kind == GraphNodeKind::HybridTrace)
                        ImGui::TextWrapped("Hybrid Ray Query uses base parameters and skips graph expressions.");
                    if (n.kind != GraphNodeKind::ScenePass) continue;
                    ImGui::Text("#%u   %s", n.id, n.title.c_str());
                    describe(mat, n.sceneShading(), n.scene_layers, materialBloomRoute(pg, id));
                    ImGui::Separator();
                }
                ImGui::TextWrapped("The 3D editing camera uses %s before post effects.", label(mat.effectiveShading(s.shading_mode)));
            }
            else
            {
                const bool bloom = !fallback && s.framegraph && s.fg_bloom;
                describe(mat, s.shading_mode, AllSceneLayers, !bloom ? BloomRoute::Missing :
                         s.bloom_intensity > 0 ? BloomRoute::Composited : BloomRoute::ZeroWeight);
            }
            if (mat.graph()) ImGui::TextDisabled("%d/%d compiled ops", mat.graph()->count, GS_GRAPH_LIMIT);
            ImGui::PopTextWrapPos();
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
}
