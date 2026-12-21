/*
 * Genesis Render Editor - Godot 4 Style 2D CanvasItem Viewport with Rulers & 2D Gizmo
 */
#include "editor/ui/viewport_2d.hpp"
#include "editor/ui/editor_theme.hpp"
#include "game/world_2d.hpp"
#include "game/ui_layout.hpp"

#include "animation/animation_system.hpp"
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
            CanvasItem2D item;
            if (readCanvasItem2D(engine_->world(), e, item, CanvasSource::CanvasItem, designSize))
            {
                pan = Math::Vec2(240.0f, 180.0f) - item.transform.position * zoom;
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

            if (cameraFitFrames > 0 && canvas_size.x > 80 && canvas_size.y > 80)
            {
                --cameraFitFrames;
                auto &world = engine_->world();
                const auto view = Game::cameraView(world, designSize, Game::activeCamera2D(world), true);
                zoom = std::clamp(std::min((canvas_size.x - 48) / view.extent.x,
                                           (canvas_size.y - 48) / view.extent.y), 0.12f, 8.f);
                pan = Math::Vec2(24, 24) - view.origin * zoom;
            }
            auto worldTexture = [&](const std::string &path) -> RHI::RHITexture * {
                return path.empty() ? nullptr : engine_->render().scene().textures().acquirePath(path, false).texture;
            };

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

            // Grid and project design frame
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
                const ImVec2 f1 = canvasToScreen(designSize, canvas_pos);
                dl->AddRect(f0, f1, IM_COL32(110, 155, 215, 120), 0.0f, 0, 1.5f);
                char caption[64];
                std::snprintf(caption, sizeof(caption), "%.0f x %.0f HUD Frame", designSize.x, designSize.y);
                dl->AddText(ImVec2(f0.x + 6.0f, f0.y - 18.0f), IM_COL32(130, 170, 220, 170), caption);
            }

            // Collect & Z-sort 2D CanvasItems
            ECS::World &world = engine_->world();
            if (Game::hasUICanvas(world)) Game::computeUILayout(world, designSize);
            struct DrawItem2D
            {
                ECS::Entity entity;
                const EditorMetaComponent *meta;
                CanvasItem2D canvas;
                Animation::AnimationSystem::MediaPreview frame;
                ImVec2 quad[4];
                int paint_order = 0;
            };
            std::vector<DrawItem2D> items;
            std::unordered_map<ECS::EntityId, int> ui_order;
            {
                const auto order = Game::collectUIPaintOrder(world);
                for (size_t i = 0; i < order.size(); ++i) ui_order[order[i].id] = int(i);
            }
            for (ECS::Entity e : world.entities())
            {
                CanvasItem2D canvas;
                if (!readCanvasItem2D(world, e, canvas, CanvasSource::CanvasItem, designSize)) continue;
                if (canvas.source == CanvasSource::Video && world.hasComponent<ECS::SpriteAnimationComponent>(e))
                {
                    CanvasItem2D sprite;
                    if (readCanvasItem2D(world, e, sprite, CanvasSource::Sprite))
                        items.push_back({e, metaOf(world, e), sprite, {}, {}, 0});
                }
                const int po = ui_order.count(e.id) ? ui_order[e.id] : 0;
                items.push_back({e, metaOf(world, e), canvas, {}, {}, po});
            }
            std::stable_sort(items.begin(), items.end(), [](const DrawItem2D &a, const DrawItem2D &b) {
                if (a.canvas.source == CanvasSource::UILayout && b.canvas.source == CanvasSource::UILayout)
                    return a.paint_order < b.paint_order;
                return a.canvas.z_index < b.canvas.z_index;
            });

            const DrawItem2D *primary = nullptr;
            const DrawItem2D *dragged = nullptr;
            for (auto &it : items)
            {
                const auto &m = *it.meta;
                const auto &canvas = it.canvas;
                const bool media = canvas.source == CanvasSource::Video || canvas.source == CanvasSource::Sprite;
                if (selection_->primaryUid() == m.uid) primary = &it;
                if (drag_uid_ == m.uid && drag_source_ == canvas.source) dragged = &it;

                // Borrow submitted frames for this draw only. Never cache, re-upload or
                // destroy them as if they were static editor-owned canvas textures.
                auto &frame = it.frame;
                if (media)
                {
                    if (!engine_->hasAnimation() || !engine_->animation().mediaPreview(
                            world, it.entity, frame, canvas.source == CanvasSource::Video))
                        frame = {};
                }
                else if (m.kind == EditorNodeKind::Sprite2D)
                    frame.texture = resolvePreviewTexture(m.canvas_texture);

                const auto &t = canvas.transform;
                const Math::Vec2 extent = canvas.extent(frame.aspect);
                const float w = extent.x;
                const float h = extent.y;
                const float cx = t.position.x + w * 0.5f;
                const float cy = t.position.y + h * 0.5f;
                const float rad = Math::toRadians(t.rotation_degrees);
                const float cs = std::cos(rad);
                const float sn = std::sin(rad);
                const Math::Vec2 corners[4] = {
                    Math::Vec2(-w * 0.5f, -h * 0.5f),
                    Math::Vec2( w * 0.5f, -h * 0.5f),
                    Math::Vec2( w * 0.5f,  h * 0.5f),
                    Math::Vec2(-w * 0.5f,  h * 0.5f),
                };
                auto &q = it.quad;
                for (int i = 0; i < 4; ++i)
                {
                    const Math::Vec2 r(cx + corners[i].x * cs - corners[i].y * sn,
                                       cy + corners[i].x * sn + corners[i].y * cs);
                    q[i] = canvasToScreen(r, canvas_pos);
                }

                const auto &color = canvas.tint;
                const ImU32 tint = ImGui::ColorConvertFloat4ToU32(
                    ImVec4(color.r, color.g, color.b, color.a));

                if (canvas.source == CanvasSource::TileMap)
                {
                    const auto &map = *world.getComponent<ECS::TileMapComponent>(it.entity);
                    auto *tex = worldTexture(map.texture);
                    const auto lo = screenToCanvas(canvas_pos, canvas_pos);
                    const auto hi = lo + Math::Vec2(canvas_size.x, canvas_size.y) / zoom;
                    const float side = map.tile_size * zoom;
                    map.visit(lo, hi, [&](int x, int y, uint16_t id) {
                        const auto p = canvasToScreen(map.origin(x, y), canvas_pos);
                        const ImVec2 end(p.x + side, p.y + side);
                        if (!tex) dl->AddRectFilled(p, end, tint);
                        else
                        {
                            Math::Vec2 a, b;
                            map.uv(id, a, b);
                            const Math::Vec2 inset(0.5f / tex->width(), 0.5f / tex->height());
                            a += inset; b -= inset;
                            dl->AddImage((ImTextureID)tex, p, end, {a.x, a.y}, {b.x, b.y}, tint);
                        }
                    });
                    dl->AddRect(q[0], q[2], IM_COL32(100, 195, 180, 130));
                    if (selection_->primaryUid() == m.uid && side >= 8)
                    {
                        for (int x = std::max(0, int((lo.x - map.position.x) / map.tile_size)); x <= map.columns; ++x)
                        {
                            const auto p = canvasToScreen(map.origin(x, 0), canvas_pos);
                            if (p.x > canvas_pos.x + canvas_size.x) break;
                            dl->AddLine(p, {p.x, q[2].y}, IM_COL32(110, 225, 210, 65));
                        }
                        for (int y = std::max(0, int((lo.y - map.position.y) / map.tile_size)); y <= map.rows; ++y)
                        {
                            const auto p = canvasToScreen(map.origin(0, y), canvas_pos);
                            if (p.y > canvas_pos.y + canvas_size.y) break;
                            dl->AddLine(p, {q[2].x, p.y}, IM_COL32(110, 225, 210, 65));
                        }
                    }
                }
                else if (canvas.source == CanvasSource::Camera2D)
                {
                    dl->AddRect(q[0], q[2], IM_COL32(255, 202, 90, 220), 0, 0, 2);
                    dl->AddText({q[0].x + 6, q[0].y + 5}, IM_COL32(255, 202, 90, 255), "Camera2D  /  16:9");
                }
                else if (canvas.source == CanvasSource::Physics2D)
                {
                    const auto &body = *world.getComponent<ECS::Body2DComponent>(it.entity);
                    if (auto *tex = worldTexture(body.texture))
                        dl->AddImage((ImTextureID)tex, q[0], q[2], {0, 0}, {1, 1}, tint);
                    else dl->AddRectFilled(q[0], q[2], tint);
                    dl->AddRect(q[0], q[2], body.sensor ? IM_COL32(255, 193, 78, 220) : IM_COL32(116, 250, 182, 210));
                }
                else if (canvas.source == CanvasSource::UILayout)
                {
                    const auto &uil = *world.getComponent<ECS::UILayoutComponent>(it.entity);
                    if (uil.clip_rect.z > 0.5f && uil.clip_rect.w > 0.5f)
                    {
                        const ImVec2 cmin = canvasToScreen({uil.clip_rect.x, uil.clip_rect.y}, canvas_pos);
                        const ImVec2 cmax = canvasToScreen({uil.clip_rect.x + uil.clip_rect.z,
                                                            uil.clip_rect.y + uil.clip_rect.w}, canvas_pos);
                        dl->PushClipRect(cmin, cmax, true);
                        auto col32 = [](const Math::Color &c) {
                            return ImGui::ColorConvertFloat4ToU32(ImVec4(c.r, c.g, c.b, c.a));
                        };
                        if (const auto *uiw = world.getComponent<ECS::UIWidgetComponent>(it.entity))
                        {
                            const float fsz = std::max(8.0f, uiw->font_size * zoom);
                            auto drawCaption = [&](const std::string &text, Text::TextAlign align, float pad) {
                                if (text.empty()) return;
                                const float width = q[2].x - q[0].x, height = q[2].y - q[0].y;
                                auto *font = ImGui::GetFont();
                                const float measured = font->CalcTextSizeA(fsz, FLT_MAX, 0, text.c_str()).x;
                                const float available = width - 2 * pad * zoom;
                                float size = std::min(fsz, height - 4 * zoom);
                                if (measured > 0 && available > 0) size = std::min(size, fsz * available / measured);
                                if (size < 6 * zoom) return;
                                const float remaining = width - measured * size / fsz;
                                const float dx = align == Text::TextAlign::Center ? remaining * 0.5f :
                                                 align == Text::TextAlign::Right ? remaining - pad * zoom : pad * zoom;
                                dl->AddText(font, size, {q[0].x + dx, q[0].y + (height - size) * 0.5f},
                                            col32(uiw->text_color), text.c_str());
                            };
                            if (uiw->kind == ECS::UIWidgetKind::Panel || uiw->kind == ECS::UIWidgetKind::Button ||
                                uiw->kind == ECS::UIWidgetKind::TextInput)
                            {
                                dl->AddRectFilled(q[0], q[2], col32(uiw->bg_color));
                                if (uiw->border_width > 0.0f)
                                    dl->AddRect(q[0], q[2], col32(uiw->border_color), 0.0f, 0, std::max(1.0f, uiw->border_width * zoom));
                                if (uiw->kind == ECS::UIWidgetKind::Button)
                                    drawCaption(uiw->text, Text::TextAlign::Center, 8);
                                else if (uiw->kind == ECS::UIWidgetKind::TextInput)
                                    drawCaption(uiw->text.empty() ? uiw->placeholder : uiw->text, Text::TextAlign::Left, 10);
                            }
                            else if (uiw->kind == ECS::UIWidgetKind::Label)
                            {
                                drawCaption(uiw->text, uiw->align, 4);
                            }
                            else if (uiw->kind == ECS::UIWidgetKind::Image)
                            {
                                if (auto *tex = worldTexture(uiw->texture))
                                    dl->AddImage((ImTextureID)tex, q[0], q[2], {uiw->uv_min.x, uiw->uv_min.y},
                                                 {uiw->uv_max.x, uiw->uv_max.y}, col32(uiw->text_color));
                                else dl->AddRectFilled(q[0], q[2], col32(uiw->bg_color));
                            }
                            else if (uiw->kind == ECS::UIWidgetKind::ProgressBar)
                            {
                                const float ratio = uiw->max_value > uiw->min_value
                                                        ? std::clamp((uiw->value - uiw->min_value) / (uiw->max_value - uiw->min_value), 0.f, 1.f)
                                                        : 0.f;
                                dl->AddRectFilled(q[0], q[2], col32(uiw->bg_color));
                                dl->AddRectFilled(q[0], ImVec2(q[0].x + (q[2].x - q[0].x) * ratio, q[2].y), col32(uiw->accent_color));
                                dl->AddRect(q[0], q[2], col32(uiw->border_color));
                            }
                            else if (uiw->kind == ECS::UIWidgetKind::Toggle)
                            {
                                const float sh = std::clamp((q[2].y - q[0].y) * 0.58f, 10.f, 22.f);
                                const ImVec2 s0(q[0].x + 6 * zoom, q[0].y + (q[2].y - q[0].y - sh) * 0.5f);
                                const ImVec2 s1(s0.x + sh * 1.85f, s0.y + sh);
                                dl->AddRectFilled(s0, s1, col32(uiw->checked ? uiw->accent_color : uiw->bg_color));
                                dl->AddRect(s0, s1, col32(uiw->border_color));
                                dl->AddText(ImGui::GetFont(), fsz, ImVec2(s1.x + 8 * zoom, q[0].y + (q[2].y - q[0].y - fsz) * 0.5f),
                                            col32(uiw->text_color), uiw->text.c_str());
                            }
                            else if (uiw->kind == ECS::UIWidgetKind::Slider)
                            {
                                const float ratio = uiw->max_value > uiw->min_value
                                                        ? std::clamp((uiw->value - uiw->min_value) / (uiw->max_value - uiw->min_value), 0.f, 1.f)
                                                        : 0.f;
                                const float ty = q[2].y - 10 * zoom;
                                dl->AddRectFilled(ImVec2(q[0].x + 8 * zoom, ty - 3 * zoom), ImVec2(q[2].x - 8 * zoom, ty + 3 * zoom),
                                                  IM_COL32(40, 50, 70, 230));
                                const float fx = q[0].x + 8 * zoom + (q[2].x - q[0].x - 16 * zoom) * ratio;
                                dl->AddRectFilled(ImVec2(q[0].x + 8 * zoom, ty - 3 * zoom), ImVec2(fx, ty + 3 * zoom),
                                                  col32(uiw->accent_color));
                                if (!uiw->text.empty())
                                    dl->AddText(ImGui::GetFont(), std::min(fsz, 14 * zoom), ImVec2(q[0].x + 8 * zoom, q[0].y + 2 * zoom),
                                                col32(uiw->text_color), uiw->text.c_str());
                            }
                        }
                        else
                        {
                            dl->AddRect(q[0], q[2], IM_COL32(95, 195, 255, 140));
                        }
                        dl->PopClipRect();
                    }
                }
                else if (media || m.kind == EditorNodeKind::Sprite2D)
                {
                    if (frame.texture)
                    {
                        const auto &a = frame.uv0;
                        const auto &b = frame.uv1;
                        dl->AddImageQuad((ImTextureID)frame.texture, q[0], q[1], q[2], q[3],
                                         ImVec2(a.x, a.y), ImVec2(b.x, a.y), ImVec2(b.x, b.y), ImVec2(a.x, b.y), tint);
                    }
                    else
                    {
                        if (!media) dl->AddQuadFilled(q[0], q[1], q[2], q[3], tint);
                        dl->AddQuad(q[0], q[1], q[2], q[3], IM_COL32(255, 255, 255, 90), 1.0f);
                    }
                }
                else if (m.kind == EditorNodeKind::ColorRect2D)
                {
                    dl->AddQuadFilled(q[0], q[1], q[2], q[3], tint);
                }
                else if (m.kind == EditorNodeKind::Label2D)
                {
                    const ImVec2 tp = canvasToScreen(t.position, canvas_pos);
                    dl->AddText(ImGui::GetFont(), std::max(8.0f, m.canvas_font_size * zoom), tp, tint, m.canvas_text.c_str());
                }
                else
                {
                    // Node2D / Audio2D crosshair
                    const ImVec2 cp = canvasToScreen(t.position, canvas_pos);
                    dl->AddCircle(cp, 7.0f, Theme::kNode2D, 12, 1.5f);
                }

                if (selection_->containsUid(m.uid))
                    dl->AddQuad(q[0], q[1], q[2], q[3], Theme::kGizmoActive, 2.0f);
            }

            // ---- 2D Gizmo handles on primary 2D selection -------------------
            bool gizmo_consumed = false;
            const bool snap_now = gizmo_settings.snap_enabled || io.KeyCtrl;
            auto beginDrag = [&](const DrawItem2D &item) {
                dragged = &item;
                drag_uid_ = item.meta->uid;
                drag_source_ = item.canvas.source;
                drag_mouse_start_ = io.MousePos;
                before_ = item.canvas.transform;
            };

            if (!paint_uid_ && primary && primary->canvas.source == CanvasSource::TileMap &&
                !primary->meta->locked && hovered && (io.KeyShift || io.KeyAlt) &&
                ImGui::IsMouseClicked(ImGuiMouseButton_Left) && drag_kind_ == DragKind::None)
            {
                paint_uid_ = primary->meta->uid;
                paint_id_ = io.KeyAlt ? 0 : primary->meta->tile_brush;
                last_x_ = -1;
                stroke_.clear();
            }
            if (paint_uid_)
            {
                gizmo_consumed = true;
                const auto e = findEntityByUid(world, paint_uid_);
                auto *map = world.getComponent<ECS::TileMapComponent>(e);
                const bool cancel = !map || !primary || primary->meta->uid != paint_uid_ ||
                                    primary->meta->locked || ImGui::IsKeyPressed(ImGuiKey_Escape);
                if (cancel || !ImGui::IsMouseDown(ImGuiMouseButton_Left))
                {
                    if (cancel && map)
                        for (auto i = stroke_.rbegin(); i != stroke_.rend(); ++i) map->set(i->x, i->y, i->before);
                    else if (!cancel && !stroke_.empty())
                    {
                        auto apply = [&world, uid = paint_uid_, cells = std::move(stroke_)](bool redo) {
                            auto *m = world.getComponent<ECS::TileMapComponent>(findEntityByUid(world, uid));
                            if (!m) return;
                            if (redo) for (auto &c : cells) m->set(c.x, c.y, c.after);
                            else for (auto i = cells.rbegin(); i != cells.rend(); ++i) m->set(i->x, i->y, i->before);
                        };
                        undo_redo_->push("Paint TileMap", [apply] { apply(false); }, [apply] { apply(true); });
                    }
                    paint_uid_ = 0;
                }
                else if (hovered)
                {
                    const auto cell = (screenToCanvas(io.MousePos, canvas_pos) - map->position) / float(map->tile_size);
                    const int x = int(std::floor(cell.x)), y = int(std::floor(cell.y));
                    if (x >= 0 && x < map->columns && y >= 0 && y < map->rows)
                    {
                        if (last_x_ < 0) { last_x_ = x; last_y_ = y; }
                        const int steps = std::max({1, std::abs(x - last_x_), std::abs(y - last_y_)});
                        for (int i = 1; i <= steps; ++i)
                        {
                            const int tx = last_x_ + int(std::round(float(x - last_x_) * i / steps));
                            const int ty = last_y_ + int(std::round(float(y - last_y_) * i / steps));
                            const auto old = map->tile(tx, ty);
                            if (old != paint_id_ && map->set(tx, ty, paint_id_))
                                stroke_.push_back({tx, ty, old, uint16_t(paint_id_)});
                        }
                        last_x_ = x;
                        last_y_ = y;
                    }
                    else last_x_ = -1;
                }
            }

            if (primary && !primary->meta->locked && !gizmo_consumed && primary->canvas.source != CanvasSource::Camera2D)
            {
                const bool rotate = primary->canvas.source != CanvasSource::Physics2D &&
                                    primary->canvas.source != CanvasSource::TileMap &&
                                    primary->canvas.source != CanvasSource::UILayout;
                const bool resize = primary->canvas.source != CanvasSource::TileMap;
                const auto &q = primary->quad;
                const ImVec2 center((q[0].x + q[2].x) * 0.5f, (q[0].y + q[2].y) * 0.5f);
                const ImVec2 x_end(center.x + 58.0f, center.y);
                const ImVec2 y_end(center.x, center.y + 58.0f);
                const ImVec2 rot_knob((q[0].x + q[1].x) * 0.5f, (q[0].y + q[1].y) * 0.5f - 24.0f);

                dl->AddLine(center, x_end, Theme::kAxisX, 2.4f);
                dl->AddCircleFilled(x_end, 4.5f, Theme::kAxisX, 10);
                dl->AddLine(center, y_end, Theme::kAxisY, 2.4f);
                dl->AddCircleFilled(y_end, 4.5f, Theme::kAxisY, 10);
                if (rotate)
                {
                    dl->AddLine(ImVec2((q[0].x + q[1].x) * 0.5f, (q[0].y + q[1].y) * 0.5f), rot_knob, Theme::kAccentBright, 1.6f);
                    dl->AddCircleFilled(rot_knob, 5.5f, Theme::kAccentBright, 12);
                }
                if (resize) dl->AddRectFilled(ImVec2(q[2].x - 5.0f, q[2].y - 5.0f), ImVec2(q[2].x + 5.0f, q[2].y + 5.0f), Theme::kGizmoActive);
                dl->AddCircleFilled(center, 5.5f, IM_COL32(255, 255, 255, 235), 12);

                if (drag_kind_ == DragKind::None && hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                {
                    const ImVec2 mp = io.MousePos;
                    if (rotate && std::hypot(mp.x - rot_knob.x, mp.y - rot_knob.y) <= 9.0f) drag_kind_ = DragKind::Rotate;
                    else if (resize && std::hypot(mp.x - q[2].x, mp.y - q[2].y) <= 9.0f) drag_kind_ = DragKind::ResizeCorner;
                    else if (std::hypot(mp.x - x_end.x, mp.y - x_end.y) <= 9.0f) drag_kind_ = DragKind::MoveX;
                    else if (std::hypot(mp.x - y_end.x, mp.y - y_end.y) <= 9.0f) drag_kind_ = DragKind::MoveY;
                    else if (std::hypot(mp.x - center.x, mp.y - center.y) <= 10.0f) drag_kind_ = DragKind::MoveFree;

                    if (drag_kind_ != DragKind::None)
                    {
                        beginDrag(*primary);
                        gizmo_consumed = true;
                    }
                }
            }

            if (drag_kind_ != DragKind::None && drag_kind_ != DragKind::Marquee)
            {
                gizmo_consumed = true;
                auto apply = [&world, uid = drag_uid_, source = drag_source_](const CanvasTransform2D &value) {
                    setCanvasTransform2D(world, findEntityByUid(world, uid), source, value);
                };
                if (!dragged || dragged->meta->locked || ImGui::IsKeyPressed(ImGuiKey_Escape) ||
                    ImGui::IsMouseClicked(ImGuiMouseButton_Right))
                {
                    apply(before_);
                    drag_kind_ = DragKind::None;
                }
                else if (ImGui::IsMouseDown(ImGuiMouseButton_Left))
                {
                    const Math::Vec2 d_canvas((io.MousePos.x - drag_mouse_start_.x) / zoom,
                                              (io.MousePos.y - drag_mouse_start_.y) / zoom);
                    auto snapPx = [&](float v) {
                        return (snap_now && pixelSnap > 0.5f) ? std::round(v / pixelSnap) * pixelSnap : v;
                    };
                    CanvasTransform2D next = before_;
                    if (drag_kind_ == DragKind::MoveFree)
                        next.position = {snapPx(before_.position.x + d_canvas.x), snapPx(before_.position.y + d_canvas.y)};
                    else if (drag_kind_ == DragKind::MoveX)
                        next.position.x = snapPx(before_.position.x + d_canvas.x);
                    else if (drag_kind_ == DragKind::MoveY)
                        next.position.y = snapPx(before_.position.y + d_canvas.y);
                    else if (drag_kind_ == DragKind::ResizeCorner &&
                             (drag_source_ == CanvasSource::CanvasItem || drag_source_ == CanvasSource::Physics2D ||
                              drag_source_ == CanvasSource::UILayout))
                    {
                        next.size.x = std::max(8.0f, snapPx(before_.size.x + d_canvas.x));
                        next.size.y = std::max(8.0f, snapPx(before_.size.y + d_canvas.y));
                    }
                    else if (drag_kind_ == DragKind::ResizeCorner)
                    {
                        // Project onto the rotated diagonal, keeping the opposite corner fixed.
                        const auto extent = dragged->canvas.extent(dragged->frame.aspect);
                        const Math::Vec2 unit(1.f, extent.y / extent.x);
                        const float angle = Math::toRadians(before_.rotation_degrees);
                        const float cs = std::cos(angle), sn = std::sin(angle);
                        const Math::Vec2 diagonal(cs - sn * unit.y, sn + cs * unit.y);
                        const float dw = Math::dot(d_canvas, diagonal) / Math::dot(diagonal, diagonal);
                        next.size.x = std::max(1.f, snapPx(before_.size.x + dw));
                        next.position += (diagonal - unit) * ((next.size.x - before_.size.x) * 0.5f);
                    }
                    else if (drag_kind_ == DragKind::Rotate)
                    {
                        float deg = before_.rotation_degrees + (io.MousePos.x - drag_mouse_start_.x) * 0.6f;
                        if (snap_now) deg = std::round(deg / 15.0f) * 15.0f;
                        next.rotation_degrees = deg;
                    }
                    if (d_canvas == Math::Vec2{}) next = before_;
                    setCanvasTransform2D(world, dragged->entity, drag_source_, next);
                }
                else
                {
                    const auto after = dragged->canvas.transform;
                    if (!(after.position == before_.position && after.size == before_.size &&
                          after.rotation_degrees == before_.rotation_degrees))
                    {
                        undo_redo_->push("Transform 2D CanvasItem",
                            [apply, before = before_]() { apply(before); },
                            [apply, after]() { apply(after); });
                    }
                    drag_kind_ = DragKind::None;
                }
            }

            // Click selection & Marquee box selection
            if (!gizmo_consumed && hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
            {
                const DrawItem2D *hit = nullptr;
                for (auto it = items.rbegin(); it != items.rend(); ++it)
                {
                    if (it->meta->locked || it->canvas.source == CanvasSource::Camera2D) continue;
                    // Project the pointer onto both edges of the actual rotated quad.
                    const auto &q = it->quad;
                    const Math::Vec2 p(io.MousePos.x - q[0].x, io.MousePos.y - q[0].y);
                    auto onEdge = [&](ImVec2 end) {
                        const Math::Vec2 edge(end.x - q[0].x, end.y - q[0].y);
                        const float projection = Math::dot(p, edge);
                        const float length = Math::length(edge);
                        const float min_size = it->canvas.source == CanvasSource::CanvasItem ? 16.f * zoom : 0.f;
                        return length > 0 && projection >= 0 && projection <= length * std::max(length, min_size);
                    };
                    if (onEdge(q[1]) && onEdge(q[3]))
                    {
                        hit = &*it;
                        break;
                    }
                }
                if (hit)
                {
                    selection_->selectEntity(world, hit->entity, io.KeyShift || io.KeySuper || io.KeyCtrl);
                    if (selection_->containsUid(hit->meta->uid))
                    {
                        drag_kind_ = DragKind::MoveFree;
                        beginDrag(*hit);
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
                        const Math::Vec2 p = it.canvas.transform.position;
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
