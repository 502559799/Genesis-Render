/*
 * Genesis Render Editor - Godot 4 Style 2D CanvasItem Viewport with Rulers & 2D Gizmo
 */
#include "editor/ui/viewport_2d.hpp"
#include "editor/ui/editor_theme.hpp"

#include "assets/asset_pipeline.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace Genesis
{
    namespace Editor
    {
        void Viewport2D::initialize(Engine *engine, SelectionManager *selection, UndoRedoManager *undo_redo)
        {
            engine_ = engine;
            selection_ = selection;
            undo_redo_ = undo_redo;
        }

        void Viewport2D::shutdown()
        {
            if (engine_ && engine_->device())
            {
                engine_->device()->waitIdle();
                for (auto &kv : preview_textures_)
                {
                    if (kv.second)
                    {
                        engine_->render().forgetTexture(kv.second);
                        engine_->device()->destroyTexture(kv.second);
                    }
                }
            }
            preview_textures_.clear();
            engine_ = nullptr;
        }

        void Viewport2D::resetView()
        {
            pan = Math::Vec2(60.0f, 48.0f);
            zoom = 0.85f;
        }

        void Viewport2D::focusSelection()
        {
            if (!engine_ || !selection_ || selection_->empty())
            {
                resetView();
                return;
            }
            ECS::Entity e = selection_->primaryEntity(engine_->world());
            const auto *m = metaOf(engine_->world(), e);
            if (m && isNodeKind2D(m->kind))
            {
                pan = Math::Vec2(240.0f - m->canvas_pos.x * zoom, 180.0f - m->canvas_pos.y * zoom);
            }
        }

        ImVec2 Viewport2D::canvasToScreen(Math::Vec2 pt, ImVec2 origin) const
        {
            return ImVec2(origin.x + pan.x + pt.x * zoom, origin.y + pan.y + pt.y * zoom);
        }

        Math::Vec2 Viewport2D::screenToCanvas(ImVec2 scr, ImVec2 origin) const
        {
            const float z = std::max(0.05f, zoom);
            return Math::Vec2((scr.x - origin.x - pan.x) / z, (scr.y - origin.y - pan.y) / z);
        }

        RHI::RHITexture *Viewport2D::resolvePreviewTexture(const std::string &path)
        {
            if (!engine_ || !engine_->device() || path.empty() || path.rfind("builtin:", 0) == 0)
                return nullptr;
            auto it = preview_textures_.find(path);
            if (it != preview_textures_.end()) return it->second;

            RHI::RHITexture *gpu_tex = nullptr;
            if (engine_->hasAssets())
                gpu_tex = engine_->assets().createGpuTexture(engine_->device(), path, "editor.2d.sprite");
            preview_textures_[path] = gpu_tex;
            return gpu_tex;
        }

        void Viewport2D::draw(ImVec2 avail_size, const GizmoSettings &gizmo_settings)
        {
            if (!engine_ || !selection_ || !undo_redo_) return;
            const ImVec2 full_size(std::max(80.0f, avail_size.x), std::max(80.0f, avail_size.y));
            const ImVec2 full_pos = ImGui::GetCursorScreenPos();
            const float ruler_w = showRulers ? 22.0f : 0.0f;
            const ImVec2 canvas_pos(full_pos.x + ruler_w, full_pos.y + ruler_w);
            const ImVec2 canvas_size(std::max(32.0f, full_size.x - ruler_w), std::max(32.0f, full_size.y - ruler_w));

            ImGui::InvisibleButton("##vp2d_surface", full_size,
                                   ImGuiButtonFlags_MouseButtonLeft |
                                       ImGuiButtonFlags_MouseButtonRight |
                                       ImGuiButtonFlags_MouseButtonMiddle);
            const bool hovered = ImGui::IsItemHovered();
            ImGuiIO &io = ImGui::GetIO();

            // Cursor-centric zoom & middle/right pan
            if (hovered && std::fabs(io.MouseWheel) > 1e-4f)
            {
                const Math::Vec2 before = screenToCanvas(io.MousePos, canvas_pos);
                zoom = std::clamp(zoom * std::pow(1.12f, io.MouseWheel), 0.12f, 8.0f);
                pan.x = io.MousePos.x - canvas_pos.x - before.x * zoom;
                pan.y = io.MousePos.y - canvas_pos.y - before.y * zoom;
            }
            if (hovered && (ImGui::IsMouseDragging(ImGuiMouseButton_Middle) || ImGui::IsMouseDragging(ImGuiMouseButton_Right)))
            {
                pan.x += io.MouseDelta.x;
                pan.y += io.MouseDelta.y;
            }

            ImDrawList *dl = ImGui::GetWindowDrawList();
            dl->AddRectFilled(full_pos, ImVec2(full_pos.x + full_size.x, full_pos.y + full_size.y), Theme::kBgViewport);
            dl->PushClipRect(canvas_pos, ImVec2(canvas_pos.x + canvas_size.x, canvas_pos.y + canvas_size.y), true);

            // Grid & 1280x720 design safe frame
            if (showGrid)
            {
                float step = 64.0f;
                if (zoom < 0.35f) step = 256.0f;
                else if (zoom > 2.2f) step = 16.0f;
                const Math::Vec2 tl = screenToCanvas(canvas_pos, canvas_pos);
                const Math::Vec2 br = screenToCanvas(ImVec2(canvas_pos.x + canvas_size.x, canvas_pos.y + canvas_size.y), canvas_pos);
                for (float gx = std::floor(tl.x / step) * step; gx <= br.x; gx += step)
                {
                    const ImVec2 p = canvasToScreen(Math::Vec2(gx, 0.0f), canvas_pos);
                    dl->AddLine(ImVec2(p.x, canvas_pos.y), ImVec2(p.x, canvas_pos.y + canvas_size.y),
                                std::fabs(gx) < 1e-3f ? Theme::kAxisY : IM_COL32(255, 255, 255, 16),
                                std::fabs(gx) < 1e-3f ? 1.6f : 1.0f);
                }
                for (float gy = std::floor(tl.y / step) * step; gy <= br.y; gy += step)
                {
                    const ImVec2 p = canvasToScreen(Math::Vec2(0.0f, gy), canvas_pos);
                    dl->AddLine(ImVec2(canvas_pos.x, p.y), ImVec2(canvas_pos.x + canvas_size.x, p.y),
                                std::fabs(gy) < 1e-3f ? Theme::kAxisX : IM_COL32(255, 255, 255, 16),
                                std::fabs(gy) < 1e-3f ? 1.6f : 1.0f);
                }
                const ImVec2 f0 = canvasToScreen(Math::Vec2(0.0f, 0.0f), canvas_pos);
                const ImVec2 f1 = canvasToScreen(Math::Vec2(1280.0f, 720.0f), canvas_pos);
                dl->AddRect(f0, f1, IM_COL32(110, 155, 215, 120), 0.0f, 0, 1.5f);
                dl->AddText(ImVec2(f0.x + 6.0f, f0.y - 18.0f), IM_COL32(130, 170, 220, 170), "1280 x 720 HUD Frame");
            }

            // Collect & Z-sort 2D CanvasItems
            ECS::World &world = engine_->world();
            struct DrawItem2D
            {
                ECS::Entity entity;
                EditorMetaComponent *meta;
            };
            std::vector<DrawItem2D> items;
            for (ECS::Entity e : world.entities())
            {
                auto *m = metaOf(world, e);
                if (!m || m->hidden_internal || !isNodeKind2D(m->kind) || !isVisibleInTree(world, e))
                    continue;
                items.push_back({e, m});
            }
            std::stable_sort(items.begin(), items.end(), [](const DrawItem2D &a, const DrawItem2D &b) {
                return a.meta->z_index < b.meta->z_index;
            });

            auto rotatedQuad = [&](const EditorMetaComponent &m, ImVec2 out_pts[4]) {
                const float w = std::max(4.0f, m.canvas_size.x * m.canvas_scale.x);
                const float h = std::max(4.0f, m.canvas_size.y * m.canvas_scale.y);
                const float cx = m.canvas_pos.x + w * 0.5f;
                const float cy = m.canvas_pos.y + h * 0.5f;
                const float rad = Math::toRadians(m.canvas_rot_deg);
                const float cs = std::cos(rad);
                const float sn = std::sin(rad);
                const Math::Vec2 corners[4] = {
                    Math::Vec2(-w * 0.5f, -h * 0.5f),
                    Math::Vec2( w * 0.5f, -h * 0.5f),
                    Math::Vec2( w * 0.5f,  h * 0.5f),
                    Math::Vec2(-w * 0.5f,  h * 0.5f),
                };
                for (int i = 0; i < 4; ++i)
                {
                    const Math::Vec2 r(cx + corners[i].x * cs - corners[i].y * sn,
                                       cy + corners[i].x * sn + corners[i].y * cs);
                    out_pts[i] = canvasToScreen(r, canvas_pos);
                }
            };

            for (const auto &it : items)
            {
                const EditorMetaComponent &m = *it.meta;
                ImVec2 q[4];
                rotatedQuad(m, q);
                const ImU32 tint = ImGui::ColorConvertFloat4ToU32(
                    ImVec4(m.canvas_color.r, m.canvas_color.g, m.canvas_color.b, m.canvas_color.a));

                if (m.kind == EditorNodeKind::ColorRect2D)
                {
                    dl->AddQuadFilled(q[0], q[1], q[2], q[3], tint);
                }
                else if (m.kind == EditorNodeKind::Sprite2D)
                {
                    if (RHI::RHITexture *tex = resolvePreviewTexture(m.canvas_texture))
                    {
                        dl->AddImageQuad((ImTextureID)tex, q[0], q[1], q[2], q[3],
                                         ImVec2(0, 0), ImVec2(1, 0), ImVec2(1, 1), ImVec2(0, 1), tint);
                    }
                    else
                    {
                        dl->AddQuadFilled(q[0], q[1], q[2], q[3], tint);
                        dl->AddQuad(q[0], q[1], q[2], q[3], IM_COL32(255, 255, 255, 90), 1.0f);
                    }
                }
                else if (m.kind == EditorNodeKind::Label2D)
                {
                    const ImVec2 tp = canvasToScreen(m.canvas_pos, canvas_pos);
                    dl->AddText(ImGui::GetFont(), std::max(8.0f, m.canvas_font_size * zoom), tp, tint, m.canvas_text.c_str());
                }
                else
                {
                    // Node2D / Audio2D crosshair
                    const ImVec2 cp = canvasToScreen(m.canvas_pos, canvas_pos);
                    dl->AddCircle(cp, 7.0f, Theme::kNode2D, 12, 1.5f);
                }

                if (selection_->containsEntity(world, it.entity))
                    dl->AddQuad(q[0], q[1], q[2], q[3], Theme::kGizmoActive, 2.0f);
            }

            // ---- 2D Gizmo handles on primary 2D selection -------------------
            ECS::Entity primary = selection_->primaryEntity(world);
            EditorMetaComponent *pm = metaOf(world, primary);
            bool gizmo_consumed = false;
            const bool snap_now = gizmo_settings.snap_enabled || io.KeyCtrl;

            if (pm && isNodeKind2D(pm->kind) && !pm->locked)
            {
                ImVec2 q[4];
                rotatedQuad(*pm, q);
                const ImVec2 center((q[0].x + q[2].x) * 0.5f, (q[0].y + q[2].y) * 0.5f);
                const ImVec2 x_end(center.x + 58.0f, center.y);
                const ImVec2 y_end(center.x, center.y + 58.0f);
                const ImVec2 rot_knob((q[0].x + q[1].x) * 0.5f, (q[0].y + q[1].y) * 0.5f - 24.0f);

                dl->AddLine(center, x_end, Theme::kAxisX, 2.4f);
                dl->AddCircleFilled(x_end, 4.5f, Theme::kAxisX, 10);
                dl->AddLine(center, y_end, Theme::kAxisY, 2.4f);
                dl->AddCircleFilled(y_end, 4.5f, Theme::kAxisY, 10);
                dl->AddLine(ImVec2((q[0].x + q[1].x) * 0.5f, (q[0].y + q[1].y) * 0.5f), rot_knob, Theme::kAccentBright, 1.6f);
                dl->AddCircleFilled(rot_knob, 5.5f, Theme::kAccentBright, 12);
                dl->AddRectFilled(ImVec2(q[2].x - 5.0f, q[2].y - 5.0f), ImVec2(q[2].x + 5.0f, q[2].y + 5.0f), Theme::kGizmoActive);
                dl->AddCircleFilled(center, 5.5f, IM_COL32(255, 255, 255, 235), 12);

                if (drag_kind_ == DragKind::None && hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                {
                    const ImVec2 mp = io.MousePos;
                    if (std::hypot(mp.x - rot_knob.x, mp.y - rot_knob.y) <= 9.0f) drag_kind_ = DragKind::Rotate;
                    else if (std::hypot(mp.x - q[2].x, mp.y - q[2].y) <= 9.0f) drag_kind_ = DragKind::ResizeCorner;
                    else if (std::hypot(mp.x - x_end.x, mp.y - x_end.y) <= 9.0f) drag_kind_ = DragKind::MoveX;
                    else if (std::hypot(mp.x - y_end.x, mp.y - y_end.y) <= 9.0f) drag_kind_ = DragKind::MoveY;
                    else if (std::hypot(mp.x - center.x, mp.y - center.y) <= 10.0f) drag_kind_ = DragKind::MoveFree;

                    if (drag_kind_ != DragKind::None)
                    {
                        drag_uid_ = pm->uid;
                        drag_mouse_start_ = mp;
                        before_pos_ = pm->canvas_pos;
                        before_rot_ = pm->canvas_rot_deg;
                        before_size_ = pm->canvas_size;
                        before_scale_ = pm->canvas_scale;
                        gizmo_consumed = true;
                    }
                }
            }

            if (drag_kind_ != DragKind::None && drag_kind_ != DragKind::Marquee)
            {
                gizmo_consumed = true;
                ECS::Entity de = findEntityByUid(world, drag_uid_);
                EditorMetaComponent *dm = metaOf(world, de);
                if (ImGui::IsKeyPressed(ImGuiKey_Escape) || ImGui::IsMouseClicked(ImGuiMouseButton_Right))
                {
                    if (dm)
                    {
                        dm->canvas_pos = before_pos_;
                        dm->canvas_rot_deg = before_rot_;
                        dm->canvas_size = before_size_;
                    }
                    drag_kind_ = DragKind::None;
                }
                else if (ImGui::IsMouseDown(ImGuiMouseButton_Left) && dm)
                {
                    const Math::Vec2 d_canvas((io.MousePos.x - drag_mouse_start_.x) / zoom,
                                              (io.MousePos.y - drag_mouse_start_.y) / zoom);
                    auto snapPx = [&](float v) {
                        return (snap_now && pixelSnap > 0.5f) ? std::round(v / pixelSnap) * pixelSnap : v;
                    };
                    if (drag_kind_ == DragKind::MoveFree)
                        dm->canvas_pos = Math::Vec2(snapPx(before_pos_.x + d_canvas.x), snapPx(before_pos_.y + d_canvas.y));
                    else if (drag_kind_ == DragKind::MoveX)
                        dm->canvas_pos.x = snapPx(before_pos_.x + d_canvas.x);
                    else if (drag_kind_ == DragKind::MoveY)
                        dm->canvas_pos.y = snapPx(before_pos_.y + d_canvas.y);
                    else if (drag_kind_ == DragKind::ResizeCorner)
                    {
                        dm->canvas_size.x = std::max(8.0f, snapPx(before_size_.x + d_canvas.x));
                        dm->canvas_size.y = std::max(8.0f, snapPx(before_size_.y + d_canvas.y));
                    }
                    else if (drag_kind_ == DragKind::Rotate)
                    {
                        float deg = before_rot_ + (io.MousePos.x - drag_mouse_start_.x) * 0.6f;
                        if (snap_now) deg = std::round(deg / 15.0f) * 15.0f;
                        dm->canvas_rot_deg = deg;
                    }
                }
                else
                {
                    if (dm)
                    {
                        const uint64_t uid = drag_uid_;
                        const Math::Vec2 bp = before_pos_, ap = dm->canvas_pos;
                        const float br = before_rot_, ar = dm->canvas_rot_deg;
                        const Math::Vec2 bs = before_size_, as = dm->canvas_size;
                        ECS::World *w_ptr = &world;
                        undo_redo_->push(
                            "Transform 2D CanvasItem",
                            [w_ptr, uid, bp, br, bs]() {
                                if (auto *m = metaOf(*w_ptr, findEntityByUid(*w_ptr, uid)))
                                { m->canvas_pos = bp; m->canvas_rot_deg = br; m->canvas_size = bs; }
                            },
                            [w_ptr, uid, ap, ar, as]() {
                                if (auto *m = metaOf(*w_ptr, findEntityByUid(*w_ptr, uid)))
                                { m->canvas_pos = ap; m->canvas_rot_deg = ar; m->canvas_size = as; }
                            });
                    }
                    drag_kind_ = DragKind::None;
                }
            }

            // Click selection & Marquee box selection
            if (!gizmo_consumed && hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
            {
                const Math::Vec2 cp = screenToCanvas(io.MousePos, canvas_pos);
                ECS::Entity hit = ECS::nullEntity();
                for (auto it = items.rbegin(); it != items.rend(); ++it)
                {
                    const auto &m = *it->meta;
                    if (m.locked) continue;
                    const float w = std::max(16.0f, m.canvas_size.x * m.canvas_scale.x);
                    const float h = std::max(16.0f, m.canvas_size.y * m.canvas_scale.y);
                    if (cp.x >= m.canvas_pos.x && cp.x <= m.canvas_pos.x + w &&
                        cp.y >= m.canvas_pos.y && cp.y <= m.canvas_pos.y + h)
                    {
                        hit = it->entity;
                        break;
                    }
                }
                if (hit.valid())
                {
                    selection_->selectEntity(world, hit, io.KeyShift || io.KeySuper || io.KeyCtrl);
                    if (auto *hm = metaOf(world, hit))
                    {
                        drag_kind_ = DragKind::MoveFree;
                        drag_uid_ = hm->uid;
                        drag_mouse_start_ = io.MousePos;
                        before_pos_ = hm->canvas_pos;
                        before_rot_ = hm->canvas_rot_deg;
                        before_size_ = hm->canvas_size;
                    }
                }
                else
                {
                    if (!io.KeyShift) selection_->clear();
                    drag_kind_ = DragKind::Marquee;
                    drag_mouse_start_ = io.MousePos;
                }
            }

            if (drag_kind_ == DragKind::Marquee)
            {
                const ImVec2 m0(std::min(drag_mouse_start_.x, io.MousePos.x), std::min(drag_mouse_start_.y, io.MousePos.y));
                const ImVec2 m1(std::max(drag_mouse_start_.x, io.MousePos.x), std::max(drag_mouse_start_.y, io.MousePos.y));
                dl->AddRectFilled(m0, m1, Theme::kSelection);
                dl->AddRect(m0, m1, Theme::kAccentBright, 0.0f, 0, 1.2f);
                if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
                {
                    const Math::Vec2 c0 = screenToCanvas(m0, canvas_pos);
                    const Math::Vec2 c1 = screenToCanvas(m1, canvas_pos);
                    for (const auto &it : items)
                    {
                        if (it.meta->locked) continue;
                        const Math::Vec2 p = it.meta->canvas_pos;
                        if (p.x >= c0.x && p.x <= c1.x && p.y >= c0.y && p.y <= c1.y)
                            selection_->addUid(it.meta->uid);
                    }
                    drag_kind_ = DragKind::None;
                }
            }

            dl->PopClipRect();

            // ---- Top & Left Rulers (Godot 2D Canvas style) ------------------
            if (showRulers)
            {
                dl->AddRectFilled(full_pos, ImVec2(full_pos.x + full_size.x, full_pos.y + ruler_w), Theme::kBgDarkest);
                dl->AddRectFilled(full_pos, ImVec2(full_pos.x + ruler_w, full_pos.y + full_size.y), Theme::kBgDarkest);
                dl->AddLine(ImVec2(canvas_pos.x, full_pos.y + ruler_w), ImVec2(full_pos.x + full_size.x, full_pos.y + ruler_w), Theme::kBorder);
                dl->AddLine(ImVec2(full_pos.x + ruler_w, canvas_pos.y), ImVec2(full_pos.x + ruler_w, full_pos.y + full_size.y), Theme::kBorder);

                float tick = 100.0f;
                if (zoom < 0.4f) tick = 400.0f;
                else if (zoom > 2.0f) tick = 50.0f;
                const Math::Vec2 tl = screenToCanvas(canvas_pos, canvas_pos);
                const Math::Vec2 br = screenToCanvas(ImVec2(canvas_pos.x + canvas_size.x, canvas_pos.y + canvas_size.y), canvas_pos);
                for (float x = std::floor(tl.x / tick) * tick; x <= br.x; x += tick)
                {
                    const float sx = canvasToScreen(Math::Vec2(x, 0.0f), canvas_pos).x;
                    if (sx < canvas_pos.x) continue;
                    dl->AddLine(ImVec2(sx, full_pos.y + ruler_w - 6.0f), ImVec2(sx, full_pos.y + ruler_w), Theme::kTextDim);
                    char b[24]; std::snprintf(b, sizeof(b), "%.0f", x);
                    dl->AddText(ImVec2(sx + 3.0f, full_pos.y + 3.0f), Theme::kTextDim, b);
                }
                for (float y = std::floor(tl.y / tick) * tick; y <= br.y; y += tick)
                {
                    const float sy = canvasToScreen(Math::Vec2(0.0f, y), canvas_pos).y;
                    if (sy < canvas_pos.y) continue;
                    dl->AddLine(ImVec2(full_pos.x + ruler_w - 6.0f, sy), ImVec2(full_pos.x + ruler_w, sy), Theme::kTextDim);
                }
                if (hovered)
                {
                    dl->AddLine(ImVec2(io.MousePos.x, full_pos.y), ImVec2(io.MousePos.x, full_pos.y + ruler_w), Theme::kAccentBright);
                    dl->AddLine(ImVec2(full_pos.x, io.MousePos.y), ImVec2(full_pos.x + ruler_w, io.MousePos.y), Theme::kAccentBright);
                }
            }
            dl->AddRect(full_pos, ImVec2(full_pos.x + full_size.x, full_pos.y + full_size.y), Theme::kBorder);
        }

    } // namespace Editor
} // namespace Genesis
