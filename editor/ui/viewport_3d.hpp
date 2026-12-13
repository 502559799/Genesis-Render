/*
 * Genesis Render Editor - 3D Offscreen HDR->LDR Viewport & Game Camera Preview
 */
#ifndef __GENESIS_EDITOR_UI_VIEWPORT_3D_HPP__
#define __GENESIS_EDITOR_UI_VIEWPORT_3D_HPP__

#include "editor/core/selection_manager.hpp"
#include "editor/core/undo_redo_manager.hpp"
#include "editor/ui/gizmo_3d.hpp"
#include "engine/engine.hpp"
#include "renderer/command_buffer.hpp"
#include "renderer/render_texture.hpp"

#include <functional>
#include <string>

namespace Genesis
{
    namespace Editor
    {
        class Viewport3D
        {
        public:
            void initialize(Engine *engine, SelectionManager *selection, UndoRedoManager *undo_redo);
            void shutdown();

            void clearPreviewCommands()
            {
                if (offscreen_cb_) offscreen_cb_->clear();
                pending_w_ = pending_h_ = 0;
            }
            void draw(ImVec2 avail_size, bool game_preview_mode);

            EditorCamera3D &camera() { return camera_; }
            const EditorCamera3D &camera() const { return camera_; }

            GizmoSettings &gizmoSettings() { return gizmo_settings_; }
            const GizmoSettings &gizmoSettings() const { return gizmo_settings_; }

            bool showGrid = true;
            bool showGizmos = true;
            bool showHelpers = true;
            bool showStatsOverlay = true;

            void focusSelection();
            uint32_t lastWidth() const { return rt_w_; }
            uint32_t lastHeight() const { return rt_h_; }
            const Render::RenderTexturePtr &ldrTarget() const { return ldr_rt_; }

            // Optional callback invoked when a `.glb/.gltf/.obj` or `.scene.json`
            // payload is dropped from `FileSystemDock` onto the 3D viewport.
            std::function<void(const std::string &vpath, const Math::Vec3 &drop_world_pos)> onAssetDropped;

        private:
            void ensureRenderTargets(uint32_t pixel_w, uint32_t pixel_h, bool game_preview_mode);
            void recordOffscreenScene(uint32_t pixel_w, uint32_t pixel_h);
            void drawWorldGrid(Render::CommandBuffer &cb, float vp_height);
            void drawSpatialHelpers(Render::CommandBuffer &cb, float vp_height);
            void handleCameraNavigation(ImVec2 vp_pos, ImVec2 vp_size, bool hovered, bool active);
            void pickSceneAt(ImVec2 mouse_pos, ImVec2 vp_pos, ImVec2 vp_size, bool additive);
            void drawOrientationGizmo(ImDrawList *dl, ImVec2 vp_pos, ImVec2 vp_size);
            void drawTopLeftHud(ImDrawList *dl, ImVec2 vp_pos, ImVec2 vp_size, bool game_preview_mode);

            Engine *engine_ = nullptr;
            SelectionManager *selection_ = nullptr;
            UndoRedoManager *undo_redo_ = nullptr;

            EditorCamera3D camera_;
            GizmoSettings gizmo_settings_;
            Gizmo3DController gizmo_ctrl_;

            Render::RenderTexturePtr hdr_rt_;
            Render::RenderTexturePtr ldr_rt_;
            Render::CommandBufferPtr offscreen_cb_;
            uint32_t rt_w_ = 0;
            uint32_t rt_h_ = 0;
            uint32_t pending_w_ = 0;
            uint32_t pending_h_ = 0;

            bool nav_orbiting_ = false;
            bool nav_panning_ = false;
            bool nav_flying_ = false;
            ImVec2 press_mouse_{0.0f, 0.0f};
            bool left_pressed_in_vp_ = false;
        };

    } // namespace Editor
} // namespace Genesis

#endif /* __GENESIS_EDITOR_UI_VIEWPORT_3D_HPP__ */
