/*
 * Genesis Render Editor - Standalone 3D Editor Camera & Constant-Screen-Size Gizmo
 */
#include "editor/ui/gizmo_3d.hpp"
#include "editor/ui/editor_theme.hpp"
#include "renderer/render_system.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace Genesis
{
    namespace Editor
    {
        namespace
        {
            float distPointSegment2D(ImVec2 p, ImVec2 a, ImVec2 b)
            {
                const float vx = b.x - a.x;
                const float vy = b.y - a.y;
                const float wx = p.x - a.x;
                const float wy = p.y - a.y;
                const float len2 = vx * vx + vy * vy;
                float t = len2 > 1e-5f ? (wx * vx + wy * vy) / len2 : 0.0f;
                t = std::clamp(t, 0.0f, 1.0f);
                const float dx = p.x - (a.x + t * vx);
                const float dy = p.y - (a.y + t * vy);
                return std::sqrt(dx * dx + dy * dy);
            }

            bool intersectRayPlane(const Math::Ray &ray, const Math::Vec3 &plane_origin,
                                   const Math::Vec3 &plane_normal, Math::Vec3 &out_hit)
            {
                const float denom = Math::dot(ray.direction, plane_normal);
                if (std::fabs(denom) < 1e-5f) return false;
                const float t = Math::dot(plane_origin - ray.origin, plane_normal) / denom;
                if (t < 0.0f) return false;
                out_hit = ray.origin + ray.direction * t;
                return true;
            }

            float snapStep(float value, float step)
            {
                if (step <= 1e-5f) return value;
                return std::round(value / step) * step;
            }

            ImU32 handleColor(GizmoHandle h, bool active, bool hovered)
            {
                if (active) return Theme::kGizmoActive;
                if (hovered) return IM_COL32(255, 240, 150, 255);
                switch (h)
                {
                case GizmoHandle::AxisX:
                case GizmoHandle::PlaneYZ: return Theme::kAxisX;
                case GizmoHandle::AxisY:
                case GizmoHandle::PlaneXZ: return Theme::kAxisY;
                case GizmoHandle::AxisZ:
                case GizmoHandle::PlaneXY: return Theme::kAxisZ;
                default: return IM_COL32(232, 238, 246, 235);
                }
            }

            Math::Vec3 basisAxis(const Math::Quat &rot, int axis_idx)
            {
                const Math::Mat4 m = Math::Mat4::fromQuat(rot);
                if (axis_idx == 0) return Math::normalize(m.xAxis());
                if (axis_idx == 1) return Math::normalize(m.yAxis());
                return Math::normalize(m.zAxis());
            }

            Math::Vec3 bestAxisDragPlaneNormal(const Math::Vec3 &axis_dir, const Math::Vec3 &cam_fwd)
            {
                Math::Vec3 side = Math::cross(axis_dir, cam_fwd);
                if (Math::lengthSquared(side) < 1e-5f)
                    side = Math::cross(axis_dir, Math::Vec3(0.0f, 1.0f, 0.0f));
                if (Math::lengthSquared(side) < 1e-5f)
                    side = Math::cross(axis_dir, Math::Vec3(1.0f, 0.0f, 0.0f));
                return Math::normalize(Math::cross(side, axis_dir));
            }
        } // namespace

        //======================================================================
        // EditorCamera3D
        //======================================================================
        Math::Vec3 EditorCamera3D::position() const
        {
            const float yaw = Math::toRadians(yaw_deg);
            const float pitch = Math::toRadians(std::clamp(pitch_deg, -89.0f, 89.0f));
            const Math::Vec3 offset(
                std::cos(pitch) * std::sin(yaw),
                std::sin(pitch),
                std::cos(pitch) * std::cos(yaw));
            return target + offset * std::max(0.15f, distance);
        }

        Math::Quat EditorCamera3D::rotation() const
        {
            const Math::Vec3 pos = position();
            Math::Vec3 dir = target - pos;
            if (Math::lengthSquared(dir) < 1e-6f) dir = Math::Vec3(0.0f, 0.0f, -1.0f);
            return Math::Quat::lookRotation(Math::normalize(dir), Math::Vec3(0.0f, 1.0f, 0.0f));
        }

        Math::Vec3 EditorCamera3D::forward() const
        {
            return Math::normalize(target - position());
        }

        Math::Vec3 EditorCamera3D::right() const
        {
            return Math::normalize(Math::Mat4::fromQuat(rotation()).xAxis());
        }

        Math::Vec3 EditorCamera3D::up() const
        {
            return Math::normalize(Math::Mat4::fromQuat(rotation()).yAxis());
        }

        Math::Mat4 EditorCamera3D::viewMatrix() const
        {
            Render::CameraState cs;
            cs.position = position();
            cs.rotation = rotation();
            cs.fov_degrees = fov_deg;
            cs.near_plane = near_plane;
            cs.far_plane = far_plane;
            cs.orthographic = orthographic;
            cs.ortho_size = ortho_size;
            cs.update();
            return cs.view;
        }

        Math::Mat4 EditorCamera3D::projectionMatrix(float aspect, bool depth_zero_to_one) const
        {
            Render::CameraState cs;
            cs.position = position();
            cs.rotation = rotation();
            cs.fov_degrees = fov_deg;
            cs.near_plane = near_plane;
            cs.far_plane = far_plane;
            cs.aspect = std::max(0.05f, aspect);
            cs.orthographic = orthographic;
            cs.ortho_size = ortho_size;
            cs.depth_zero_to_one = depth_zero_to_one;
            cs.update();
            return cs.projection;
        }

        Math::Mat4 EditorCamera3D::viewProjection(float aspect, bool depth_zero_to_one) const
        {
            return projectionMatrix(aspect, depth_zero_to_one) * viewMatrix();
        }

        Math::Ray EditorCamera3D::screenRay(ImVec2 mouse_pos, ImVec2 vp_pos, ImVec2 vp_size, bool depth_zero_to_one) const
        {
            const float w = std::max(1.0f, vp_size.x);
            const float h = std::max(1.0f, vp_size.y);
            Render::CameraState cs;
            cs.position = position();
            cs.rotation = rotation();
            cs.fov_degrees = fov_deg;
            cs.near_plane = near_plane;
            cs.far_plane = far_plane;
            cs.aspect = w / h;
            cs.orthographic = orthographic;
            cs.ortho_size = ortho_size;
            cs.depth_zero_to_one = depth_zero_to_one;
            cs.update();
            return cs.screenRay(mouse_pos.x - vp_pos.x, mouse_pos.y - vp_pos.y, w, h);
        }

        bool EditorCamera3D::projectToScreen(const Math::Vec3 &world_pt, ImVec2 vp_pos, ImVec2 vp_size,
                                             bool depth_zero_to_one, ImVec2 &out_screen) const
        {
            const float w = std::max(1.0f, vp_size.x);
            const float h = std::max(1.0f, vp_size.y);
            const Math::Mat4 vp = viewProjection(w / h, depth_zero_to_one);
            const Math::Vec4 clip = vp * Math::Vec4(world_pt.x, world_pt.y, world_pt.z, 1.0f);
            if (clip.w <= 1e-4f) return false;
            const float ndc_x = clip.x / clip.w;
            const float ndc_y = clip.y / clip.w;
            out_screen.x = vp_pos.x + (ndc_x * 0.5f + 0.5f) * w;
            out_screen.y = vp_pos.y + (0.5f - ndc_y * 0.5f) * h;
            return true;
        }

        float EditorCamera3D::worldUnitsPerPixel(const Math::Vec3 &world_pt, float vp_height) const
        {
            const float h = std::max(1.0f, vp_height);
            if (orthographic)
                return (ortho_size * 2.0f) / h;
            const float depth = std::max(0.25f, Math::dot(world_pt - position(), forward()));
            return (2.0f * depth * std::tan(Math::toRadians(fov_deg) * 0.5f)) / h;
        }

        void EditorCamera3D::focusPoint(const Math::Vec3 &center, float radius)
        {
            target = center;
            distance = std::clamp(radius * 2.6f, 1.5f, 120.0f);
            if (orthographic) ortho_size = std::clamp(radius * 1.4f, 0.5f, 80.0f);
        }

        void EditorCamera3D::snapPresetView(int preset)
        {
            switch (preset)
            {
            case 1:  yaw_deg = 0.0f;    pitch_deg = 0.0f;   break; // Front (+Z -> -Z)
            case -1: yaw_deg = 180.0f;  pitch_deg = 0.0f;   break; // Back
            case 3:  yaw_deg = 90.0f;   pitch_deg = 0.0f;   break; // Right
            case -3: yaw_deg = -90.0f;  pitch_deg = 0.0f;   break; // Left
            case 7:  yaw_deg = 0.0f;    pitch_deg = 89.0f;  break; // Top
            case -7: yaw_deg = 0.0f;    pitch_deg = -89.0f; break; // Bottom
            default: break;
            }
        }

        //======================================================================
        // Gizmo3DController
        //======================================================================
        void Gizmo3DController::cancelDrag(ECS::World &world)
        {
            if (!dragging_) return;
            for (const auto &st : saved_nodes_)
            {
                ECS::Entity e = findEntityByUid(world, st.uid);
                if (!e.valid()) continue;
                if (auto *t = world.getComponent<ECS::TransformComponent>(e))
                {
                    t->position = st.local_pos;
                    t->rotation = st.local_rot;
                    t->scale = st.local_scale;
                    t->local_dirty = true;
                }
            }
            dragging_ = false;
            active_ = GizmoHandle::None;
            readout_.clear();
        }

        bool Gizmo3DController::updateAndDraw(ImDrawList *dl,
                                              ImVec2 vp_pos,
                                              ImVec2 vp_size,
                                              bool vp_hovered,
                                              bool depth_zero_to_one,
                                              const EditorCamera3D &camera,
                                              const GizmoSettings &settings,
                                              ECS::World &world,
                                              const SelectionManager &selection,
                                              UndoRedoManager &undo_redo)
        {
            if (settings.mode == GizmoMode::Select || selection.empty())
            {
                if (dragging_) cancelDrag(world);
                hovered_ = GizmoHandle::None;
                return false;
            }

            ECS::Entity primary = selection.primaryEntity(world);
            if (!primary.valid()) return false;
            const auto *primary_meta = metaOf(world, primary);
            if (primary_meta && (primary_meta->locked || isNodeKind2D(primary_meta->kind)))
                return false;

            const Math::Mat4 primary_world = computeEntityWorldMatrix(world, primary);
            Math::Vec3 w_pos, w_scale;
            Math::Quat w_rot;
            decomposeTRS(primary_world, w_pos, w_rot, w_scale);

            ImVec2 origin_2d;
            if (!camera.projectToScreen(w_pos, vp_pos, vp_size, depth_zero_to_one, origin_2d))
                return false;

            const Math::Quat gizmo_basis = (settings.space == GizmoSpace::Local || settings.mode == GizmoMode::Scale)
                                               ? w_rot
                                               : Math::Quat::identity();
            const float gizmo_world_len = camera.worldUnitsPerPixel(w_pos, vp_size.y) * 94.0f;

            ImGuiIO &io = ImGui::GetIO();
            const ImVec2 mouse = io.MousePos;
            const bool snap_now = settings.snap_enabled || io.KeyCtrl;

            Math::Vec3 axes[3] = {
                basisAxis(gizmo_basis, 0),
                basisAxis(gizmo_basis, 1),
                basisAxis(gizmo_basis, 2),
            };
            ImVec2 axis_ends[3];
            bool axis_ok[3] = {false, false, false};
            for (int i = 0; i < 3; ++i)
            {
                axis_ok[i] = camera.projectToScreen(w_pos + axes[i] * gizmo_world_len,
                                                    vp_pos, vp_size, depth_zero_to_one, axis_ends[i]);
            }

            // ---- Hit testing (when not already dragging) --------------------
            if (!dragging_)
            {
                hovered_ = GizmoHandle::None;
                if (vp_hovered)
                {
                    const float center_dist = std::hypot(mouse.x - origin_2d.x, mouse.y - origin_2d.y);
                    if (settings.mode == GizmoMode::Translate || settings.mode == GizmoMode::Scale)
                    {
                        if (center_dist <= 11.0f)
                        {
                            hovered_ = GizmoHandle::ViewCenter;
                        }
                        else if (settings.mode == GizmoMode::Translate)
                        {
                            // Dual-axis plane quads (XY=5, XZ=4, YZ=3)
                            const int pairs[3][2] = {{1, 2}, {0, 2}, {0, 1}};
                            const GizmoHandle ph[3] = {GizmoHandle::PlaneYZ, GizmoHandle::PlaneXZ, GizmoHandle::PlaneXY};
                            for (int p = 0; p < 3; ++p)
                            {
                                const Math::Vec3 c_world = w_pos + (axes[pairs[p][0]] + axes[pairs[p][1]]) * (gizmo_world_len * 0.28f);
                                ImVec2 c_scr;
                                if (camera.projectToScreen(c_world, vp_pos, vp_size, depth_zero_to_one, c_scr) &&
                                    std::hypot(mouse.x - c_scr.x, mouse.y - c_scr.y) <= 10.0f)
                                {
                                    hovered_ = ph[p];
                                    break;
                                }
                            }
                        }
                        if (hovered_ == GizmoHandle::None)
                        {
                            float best = 10.5f;
                            for (int i = 0; i < 3; ++i)
                            {
                                if (!axis_ok[i]) continue;
                                const float d = distPointSegment2D(mouse, origin_2d, axis_ends[i]);
                                if (d < best) { best = d; hovered_ = (GizmoHandle)i; }
                            }
                        }
                    }
                    else if (settings.mode == GizmoMode::Rotate)
                    {
                        // Outer screen-space ring (radius ~106px) + 3 world rings
                        const float screen_ring_r = 104.0f;
                        if (std::fabs(center_dist - screen_ring_r) <= 8.5f)
                        {
                            hovered_ = GizmoHandle::ViewCenter;
                        }
                        else
                        {
                            float best = 9.5f;
                            for (int axis = 0; axis < 3; ++axis)
                            {
                                const Math::Vec3 u = axes[(axis + 1) % 3];
                                const Math::Vec3 v = axes[(axis + 2) % 3];
                                ImVec2 prev_pt;
                                bool has_prev = false;
                                for (int s = 0; s <= 36; ++s)
                                {
                                    const float a = ((float)s / 36.0f) * Math::TWO_PI;
                                    const Math::Vec3 wp = w_pos + (u * std::cos(a) + v * std::sin(a)) * gizmo_world_len;
                                    ImVec2 sp;
                                    if (camera.projectToScreen(wp, vp_pos, vp_size, depth_zero_to_one, sp))
                                    {
                                        if (has_prev)
                                        {
                                            const float d = distPointSegment2D(mouse, prev_pt, sp);
                                            if (d < best) { best = d; hovered_ = (GizmoHandle)axis; }
                                        }
                                        prev_pt = sp;
                                        has_prev = true;
                                    }
                                    else has_prev = false;
                                }
                            }
                        }
                    }
                }

                // Start drag
                if (hovered_ != GizmoHandle::None && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                {
                    dragging_ = true;
                    drag_mode_ = settings.mode;
                    active_ = hovered_;
                    pivot_start_ = w_pos;
                    basis_rot_ = gizmo_basis;
                    mouse_start_ = mouse;
                    readout_.clear();

                    saved_nodes_.clear();
                    for (ECS::Entity ent : selection.entities(world))
                    {
                        const auto *m = metaOf(world, ent);
                        const auto *lt = world.getComponent<ECS::TransformComponent>(ent);
                        if (!m || m->locked || !lt) continue;
                        SavedNodeTransform s;
                        s.uid = m->uid;
                        s.local_pos = lt->position;
                        s.local_rot = lt->rotation;
                        s.local_scale = lt->scale;
                        decomposeTRS(computeEntityWorldMatrix(world, ent), s.world_pos, s.world_rot, s.world_scale);
                        saved_nodes_.push_back(s);
                    }

                    const Math::Ray ray = camera.screenRay(mouse, vp_pos, vp_size, depth_zero_to_one);
                    if (active_ == GizmoHandle::AxisX || active_ == GizmoHandle::AxisY || active_ == GizmoHandle::AxisZ)
                        drag_plane_normal_ = bestAxisDragPlaneNormal(axes[(int)active_], camera.forward());
                    else if (active_ == GizmoHandle::PlaneYZ) drag_plane_normal_ = axes[0];
                    else if (active_ == GizmoHandle::PlaneXZ) drag_plane_normal_ = axes[1];
                    else if (active_ == GizmoHandle::PlaneXY) drag_plane_normal_ = axes[2];
                    else drag_plane_normal_ = -camera.forward();

                    if (!intersectRayPlane(ray, pivot_start_, drag_plane_normal_, drag_hit_start_))
                        drag_hit_start_ = pivot_start_;
                    start_angle_rad_ = std::atan2(mouse.y - origin_2d.y, mouse.x - origin_2d.x);
                }
            }
            else
            {
                // ---- Active drag update / cancel / commit -------------------
                if (ImGui::IsKeyPressed(ImGuiKey_Escape) || ImGui::IsMouseClicked(ImGuiMouseButton_Right))
                {
                    cancelDrag(world);
                }
                else if (ImGui::IsMouseDown(ImGuiMouseButton_Left))
                {
                    const Math::Ray ray = camera.screenRay(mouse, vp_pos, vp_size, depth_zero_to_one);
                    const Math::Vec3 b_axes[3] = {
                        basisAxis(basis_rot_, 0),
                        basisAxis(basis_rot_, 1),
                        basisAxis(basis_rot_, 2),
                    };

                    if (drag_mode_ == GizmoMode::Translate)
                    {
                        Math::Vec3 hit = drag_hit_start_;
                        intersectRayPlane(ray, pivot_start_, drag_plane_normal_, hit);
                        Math::Vec3 delta = hit - drag_hit_start_;
                        if (active_ == GizmoHandle::AxisX || active_ == GizmoHandle::AxisY || active_ == GizmoHandle::AxisZ)
                        {
                            const Math::Vec3 ax = b_axes[(int)active_];
                            float proj = Math::dot(delta, ax);
                            if (snap_now) proj = snapStep(proj, settings.translate_snap);
                            delta = ax * proj;
                        }
                        else if (snap_now)
                        {
                            delta.x = snapStep(delta.x, settings.translate_snap);
                            delta.y = snapStep(delta.y, settings.translate_snap);
                            delta.z = snapStep(delta.z, settings.translate_snap);
                        }

                        for (const auto &st : saved_nodes_)
                        {
                            ECS::Entity e = findEntityByUid(world, st.uid);
                            if (e.valid())
                                setEntityWorldTRS(world, e, st.world_pos + delta, st.world_rot, st.world_scale);
                        }
                        char buf[96];
                        std::snprintf(buf, sizeof(buf), "Translate  d(%.2f, %.2f, %.2f)", delta.x, delta.y, delta.z);
                        readout_ = buf;
                    }
                    else if (drag_mode_ == GizmoMode::Rotate)
                    {
                        const float cur_angle = std::atan2(mouse.y - origin_2d.y, mouse.x - origin_2d.x);
                        float diff = cur_angle - start_angle_rad_;
                        while (diff > Math::PI) diff -= Math::TWO_PI;
                        while (diff < -Math::PI) diff += Math::TWO_PI;

                        Math::Vec3 rot_axis = -camera.forward();
                        if (active_ == GizmoHandle::AxisX || active_ == GizmoHandle::AxisY || active_ == GizmoHandle::AxisZ)
                        {
                            rot_axis = b_axes[(int)active_];
                            if (Math::dot(rot_axis, camera.forward()) > 0.0f)
                                diff = -diff;
                        }
                        float deg = Math::toDegrees(diff);
                        if (snap_now) deg = snapStep(deg, settings.rotate_snap_deg);
                        const Math::Quat dq = Math::Quat::fromAxisAngle(rot_axis, Math::toRadians(deg));

                        for (const auto &st : saved_nodes_)
                        {
                            ECS::Entity e = findEntityByUid(world, st.uid);
                            if (!e.valid()) continue;
                            const Math::Vec3 rel = st.world_pos - pivot_start_;
                            const Math::Vec3 new_pos = pivot_start_ + dq.rotate(rel);
                            setEntityWorldTRS(world, e, new_pos, (dq * st.world_rot).normalized(), st.world_scale);
                        }
                        char buf[64];
                        std::snprintf(buf, sizeof(buf), "Rotate  %.1f deg", deg);
                        readout_ = buf;
                    }
                    else if (drag_mode_ == GizmoMode::Scale)
                    {
                        Math::Vec3 factor(1.0f, 1.0f, 1.0f);
                        if (active_ == GizmoHandle::ViewCenter)
                        {
                            float s = 1.0f + (mouse.x - mouse_start_.x - (mouse.y - mouse_start_.y)) * 0.008f;
                            if (snap_now) s = snapStep(s, settings.scale_snap);
                            s = std::max(0.01f, s);
                            factor = Math::Vec3(s, s, s);
                        }
                        else if ((int)active_ >= 0 && (int)active_ < 3)
                        {
                            const int idx = (int)active_;
                            ImVec2 dir2(axis_ends[idx].x - origin_2d.x, axis_ends[idx].y - origin_2d.y);
                            const float len = std::max(1.0f, std::hypot(dir2.x, dir2.y));
                            dir2.x /= len; dir2.y /= len;
                            const float pixels = (mouse.x - mouse_start_.x) * dir2.x + (mouse.y - mouse_start_.y) * dir2.y;
                            float s = 1.0f + pixels / 94.0f;
                            if (snap_now) s = snapStep(s, settings.scale_snap);
                            s = std::max(0.01f, s);
                            if (idx == 0) factor.x = s;
                            else if (idx == 1) factor.y = s;
                            else factor.z = s;
                        }

                        for (const auto &st : saved_nodes_)
                        {
                            ECS::Entity e = findEntityByUid(world, st.uid);
                            if (!e.valid()) continue;
                            Math::Vec3 ns(st.local_scale.x * factor.x, st.local_scale.y * factor.y, st.local_scale.z * factor.z);
                            if (auto *t = world.getComponent<ECS::TransformComponent>(e))
                            {
                                t->scale = ns;
                                t->local_dirty = true;
                            }
                        }
                        char buf[96];
                        std::snprintf(buf, sizeof(buf), "Scale  (%.2f, %.2f, %.2f)", factor.x, factor.y, factor.z);
                        readout_ = buf;
                    }
                }
                else
                {
                    // Commit gesture to UndoRedoManager if any node actually moved
                    struct NodeDelta
                    {
                        uint64_t uid;
                        Math::Vec3 b_pos, a_pos;
                        Math::Quat b_rot, a_rot;
                        Math::Vec3 b_scl, a_scl;
                    };
                    std::vector<NodeDelta> deltas;
                    for (const auto &st : saved_nodes_)
                    {
                        ECS::Entity e = findEntityByUid(world, st.uid);
                        const auto *lt = e.valid() ? world.getComponent<ECS::TransformComponent>(e) : nullptr;
                        if (!lt) continue;
                        const float diff = Math::lengthSquared(lt->position - st.local_pos) +
                                           Math::lengthSquared(lt->scale - st.local_scale) +
                                           std::fabs(1.0f - std::fabs(lt->rotation.x * st.local_rot.x +
                                                                      lt->rotation.y * st.local_rot.y +
                                                                      lt->rotation.z * st.local_rot.z +
                                                                      lt->rotation.w * st.local_rot.w));
                        if (diff > 1e-6f)
                        {
                            deltas.push_back({st.uid, st.local_pos, lt->position, st.local_rot, lt->rotation, st.local_scale, lt->scale});
                        }
                    }
                    if (!deltas.empty())
                    {
                        const std::string label = drag_mode_ == GizmoMode::Translate ? "Translate Node(s)"
                                                : drag_mode_ == GizmoMode::Rotate    ? "Rotate Node(s)"
                                                                                     : "Scale Node(s)";
                        ECS::World *w_ptr = &world;
                        undo_redo.push(
                            label,
                            [w_ptr, deltas]() {
                                for (const auto &d : deltas)
                                {
                                    ECS::Entity e = findEntityByUid(*w_ptr, d.uid);
                                    if (auto *t = e.valid() ? w_ptr->getComponent<ECS::TransformComponent>(e) : nullptr)
                                    {
                                        t->position = d.b_pos; t->rotation = d.b_rot; t->scale = d.b_scl;
                                        t->local_dirty = true;
                                    }
                                }
                            },
                            [w_ptr, deltas]() {
                                for (const auto &d : deltas)
                                {
                                    ECS::Entity e = findEntityByUid(*w_ptr, d.uid);
                                    if (auto *t = e.valid() ? w_ptr->getComponent<ECS::TransformComponent>(e) : nullptr)
                                    {
                                        t->position = d.a_pos; t->rotation = d.a_rot; t->scale = d.a_scl;
                                        t->local_dirty = true;
                                    }
                                }
                            });
                    }
                    dragging_ = false;
                    active_ = GizmoHandle::None;
                    readout_.clear();
                }
            }

            // ---- Render antialiased Gizmo overlay onto `dl` -----------------
            dl->PushClipRect(vp_pos, ImVec2(vp_pos.x + vp_size.x, vp_pos.y + vp_size.y), true);

            if (settings.mode == GizmoMode::Translate || settings.mode == GizmoMode::Scale)
            {
                if (settings.mode == GizmoMode::Translate)
                {
                    const int pairs[3][2] = {{1, 2}, {0, 2}, {0, 1}};
                    const GizmoHandle ph[3] = {GizmoHandle::PlaneYZ, GizmoHandle::PlaneXZ, GizmoHandle::PlaneXY};
                    for (int p = 0; p < 3; ++p)
                    {
                        ImVec2 q0 = origin_2d, q1, q2, q3;
                        const float s = gizmo_world_len * 0.34f;
                        if (camera.projectToScreen(w_pos + axes[pairs[p][0]] * s, vp_pos, vp_size, depth_zero_to_one, q1) &&
                            camera.projectToScreen(w_pos + (axes[pairs[p][0]] + axes[pairs[p][1]]) * s, vp_pos, vp_size, depth_zero_to_one, q2) &&
                            camera.projectToScreen(w_pos + axes[pairs[p][1]] * s, vp_pos, vp_size, depth_zero_to_one, q3))
                        {
                            const bool act = active_ == ph[p];
                            const bool hov = !dragging_ && hovered_ == ph[p];
                            ImU32 c = handleColor(ph[p], act, hov);
                            ImU32 fill = (c & 0x00FFFFFFu) | ((act || hov) ? 0x88000000u : 0x44000000u);
                            dl->AddQuadFilled(q0, q1, q2, q3, fill);
                            dl->AddQuad(q0, q1, q2, q3, c, 1.5f);
                        }
                    }
                }

                for (int i = 0; i < 3; ++i)
                {
                    if (!axis_ok[i]) continue;
                    const GizmoHandle h = (GizmoHandle)i;
                    const ImU32 col = handleColor(h, active_ == h, !dragging_ && hovered_ == h);
                    dl->AddLine(origin_2d, axis_ends[i], col, (active_ == h || hovered_ == h) ? 3.4f : 2.5f);

                    ImVec2 dir(axis_ends[i].x - origin_2d.x, axis_ends[i].y - origin_2d.y);
                    const float l = std::hypot(dir.x, dir.y);
                    if (l > 4.0f)
                    {
                        dir.x /= l; dir.y /= l;
                        ImVec2 perp(-dir.y, dir.x);
                        if (settings.mode == GizmoMode::Translate)
                        {
                            const ImVec2 tip(axis_ends[i].x + dir.x * 7.0f, axis_ends[i].y + dir.y * 7.0f);
                            const ImVec2 b1(axis_ends[i].x - dir.x * 6.0f + perp.x * 5.2f, axis_ends[i].y - dir.y * 6.0f + perp.y * 5.2f);
                            const ImVec2 b2(axis_ends[i].x - dir.x * 6.0f - perp.x * 5.2f, axis_ends[i].y - dir.y * 6.0f - perp.y * 5.2f);
                            dl->AddTriangleFilled(tip, b1, b2, col);
                        }
                        else
                        {
                            dl->AddRectFilled(ImVec2(axis_ends[i].x - 5.0f, axis_ends[i].y - 5.0f),
                                              ImVec2(axis_ends[i].x + 5.0f, axis_ends[i].y + 5.0f), col, 1.5f);
                        }
                    }
                }

                const ImU32 ccol = handleColor(GizmoHandle::ViewCenter,
                                               active_ == GizmoHandle::ViewCenter,
                                               !dragging_ && hovered_ == GizmoHandle::ViewCenter);
                if (settings.mode == GizmoMode::Translate)
                    dl->AddCircleFilled(origin_2d, 6.5f, ccol, 14);
                else
                    dl->AddRectFilled(ImVec2(origin_2d.x - 6.0f, origin_2d.y - 6.0f),
                                      ImVec2(origin_2d.x + 6.0f, origin_2d.y + 6.0f), ccol, 1.5f);
            }
            else if (settings.mode == GizmoMode::Rotate)
            {
                const ImU32 outer_col = handleColor(GizmoHandle::ViewCenter,
                                                    active_ == GizmoHandle::ViewCenter,
                                                    !dragging_ && hovered_ == GizmoHandle::ViewCenter);
                dl->AddCircle(origin_2d, 104.0f, outer_col, 48, (active_ == GizmoHandle::ViewCenter || hovered_ == GizmoHandle::ViewCenter) ? 2.8f : 1.6f);

                for (int axis = 0; axis < 3; ++axis)
                {
                    const GizmoHandle h = (GizmoHandle)axis;
                    const ImU32 col = handleColor(h, active_ == h, !dragging_ && hovered_ == h);
                    const float thick = (active_ == h || hovered_ == h) ? 3.2f : 2.1f;
                    const Math::Vec3 u = axes[(axis + 1) % 3];
                    const Math::Vec3 v = axes[(axis + 2) % 3];
                    ImVec2 prev_pt;
                    bool has_prev = false;
                    for (int s = 0; s <= 48; ++s)
                    {
                        const float a = ((float)s / 48.0f) * Math::TWO_PI;
                        const Math::Vec3 wp = w_pos + (u * std::cos(a) + v * std::sin(a)) * gizmo_world_len;
                        ImVec2 sp;
                        if (camera.projectToScreen(wp, vp_pos, vp_size, depth_zero_to_one, sp))
                        {
                            if (has_prev) dl->AddLine(prev_pt, sp, col, thick);
                            prev_pt = sp;
                            has_prev = true;
                        }
                        else has_prev = false;
                    }
                }
                dl->AddCircleFilled(origin_2d, 4.0f, IM_COL32(255, 255, 255, 210), 12);
            }

            if (dragging_ && !readout_.empty())
            {
                const ImVec2 tsz = ImGui::CalcTextSize(readout_.c_str());
                const ImVec2 box_min(origin_2d.x - tsz.x * 0.5f - 8.0f, origin_2d.y - 36.0f);
                const ImVec2 box_max(origin_2d.x + tsz.x * 0.5f + 8.0f, origin_2d.y - 16.0f);
                dl->AddRectFilled(box_min, box_max, IM_COL32(18, 21, 26, 225), 4.0f);
                dl->AddRect(box_min, box_max, Theme::kAccentBright, 4.0f);
                dl->AddText(ImVec2(box_min.x + 8.0f, box_min.y + 2.0f), Theme::kGizmoActive, readout_.c_str());
            }

            dl->PopClipRect();
            return dragging_ || hovered_ != GizmoHandle::None;
        }

    } // namespace Editor
} // namespace Genesis
