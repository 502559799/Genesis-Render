/*
 * Genesis Render Editor - Standalone 3D Editor Camera & Constant-Screen-Size Gizmo
 *
 * Strictly isolated from scene entities: switching between 3D / 2D / Game
 * never mutates any `CameraComponent` in `ECS::World`.  Gizmo handles maintain
 * constant pixel size (~94px) and write world-space edits back into local TRS
 * through `inverse(parentWorld)`.
 */
#ifndef __GENESIS_EDITOR_UI_GIZMO_3D_HPP__
#define __GENESIS_EDITOR_UI_GIZMO_3D_HPP__

#include "editor/core/editor_meta.hpp"
#include "editor/core/selection_manager.hpp"
#include "editor/core/undo_redo_manager.hpp"
#include "imgui.h"

#include <string>
#include <vector>

namespace Genesis
{
    namespace Editor
    {
        enum class GizmoMode : uint32_t
        {
            Select = 0,
            Translate,
            Rotate,
            Scale
        };

        enum class GizmoSpace : uint32_t
        {
            World = 0,
            Local
        };

        enum class GizmoHandle : int
        {
            None = -1,
            AxisX = 0,
            AxisY = 1,
            AxisZ = 2,
            PlaneYZ = 3,
            PlaneXZ = 4,
            PlaneXY = 5,
            ViewCenter = 6 // View-plane translate / screen-ring rotate / uniform scale
        };

        struct GizmoSettings
        {
            GizmoMode mode = GizmoMode::Translate;
            GizmoSpace space = GizmoSpace::World;
            bool snap_enabled = false;
            float translate_snap = 0.25f;
            float rotate_snap_deg = 15.0f;
            float scale_snap = 0.1f;
        };

        class EditorCamera3D
        {
        public:
            Math::Vec3 target = Math::Vec3(0.0f, 1.2f, 0.0f);
            float distance = 9.0f;
            float yaw_deg = 26.0f;
            float pitch_deg = 20.0f;
            float fov_deg = 55.0f;
            float near_plane = 0.05f;
            float far_plane = 500.0f;
            bool orthographic = false;
            float ortho_size = 6.0f;

            Math::Vec3 position() const;
            Math::Quat rotation() const;
            Math::Vec3 forward() const;
            Math::Vec3 right() const;
            Math::Vec3 up() const;

            Math::Mat4 viewMatrix() const;
            Math::Mat4 projectionMatrix(float aspect, bool depth_zero_to_one) const;
            Math::Mat4 viewProjection(float aspect, bool depth_zero_to_one) const;

            // Screen <-> World helpers (`vp_pos` & `vp_size` are the exact 3D viewport rect!)
            Math::Ray screenRay(ImVec2 mouse_pos, ImVec2 vp_pos, ImVec2 vp_size, bool depth_zero_to_one) const;
            bool projectToScreen(const Math::Vec3 &world_pt, ImVec2 vp_pos, ImVec2 vp_size,
                                 bool depth_zero_to_one, ImVec2 &out_screen) const;
            float worldUnitsPerPixel(const Math::Vec3 &world_pt, float vp_height) const;

            void focusPoint(const Math::Vec3 &center, float radius = 2.5f);
            void snapPresetView(int preset); // 1=Front, -1=Back, 3=Right, -3=Left, 7=Top, -7=Bottom
        };

        class Gizmo3DController
        {
        public:
            bool isDragging() const { return dragging_; }
            GizmoHandle hoveredHandle() const { return hovered_; }
            GizmoHandle activeHandle() const { return active_; }
            const std::string &dragReadout() const { return readout_; }

            // Processes hover, click-drag, Esc/RMB cancel, and commits a single
            // UndoRedo closure on mouse release.  Draws crisp antialiased Gizmo
            // handles onto `dl` (clipped to the viewport).
            bool updateAndDraw(ImDrawList *dl,
                               ImVec2 vp_pos,
                               ImVec2 vp_size,
                               bool vp_hovered,
                               bool depth_zero_to_one,
                               const EditorCamera3D &camera,
                               const GizmoSettings &settings,
                               ECS::World &world,
                               const SelectionManager &selection,
                               UndoRedoManager &undo_redo);

            void cancelDrag(ECS::World &world);

        private:
            struct SavedNodeTransform
            {
                uint64_t uid = 0;
                Math::Vec3 local_pos;
                Math::Quat local_rot;
                Math::Vec3 local_scale;
                Math::Vec3 world_pos;
                Math::Quat world_rot;
                Math::Vec3 world_scale;
            };

            bool dragging_ = false;
            GizmoMode drag_mode_ = GizmoMode::Translate;
            GizmoHandle hovered_ = GizmoHandle::None;
            GizmoHandle active_ = GizmoHandle::None;

            Math::Vec3 pivot_start_ = Math::Vec3(0.0f);
            Math::Quat basis_rot_ = Math::Quat::identity();
            Math::Vec3 drag_plane_normal_ = Math::Vec3(0.0f, 1.0f, 0.0f);
            Math::Vec3 drag_hit_start_ = Math::Vec3(0.0f);
            ImVec2 mouse_start_{0.0f, 0.0f};
            float start_angle_rad_ = 0.0f;
            std::vector<SavedNodeTransform> saved_nodes_;
            std::string readout_;
        };

    } // namespace Editor
} // namespace Genesis

#endif /* __GENESIS_EDITOR_UI_GIZMO_3D_HPP__ */
