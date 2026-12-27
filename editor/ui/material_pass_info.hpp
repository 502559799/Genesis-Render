#pragma once

#include "renderer/material.hpp"
#include "renderer/pipeline_graph.hpp"

namespace Genesis::Render { class RenderSystem; }

namespace Genesis::Editor
{
    struct MaterialPassInfo
    {
        Render::MaterialShading shading;
        bool included;
        unsigned outputs; // active Surface inputs, in graph order
        const char *reason;
    };

    enum class BloomRoute { Missing, Uncomposited, ZeroWeight, Composited };

    MaterialPassInfo materialPassInfo(const Render::Material &mat, Render::ShadingMode fallback,
                                      uint32_t layers = Render::AllSceneLayers);
    BloomRoute materialBloomRoute(const Render::PipelineGraph &graph, uint32_t scene);

    // Same read-only diagnostics for Inspector and the graph toolbar.
    void drawMaterialPassInfo(const Render::Material &mat, const Render::RenderSystem &render);
}
