// Adapts the engine ray tracers to PipelineGraph image source nodes.
#pragma once

#include "renderer/hybrid_pipeline.hpp"
#include "renderer/render_scene.hpp"

namespace Genesis
{
    class Engine;
    struct GraphRaySources
    {
        explicit GraphRaySources(Engine &engine);
        ~GraphRaySources();
        void releaseUnused();

    private:
        struct HybridState;
        Engine &engine_;
        std::unordered_map<uint32_t, std::vector<std::unique_ptr<HybridState>>> hybrids_;
    };
}
