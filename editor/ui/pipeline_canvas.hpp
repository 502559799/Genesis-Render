#pragma once

#include "editor/ui/graph_canvas.hpp"
#include "renderer/pipeline_graph.hpp"

namespace Genesis::Render { struct PassPreview; }

namespace Genesis::Editor
{
    struct PipelineCanvas
    {
        ImVec2 pan{30.f, 30.f};
        float zoom = 1.f;
        uint32_t selected = 0;
        bool fit = true;

        // Returns the output to inspect when the user right-clicks a pin.
        GraphCanvas::Port draw(Render::PipelineGraph &graph, ImVec2 size,
                               const std::vector<Render::PassPreview> &previews, bool thumbnails,
                               std::string &error);
    private:
        uint32_t dragging_ = 0;
        GraphCanvas::Port wire_;
        bool panning_ = false;
        int last_frame_ = -1;
    };
}
