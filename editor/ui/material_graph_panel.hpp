#pragma once

#include "editor/core/selection_manager.hpp"
#include "editor/ui/graph_canvas.hpp"
#include "editor/core/undo_redo_manager.hpp"
#include "renderer/material_graph.hpp"
#include "renderer/material.hpp"

namespace Genesis
{
    class Engine;
    namespace Render { class RenderSystem; }
}

namespace Genesis::Editor
{
    class MaterialGraphPanel
    {
    public:
        void draw(Engine &engine, SelectionManager &selection, UndoRedoManager &undo);
        static bool edit(const Render::MaterialPtr &material, const Render::MaterialGraph *next,
                         UndoRedoManager &undo, const char *label, std::string &error, bool gesture = false);

        // Also usable in a material inspector without a scene selection.
        void drawMaterial(const Render::MaterialPtr &material, UndoRedoManager &undo, Render::RenderSystem *render = nullptr);

    private:
        void select(const Render::MaterialNode *node);
        void canvas(Render::MaterialGraph &graph, const Render::MaterialPtr &material, UndoRedoManager &undo);

        std::weak_ptr<Render::Material> target_;
        std::weak_ptr<const Render::MaterialProgram> displayed_;
        Render::MaterialProgramPtr clipboard_;
        std::string error_;
        char expression_[Render::MaterialGraph::max_expression + 1]{};
        using Port = GraphCanvas::Port; // node -1 is Surface
        Port wire_;
        int selected_ = 0, dragging_ = 0;
        bool panning_ = false;
        float zoom_ = 1.f, pan_x_ = 0.f, pan_y_ = 0.f;
        float last_width_ = 0.f, last_height_ = 0.f;
        Math::Vec2 drag_delta_{0.f, 0.f};
        bool fit_ = true, preview_ = false;
    };
}
