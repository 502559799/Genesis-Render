/*
 * Genesis Render Editor - Godot 4 Style 2D CanvasItem Viewport with Rulers & 2D Gizmo
 */
#ifndef __GENESIS_EDITOR_UI_VIEWPORT_2D_HPP__
#define __GENESIS_EDITOR_UI_VIEWPORT_2D_HPP__

#include "editor/core/selection_manager.hpp"
#include "editor/core/undo_redo_manager.hpp"
#include "editor/ui/gizmo_3d.hpp"
#include "engine/engine.hpp"
#include "imgui.h"

#include <unordered_map>

namespace Genesis
{
    namespace Editor
    {
        class Viewport2D
        {
        public:
            void initialize(Engine *engine, SelectionManager *selection, UndoRedoManager *undo_redo);
            void shutdown();

            void draw(ImVec2 avail_size, const GizmoSettings &gizmo_settings);
            void resetView();
            void focusSelection();

            Math::Vec2 pan = Math::Vec2(60.0f, 48.0f);
            Math::Vec2 designSize{1280, 720};
            float zoom = 0.85f;
            int cameraFitFrames = 0;
            bool showGrid = true;
            bool showRulers = true;
            float pixelSnap = 8.0f;

        private:
            ImVec2 canvasToScreen(Math::Vec2 pt, ImVec2 origin) const;
            Math::Vec2 screenToCanvas(ImVec2 scr, ImVec2 origin) const;
            RHI::RHITexture *resolvePreviewTexture(const std::string &path);

            Engine *engine_ = nullptr;
            SelectionManager *selection_ = nullptr;
            UndoRedoManager *undo_redo_ = nullptr;

            std::unordered_map<std::string, RHI::RHITexture *> preview_textures_;

            // 2D Gizmo / Marquee interaction state
            enum class DragKind
            {
                None = 0,
                MoveFree,
                MoveX,
                MoveY,
                Rotate,
                ResizeCorner,
                Marquee
            };
            DragKind drag_kind_ = DragKind::None;
            uint64_t drag_uid_ = 0;
            CanvasSource drag_source_ = CanvasSource::CanvasItem;
            ImVec2 drag_mouse_start_{0.0f, 0.0f};
            CanvasTransform2D before_;
            struct CellEdit { int x, y; uint16_t before, after; };
            std::vector<CellEdit> stroke_;
            uint64_t paint_uid_ = 0;
            int last_x_ = -1, last_y_ = -1, paint_id_ = 0;
        };

    } // namespace Editor
} // namespace Genesis

#endif /* __GENESIS_EDITOR_UI_VIEWPORT_2D_HPP__ */
