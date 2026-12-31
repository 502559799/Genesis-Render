/*
 * Genesis Render Editor - 3D Offscreen HDR->LDR Viewport & Game Camera Preview
 */
#include "editor/ui/viewport_3d.hpp"
#include "editor/ui/editor_theme.hpp"
#include "audio/audio_components.hpp"
#include "audio/audio_server.hpp"
#include "game/game_ui.hpp"
#include "game/world_2d.hpp"
#include "game/ui_layout.hpp"
#include "animation/skeleton.hpp"
#include "navigation/nav_components.hpp"
#include "navigation/navigation_system.hpp"

#include <SDL2/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace Genesis
{
    namespace Editor
    {
        namespace
        {
            bool rayAABB(const Math::Ray &ray, const Math::AABB &box, float &out_t)
            {
                if (!box.valid) return false;
                float tmin = 0.0f;
                float tmax = 1e30f;
                const float orig[3] = {ray.origin.x, ray.origin.y, ray.origin.z};
                const float dir[3] = {ray.direction.x, ray.direction.y, ray.direction.z};
                const float bmin[3] = {box.minPoint.x, box.minPoint.y, box.minPoint.z};
                const float bmax[3] = {box.maxPoint.x, box.maxPoint.y, box.maxPoint.z};

                for (int i = 0; i < 3; ++i)
                {
                    if (std::fabs(dir[i]) < 1e-7f)
                    {
                        if (orig[i] < bmin[i] || orig[i] > bmax[i]) return false;
                    }
                    else
                    {
                        float t1 = (bmin[i] - orig[i]) / dir[i];
                        float t2 = (bmax[i] - orig[i]) / dir[i];
                        if (t1 > t2) std::swap(t1, t2);
                        tmin = std::max(tmin, t1);
                        tmax = std::min(tmax, t2);
                        if (tmin > tmax) return false;
                    }
                }
                out_t = tmin;
                return true;
            }

            bool rayTriangleMoller(const Math::Ray &ray, const Math::Vec3 &a,
                                   const Math::Vec3 &b, const Math::Vec3 &c, float &out_t)
            {
                const Math::Vec3 e1 = b - a;
                const Math::Vec3 e2 = c - a;
                const Math::Vec3 p = Math::cross(ray.direction, e2);
                const float det = Math::dot(e1, p);
                if (std::fabs(det) < 1e-7f) return false;
                const float inv_det = 1.0f / det;
                const Math::Vec3 tvec = ray.origin - a;
                const float u = Math::dot(tvec, p) * inv_det;
                if (u < 0.0f || u > 1.0f) return false;
                const Math::Vec3 q = Math::cross(tvec, e1);
                const float v = Math::dot(ray.direction, q) * inv_det;
                if (v < 0.0f || u + v > 1.0f) return false;
                const float t = Math::dot(e2, q) * inv_det;
                if (t <= 1e-4f) return false;
                out_t = t;
                return true;
            }

            void drawWireCircle3D(Render::CommandBuffer &cb, const Math::Vec3 &center,
                                  const Math::Vec3 &u_axis, const Math::Vec3 &v_axis,
                                  float radius, const Math::Color &col, float thick, int segs = 28)
            {
                Math::Vec3 prev = center + u_axis * radius;
                for (int i = 1; i <= segs; ++i)
                {
                    const float a = ((float)i / (float)segs) * Math::TWO_PI;
                    const Math::Vec3 cur = center + (u_axis * std::cos(a) + v_axis * std::sin(a)) * radius;
                    cb.drawLine3D(prev, cur, col, thick);
                    prev = cur;
                }
            }
        } // namespace

        void Viewport3D::initialize(Engine *engine, SelectionManager *selection, UndoRedoManager *undo_redo)
        {
            engine_ = engine;
            selection_ = selection;
            undo_redo_ = undo_redo;
            if (engine_ && !offscreen_cb_)
            {
                offscreen_cb_ = std::make_shared<Render::CommandBuffer>("editor.viewport3d");
                engine_->render().setEditorViewCommands(offscreen_cb_);
            }
        }

        void Viewport3D::shutdown()
        {
            if (engine_)
            {
                engine_->render().setLogicalViewportSize(0, 0);
                engine_->input().clearViewportMouseMap();
                if (engine_->hasGameUI()) engine_->gameUI().clearViewportInputOverride();
                if (engine_->device()) engine_->device()->waitIdle();
                if (offscreen_cb_)
                    engine_->render().setEditorViewCommands({});
                if (ldr_rt_ && ldr_rt_->color())
                    engine_->render().forgetTexture(ldr_rt_->color());
                if (hdr_rt_ && hdr_rt_->color())
                    engine_->render().forgetTexture(hdr_rt_->color());
            }
            offscreen_cb_.reset();
            ldr_rt_.reset();
            hdr_rt_.reset();
            rt_w_ = rt_h_ = 0;
            pending_w_ = pending_h_ = 0;
            engine_ = nullptr;
        }

        void Viewport3D::ensureRenderTargets(uint32_t pixel_w, uint32_t pixel_h, bool game_preview_mode)
        {
            if (!engine_) return;
            pixel_w = std::clamp(pixel_w, 64u, 4096u);
            pixel_h = std::clamp(pixel_h, 64u, 4096u);
            const bool valid = hdr_rt_ && ldr_rt_ && hdr_rt_->valid() && ldr_rt_->valid();
            if (valid && rt_w_ == pixel_w && rt_h_ == pixel_h)
            {
                pending_w_ = pending_h_ = 0;
                return;
            }

            // During a splitter drag ImGui scales the previous pair. Commit the
            // exact size on the second matching frame, never delaying Game input.
            if (valid && !game_preview_mode && (pending_w_ != pixel_w || pending_h_ != pixel_h))
            {
                pending_w_ = pixel_w;
                pending_h_ = pixel_h;
                return;
            }
            pending_w_ = pending_h_ = 0;

            // RenderSystem's release hook retires the old descriptors and images
            // with their frame slot. Never partially replace a working pair.
            auto hdr = engine_->render().createRenderTexture("editor.vp3d.hdr", pixel_w, pixel_h, true, true);
            if (!hdr) return;
            auto ldr = engine_->render().createRenderTexture("editor.vp3d.ldr", pixel_w, pixel_h, false, false);
            if (!ldr) return;
            hdr_rt_ = std::move(hdr);
            ldr_rt_ = std::move(ldr);
            rt_w_ = pixel_w;
            rt_h_ = pixel_h;
        }

        void Viewport3D::focusSelection()
        {
            if (!engine_ || !selection_ || selection_->empty())
            {
                camera_.focusPoint(Math::Vec3(0.0f, 1.0f, 0.0f), 3.0f);
                return;
            }
            ECS::World &world = engine_->world();
            Math::AABB combined;
            for (ECS::Entity e : selection_->entities(world))
            {
                const Math::Mat4 wm = computeEntityWorldMatrix(world, e);
                if (const auto *mc = world.getComponent<ECS::MeshComponent>(e))
                {
                    if (mc->model && mc->model->bounds.valid)
                    {
                        combined.expand(mc->model->bounds.transformed(wm));
                        continue;
                    }
                }
                if (const auto *gs = world.getComponent<ECS::GaussianSplatComponent>(e))
                    if (const auto *cloud = engine_->render().getOrLoadGaussianCloud(gs->source_path))
                    {
                        combined.expand(cloud->bounds().transformed(wm));
                        continue;
                    }
                const Math::Vec3 p = wm.translation();
                combined.expand(p - Math::Vec3(0.75f));
                combined.expand(p + Math::Vec3(0.75f));
            }
            if (combined.valid)
            {
                const float r = std::max(0.8f, Math::length(combined.size()) * 0.55f);
                camera_.focusPoint(combined.center(), r);
            }
        }

        void Viewport3D::draw(ImVec2 avail_size, bool game_preview_mode)
        {
            if (!engine_) return;

            const ImVec2 vp_size(std::max(64.0f, avail_size.x), std::max(64.0f, avail_size.y));
            const ImVec2 vp_pos = ImGui::GetCursorScreenPos();

            ImGuiIO &io = ImGui::GetIO();
            const float sx = std::max(1.0f, io.DisplayFramebufferScale.x);
            const float sy = std::max(1.0f, io.DisplayFramebufferScale.y);
            const uint32_t pw = (uint32_t)std::round(vp_size.x * sx);
            const uint32_t ph = (uint32_t)std::round(vp_size.y * sy);
            ensureRenderTargets(pw, ph, game_preview_mode);

            ImGui::InvisibleButton("##vp3d_surface", vp_size,
                                   ImGuiButtonFlags_MouseButtonLeft |
                                       ImGuiButtonFlags_MouseButtonRight |
                                       ImGuiButtonFlags_MouseButtonMiddle);
            const bool hovered = ImGui::IsItemHovered();
            const bool active = ImGui::IsItemActive();

            // Accept asset drag-and-drop from FileSystemDock
            if (ImGui::BeginDragDropTarget())
            {
                if (const ImGuiPayload *payload = ImGui::AcceptDragDropPayload("GENESIS_VFS_ASSET"))
                {
                    const std::string vpath((const char *)payload->Data, payload->DataSize > 0 ? payload->DataSize - 1 : 0);
                    if (onAssetDropped && !vpath.empty())
                    {
                        const bool z01 = engine_->device() && engine_->device()->info().clip_depth_zero_to_one;
                        const Math::Ray ray = camera_.screenRay(io.MousePos, vp_pos, vp_size, z01);
                        Math::Vec3 drop_pt = camera_.target;
                        if (std::fabs(ray.direction.y) > 1e-4f)
                        {
                            const float t = -ray.origin.y / ray.direction.y;
                            if (t > 0.2f && t < 150.0f) drop_pt = ray.origin + ray.direction * t;
                        }
                        onAssetDropped(vpath, drop_pt);
                    }
                }
                ImGui::EndDragDropTarget();
            }

            if (!game_preview_mode)
            {
                engine_->render().setLogicalViewportSize(0, 0);
                engine_->input().clearViewportMouseMap();
                if (engine_->hasGameUI()) engine_->gameUI().clearViewportInputOverride();
                handleCameraNavigation(vp_pos, vp_size, hovered, active);
            }
            else
            {
                // Route game logical dimensions & viewport-local mouse events to Input + scripts + GameUI
                engine_->render().setLogicalViewportSize(pw, ph);
                engine_->input().setViewportMouseMap(true, hovered, Math::Vec2(vp_pos.x, vp_pos.y), Math::Vec2(sx, sy));
                if (engine_->hasGameUI())
                {
                    const Math::Vec2 local_mouse((io.MousePos.x - vp_pos.x) * sx,
                                                 (io.MousePos.y - vp_pos.y) * sy);
                    engine_->gameUI().setViewportInputOverride(
                        hovered, local_mouse,
                        ImGui::IsMouseDown(ImGuiMouseButton_Left),
                        // A release and re-press can leave ImGui's sampled state down.
                        ImGui::IsMouseClicked(ImGuiMouseButton_Left) || engine_->input().mousePressed(0),
                        hovered ? io.MouseWheel : 0.0f);
                }
            }

            if (game_preview_mode)
            {
                clearPreviewCommands();
                engine_->render().setGameViewTarget(ldr_rt_);
            }
            else
            {
                // Projection follows the displayed rect, like picking and gizmos,
                // even while the backing resolution is waiting to settle.
                recordOffscreenScene(pw, ph);
            }

            ImDrawList *dl = ImGui::GetWindowDrawList();
            dl->AddRectFilled(vp_pos, ImVec2(vp_pos.x + vp_size.x, vp_pos.y + vp_size.y), Theme::kBgViewport);
            if (ldr_rt_ && ldr_rt_->valid())
            {
                float u0 = 0.0f, v0 = 0.0f, u1 = 1.0f, v1 = 1.0f;
                Render::RenderTexture::displayUV(u0, v0, u1, v1);
                dl->AddImage((ImTextureID)ldr_rt_->color(),
                             vp_pos, ImVec2(vp_pos.x + vp_size.x, vp_pos.y + vp_size.y),
                             ImVec2(u0, v0), ImVec2(u1, v1));
            }

            const bool z01 = engine_->device() && engine_->device()->info().clip_depth_zero_to_one;
            bool gizmo_busy = false;
            if (!game_preview_mode && showGizmos && selection_ && undo_redo_)
            {
                gizmo_busy = gizmo_ctrl_.updateAndDraw(
                    dl, vp_pos, vp_size, hovered && !nav_orbiting_ && !nav_panning_ && !nav_flying_,
                    z01, camera_, gizmo_settings_, engine_->world(), *selection_, *undo_redo_);
            }

            // Scene clicking / picking (only when not dragging gizmo or orbiting camera)
            if (!game_preview_mode && hovered && !gizmo_busy && !io.KeyAlt)
            {
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                {
                    press_mouse_ = io.MousePos;
                    left_pressed_in_vp_ = true;
                }
                if (left_pressed_in_vp_ && ImGui::IsMouseReleased(ImGuiMouseButton_Left))
                {
                    left_pressed_in_vp_ = false;
                    const float moved = std::hypot(io.MousePos.x - press_mouse_.x, io.MousePos.y - press_mouse_.y);
                    if (moved < 5.0f)
                        pickSceneAt(io.MousePos, vp_pos, vp_size, io.KeyShift || io.KeySuper || io.KeyCtrl);
                }
            }
            else if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
            {
                left_pressed_in_vp_ = false;
            }

            if (!game_preview_mode)
                drawOrientationGizmo(dl, vp_pos, vp_size);
            drawTopLeftHud(dl, vp_pos, vp_size, game_preview_mode);
            dl->AddRect(vp_pos, ImVec2(vp_pos.x + vp_size.x, vp_pos.y + vp_size.y), Theme::kBorder);
        }

        void Viewport3D::recordOffscreenScene(uint32_t pixel_w, uint32_t pixel_h)
        {
            if (!offscreen_cb_) return;
            offscreen_cb_->clear();
            if (!hdr_rt_ || !ldr_rt_ || !hdr_rt_->valid() || !ldr_rt_->valid())
                return;

            const bool z01 = engine_->device() && engine_->device()->info().clip_depth_zero_to_one;
            offscreen_cb_->setRenderTarget(hdr_rt_);
            offscreen_cb_->clearRenderTarget(true, Math::Color(0.055f, 0.065f, 0.082f, 1.0f), true);

            ECS::World &world = engine_->world();
            bool has_sky = false;
            world.each<ECS::EnvironmentComponent>([&](ECS::Entity e, ECS::EnvironmentComponent &env) {
                if (isVisibleInTree(world, e) && env.show_skybox) has_sky = true;
            });

            const float aspect = float(pixel_w) / std::max(1.f, float(pixel_h));
            offscreen_cb_->setViewProjection(camera_.viewMatrix(), camera_.projectionMatrix(aspect, z01));

            if (has_sky) offscreen_cb_->drawSkybox();
            offscreen_cb_->drawScene();

            // Render world-space 3D SDF labels (e.g. particle demo annotations)
            offscreen_cb_->setDepthTest3D(true);
            world.each<ECS::TextComponent>([&](ECS::Entity e, ECS::TextComponent &txt) {
                if (!txt.visible || txt.screen_space || txt.text.empty() || !isVisibleInTree(world, e))
                    return;
                const Math::Vec3 pos = computeEntityWorldMatrix(world, e).translation() + txt.offset;
                offscreen_cb_->drawText3D(txt.text, pos, txt.size, txt.color, txt.billboard,
                                          (Text::TextAlign)std::min<uint32_t>(txt.align, 2u),
                                          txt.outline, txt.outline_color);
            });

            offscreen_cb_->setDepthTest3D(true);
            if (showGrid) drawWorldGrid(*offscreen_cb_, float(pixel_h));
            if (showHelpers) drawSpatialHelpers(*offscreen_cb_, float(pixel_h));
            // Render NavMesh walkable perimeter, dynamic obstacle carve boxes, and live A* agent paths
            if (engine_->hasNavigation())
            {
                const float nav_lw = std::max(0.025f, camera_.worldUnitsPerPixel(Math::Vec3(0.0f), float(pixel_h)) * 1.8f);
                const float path_lw = nav_lw * 1.6f;
                world.each<ECS::NavMeshVolumeComponent>([&](ECS::Entity, ECS::NavMeshVolumeComponent &vol) {
                    if (!vol.enabled || !vol.debug_draw || !vol.nav_mesh || !vol.nav_mesh->valid()) return;
                    const auto &nm = *vol.nav_mesh;
                    const float cs = nm.settings().cell_size;
                    const float lift = 0.06f;
                    const Math::Color border_col(0.18f, 0.88f, 0.98f, 0.92f);
                    const Math::Color cell_col(0.14f, 0.56f, 0.72f, 0.35f);
                    for (int32_t gz = 0; gz < nm.depth(); ++gz)
                    {
                        for (int32_t gx = 0; gx < nm.width(); ++gx)
                        {
                            if (!nm.isWalkable(gx, gz)) continue;
                            const Math::Vec3 c = nm.gridToWorld(gx, gz);
                            const float hs = cs * 0.5f;
                            const float y = c.y + lift;
                            const Math::Vec3 p00(c.x - hs, y, c.z - hs), p10(c.x + hs, y, c.z - hs);
                            const Math::Vec3 p11(c.x + hs, y, c.z + hs), p01(c.x - hs, y, c.z + hs);
                            if (!nm.isWalkable(gx, gz - 1)) offscreen_cb_->drawLine3D(p00, p10, border_col, nav_lw);
                            if (!nm.isWalkable(gx + 1, gz)) offscreen_cb_->drawLine3D(p10, p11, border_col, nav_lw);
                            if (!nm.isWalkable(gx, gz + 1)) offscreen_cb_->drawLine3D(p11, p01, border_col, nav_lw);
                            if (!nm.isWalkable(gx - 1, gz)) offscreen_cb_->drawLine3D(p01, p00, border_col, nav_lw);
                            if ((gx % 3 == 0) && (gz % 3 == 0) && nm.isWalkable(gx + 1, gz))
                                offscreen_cb_->drawLine3D(p10, p11, cell_col, nav_lw * 0.6f);
                        }
                    }
                });
                const Math::Color obs_col(1.0f, 0.38f, 0.22f, 0.96f);
                world.each<ECS::NavObstacleComponent>([&](ECS::Entity oe, ECS::NavObstacleComponent &obs) {
                    if (!obs.enabled || !obs.carve) return;
                    const auto *tc = world.getComponent<ECS::TransformComponent>(oe);
                    if (!tc) return;
                    const Math::Vec3 he(obs.half_extents.x * std::fabs(tc->scale.x) + 0.38f,
                                        obs.half_extents.y * std::fabs(tc->scale.y),
                                        obs.half_extents.z * std::fabs(tc->scale.z) + 0.38f);
                    Math::Vec3 c[8];
                    for (int i = 0; i < 8; ++i)
                        c[i] = tc->position + tc->rotation.rotate(Math::Vec3((i & 1) ? he.x : -he.x,
                                                                             (i & 2) ? he.y : -he.y,
                                                                             (i & 4) ? he.z : -he.z));
                    static constexpr int kE[12][2] = {{0,1},{1,5},{5,4},{4,0},{2,3},{3,7},{7,6},{6,2},{0,2},{1,3},{4,6},{5,7}};
                    for (const auto &ed : kE) offscreen_cb_->drawLine3D(c[ed[0]], c[ed[1]], obs_col, nav_lw * 1.25f);
                });
                const Math::Color path_col(0.32f, 0.98f, 0.54f, 0.98f);
                const Math::Color tgt_col(1.0f, 0.88f, 0.26f, 0.98f);
                world.each<ECS::NavAgentComponent>([&](ECS::Entity ae, ECS::NavAgentComponent &ag) {
                    if (!ag.enabled || !ag.debug_draw) return;
                    const auto *tc = world.getComponent<ECS::TransformComponent>(ae);
                    if (!tc) return;
                    const float lift = 0.16f;
                    Math::Vec3 prev = tc->position + Math::Vec3(0.0f, lift, 0.0f);
                    for (size_t i = ag.path_index; i < ag.path.size(); ++i)
                    {
                        const Math::Vec3 next = ag.path[i] + Math::Vec3(0.0f, lift, 0.0f);
                        offscreen_cb_->drawLine3D(prev, next, path_col, path_lw);
                        prev = next;
                    }
                    if (ag.has_target)
                    {
                        const Math::Vec3 t = ag.target + Math::Vec3(0.0f, lift + 0.05f, 0.0f);
                        offscreen_cb_->drawLine3D(t + Math::Vec3(-0.28f, 0, 0), t + Math::Vec3(0.28f, 0, 0), tgt_col, path_lw);
                        offscreen_cb_->drawLine3D(t + Math::Vec3(0, 0, -0.28f), t + Math::Vec3(0, 0, 0.28f), tgt_col, path_lw);
                        offscreen_cb_->drawLine3D(t, t + Math::Vec3(0, 0.55f, 0), tgt_col, path_lw);
                    }
                });
            }

            // Render 3D Spatial Audio overlays: AudioReverbZone volumes & AudioStreamPlayer3D attenuation/cone/occlusion rays
            if (engine_->hasAudio())
            {
                const float aud_lw = std::max(0.022f, camera_.worldUnitsPerPixel(Math::Vec3(0.0f), float(pixel_h)) * 1.65f);
                const ECS::Entity primary_sel = selection_ ? selection_->primaryEntity(world) : ECS::nullEntity();
                const Math::Vec3 listener_pos = engine_->audio().listener3D().position;

                auto drawWireCircle = [&](const Math::Vec3 &center, const Math::Vec3 &ax, const Math::Vec3 &ay,
                                          float radius, const Math::Color &col, float thick, int segs = 28) {
                    Math::Vec3 prev = center + ax * radius;
                    for (int i = 1; i <= segs; ++i)
                    {
                        const float a = (float(i) / float(segs)) * (Math::PI * 2.0f);
                        const Math::Vec3 cur = center + (ax * std::cos(a) + ay * std::sin(a)) * radius;
                        offscreen_cb_->drawLine3D(prev, cur, col, thick);
                        prev = cur;
                    }
                };
                auto drawWireBox = [&](const Math::Vec3 &center, const Math::Quat &rot, const Math::Vec3 &he,
                                       const Math::Color &col, float thick) {
                    Math::Vec3 c[8];
                    for (int i = 0; i < 8; ++i)
                        c[i] = center + rot.rotate(Math::Vec3((i & 1) ? he.x : -he.x,
                                                              (i & 2) ? he.y : -he.y,
                                                              (i & 4) ? he.z : -he.z));
                    static constexpr int kE[12][2] = {{0,1},{1,5},{5,4},{4,0},{2,3},{3,7},{7,6},{6,2},{0,2},{1,3},{4,6},{5,7}};
                    for (const auto &ed : kE) offscreen_cb_->drawLine3D(c[ed[0]], c[ed[1]], col, thick);
                };

                // AudioReverbZone volumes (violet inner core + soft outer blend boundary)
                const Math::Color rz_inner(0.76f, 0.36f, 1.0f, 0.94f);
                const Math::Color rz_outer(0.76f, 0.36f, 1.0f, 0.38f);
                world.each<ECS::AudioReverbZoneComponent>([&](ECS::Entity re, const ECS::AudioReverbZoneComponent &rz) {
                    if (!rz.enabled || (!rz.debug_draw && re != primary_sel)) return;
                    const auto *tc = world.getComponent<ECS::TransformComponent>(re);
                    if (!tc) return;
                    const Math::Vec3 pos = (tc->world_revision != 0) ? tc->worldPosition() : tc->position;
                    if (rz.shape == Audio::ReverbZoneShape::Sphere)
                    {
                        const float sm = std::max(std::fabs(tc->scale.x), std::max(std::fabs(tc->scale.y), std::fabs(tc->scale.z)));
                        const float r = std::max(0.1f, rz.radius * sm);
                        drawWireCircle(pos, {1, 0, 0}, {0, 0, 1}, r, rz_inner, aud_lw);
                        drawWireCircle(pos, {1, 0, 0}, {0, 1, 0}, r, rz_inner, aud_lw * 0.8f);
                        drawWireCircle(pos, {0, 0, 1}, {0, 1, 0}, r, rz_inner, aud_lw * 0.8f);
                        if (rz.blend_distance > 0.05f)
                            drawWireCircle(pos, {1, 0, 0}, {0, 0, 1}, r + rz.blend_distance, rz_outer, aud_lw * 0.75f);
                    }
                    else
                    {
                        const Math::Vec3 he(std::max(0.1f, rz.half_extents.x * std::fabs(tc->scale.x)),
                                            std::max(0.1f, rz.half_extents.y * std::fabs(tc->scale.y)),
                                            std::max(0.1f, rz.half_extents.z * std::fabs(tc->scale.z)));
                        drawWireBox(pos, tc->rotation, he, rz_inner, aud_lw);
                        if (rz.blend_distance > 0.05f)
                            drawWireBox(pos, tc->rotation, he + Math::Vec3(rz.blend_distance), rz_outer, aud_lw * 0.7f);
                    }
                });

                // AudioStreamPlayer3D attenuation sphere, directional cone, and acoustic occlusion ray
                const Math::Color sp_unit(0.18f, 0.90f, 0.92f, 0.90f);
                const Math::Color sp_max(0.18f, 0.70f, 0.86f, 0.36f);
                const Math::Color sp_cone(1.0f, 0.84f, 0.28f, 0.92f);
                world.each<ECS::AudioStreamPlayer3DComponent>([&](ECS::Entity se, const ECS::AudioStreamPlayer3DComponent &ap) {
                    if (!ap.debug_draw && se != primary_sel) return;
                    const auto *tc = world.getComponent<ECS::TransformComponent>(se);
                    if (!tc) return;
                    const Math::Vec3 pos = (tc->world_revision != 0) ? tc->worldPosition() : tc->position;
                    const float ur = std::clamp(ap.unit_size, 0.25f, 30.0f);
                    drawWireCircle(pos, {1, 0, 0}, {0, 0, 1}, ur, sp_unit, aud_lw);
                    drawWireCircle(pos, {1, 0, 0}, {0, 1, 0}, ur * 0.35f, sp_unit, aud_lw * 0.75f, 20);
                    if (ap.max_distance > ur + 0.1f && ap.max_distance <= 80.0f)
                        drawWireCircle(pos, {1, 0, 0}, {0, 0, 1}, ap.max_distance, sp_max, aud_lw * 0.7f);

                    if (ap.emission_angle_enabled)
                    {
                        const Math::Vec3 fwd = tc->forward();
                        const Math::Vec3 rgt = tc->right();
                        const Math::Vec3 upv = tc->up();
                        const float cone_len = std::min(ur * 0.62f, 2.3f);
                        const float ang = Math::toRadians(std::clamp(ap.emission_angle_degrees, 5.0f, 82.0f));
                        const float rad = std::min(cone_len * std::tan(ang), 1.65f);
                        const Math::Vec3 tip = pos + fwd * cone_len;
                        drawWireCircle(tip, rgt, upv, rad, sp_cone, aud_lw * 0.9f, 22);
                        offscreen_cb_->drawLine3D(pos, tip + rgt * rad, sp_cone, aud_lw * 0.85f);
                        offscreen_cb_->drawLine3D(pos, tip - rgt * rad, sp_cone, aud_lw * 0.85f);
                        offscreen_cb_->drawLine3D(pos, tip + upv * rad, sp_cone, aud_lw * 0.85f);
                        offscreen_cb_->drawLine3D(pos, tip - upv * rad, sp_cone, aud_lw * 0.85f);
                    }

                    if (ap.occlusion_enabled && Math::length(pos - listener_pos) > 0.25f)
                    {
                        const bool occluded = ap.current_occlusion >= 0.20f;
                        const Math::Color ray_col = occluded ? Math::Color(1.0f, 0.30f, 0.26f, 0.96f)
                                                             : Math::Color(0.28f, 0.98f, 0.56f, 0.92f);
                        offscreen_cb_->drawLine3D(listener_pos + Math::Vec3(0.0f, -0.15f, 0.0f), pos, ray_col, aud_lw * 1.25f);
                    }
                });
            }
            offscreen_cb_->setDepthTest3D(false);

            // ACES HDR -> LDR resolve (matches engine main pass visual fidelity!)
            offscreen_cb_->blit(Render::RenderTargetId::of(hdr_rt_),
                                Render::RenderTargetId::of(ldr_rt_),
                                Render::PostEffect::None,
                                Math::Vec4(1.0f, 1.0f, 0.0f, 0.0f),
                                Math::Color::white(),
                                /*tonemap=*/true);

        }

        void Viewport3D::drawWorldGrid(Render::CommandBuffer &cb, float vp_height)
        {
            const float wpp = camera_.worldUnitsPerPixel(Math::Vec3(0.0f), vp_height);
            const float lw = std::max(0.004f, wpp * 1.15f);
            float step = 1.0f;
            if (camera_.distance > 120.0f) step = 20.0f;
            else if (camera_.distance > 50.0f) step = 5.0f;
            const int half_lines = 24;
            const float ext = (float)half_lines * step;

            for (int i = -half_lines; i <= half_lines; ++i)
            {
                if (i == 0) continue;
                const float c = (float)i * step;
                const bool major = (i % 5) == 0;
                const Math::Color col = major ? Math::Color(0.46f, 0.50f, 0.58f, 0.34f)
                                              : Math::Color(0.32f, 0.36f, 0.42f, 0.18f);
                cb.drawLine3D(Math::Vec3(c, 0.002f, -ext), Math::Vec3(c, 0.002f, ext), col, lw);
                cb.drawLine3D(Math::Vec3(-ext, 0.002f, c), Math::Vec3(ext, 0.002f, c), col, lw);
            }
            cb.drawLine3D(Math::Vec3(-ext, 0.004f, 0.0f), Math::Vec3(ext, 0.004f, 0.0f),
                          Math::Color(0.95f, 0.32f, 0.38f, 0.65f), lw * 1.45f);
            cb.drawLine3D(Math::Vec3(0.0f, 0.004f, -ext), Math::Vec3(0.0f, 0.004f, ext),
                          Math::Color(0.28f, 0.60f, 0.98f, 0.65f), lw * 1.45f);
        }

        void Viewport3D::drawSpatialHelpers(Render::CommandBuffer &cb, float vp_height)
        {
            ECS::World &world = engine_->world();
            for (ECS::Entity e : world.entities())
            {
                if (!isAuthoredNode(world, e) || !isVisibleInTree(world, e)) continue;
                const auto *meta = metaOf(world, e);
                if (meta && isNodeKind2D(meta->kind)) continue;

                const bool is_sel = selection_ && selection_->containsEntity(world, e);
                const Math::Mat4 wm = computeEntityWorldMatrix(world, e);
                const Math::Vec3 pos = wm.translation();
                const float lw = std::max(0.006f, camera_.worldUnitsPerPixel(pos, vp_height) * (is_sel ? 1.8f : 1.15f));

                // Selection bounding box
                if (is_sel)
                {
                    Math::AABB box{pos - Math::Vec3(0.35f), pos + Math::Vec3(0.35f), true};
                    bool used_skinned = false;
                    if (const auto *sk = world.getComponent<ECS::SkeletonComponent>(e);
                        sk && sk->initialized && !sk->skinned_meshes.empty())
                    {
                        Math::AABB sb;
                        for (const auto &sm : sk->skinned_meshes)
                            if (sm.bounds.valid)
                                sb.expand(!sm.skinned && size_t(sm.node_index) < sk->global_poses.size()
                                    ? sm.bounds.transformed(sk->global_poses[sm.node_index]) : sm.bounds);
                        if (sb.valid)
                        {
                            box = sb.transformed(wm);
                            used_skinned = true;
                        }
                    }
                    if (!used_skinned)
                    {
                        if (const auto *mc = world.getComponent<ECS::MeshComponent>(e);
                            mc && mc->model && mc->model->bounds.valid)
                            box = mc->model->bounds.transformed(wm);
                    }
                    if (const auto *gs = world.getComponent<ECS::GaussianSplatComponent>(e))
                        if (const auto *cloud = engine_->render().getOrLoadGaussianCloud(gs->source_path))
                            box = cloud->bounds().transformed(wm);
                    cb.drawBox3D(box, Math::Color(1.0f, 0.76f, 0.22f, 0.92f), lw);
                }

                // Light wireframe helpers
                if (const auto *light = world.getComponent<ECS::LightComponent>(e))
                {
                    const Math::Color lcol(light->color.r, light->color.g, light->color.b, is_sel ? 0.9f : 0.45f);
                    drawWireCircle3D(cb, pos, Math::Vec3(1, 0, 0), Math::Vec3(0, 0, 1), 0.22f, lcol, lw, 16);
                    if (light->type == ECS::LightType::Directional)
                    {
                        const Math::Vec3 fwd = -Math::normalize(wm.zAxis());
                        cb.drawLine3D(pos, pos + fwd * 1.6f, lcol, lw * 1.3f);
                    }
                    else if (is_sel && light->type == ECS::LightType::Point)
                    {
                        drawWireCircle3D(cb, pos, Math::Vec3(1, 0, 0), Math::Vec3(0, 0, 1), light->range, lcol, lw * 0.8f);
                        drawWireCircle3D(cb, pos, Math::Vec3(1, 0, 0), Math::Vec3(0, 1, 0), light->range, lcol, lw * 0.8f);
                    }
                    else if (is_sel && light->type == ECS::LightType::Spot)
                    {
                        const Math::Vec3 fwd = -Math::normalize(wm.zAxis());
                        const Math::Vec3 rgt = Math::normalize(wm.xAxis());
                        const Math::Vec3 upv = Math::normalize(wm.yAxis());
                        const float rad = std::tan(Math::toRadians(light->spot_outer_degrees)) * light->range;
                        const Math::Vec3 end_c = pos + fwd * light->range;
                        drawWireCircle3D(cb, end_c, rgt, upv, rad, lcol, lw * 0.85f, 24);
                        cb.drawLine3D(pos, end_c + rgt * rad, lcol, lw * 0.85f);
                        cb.drawLine3D(pos, end_c - rgt * rad, lcol, lw * 0.85f);
                        cb.drawLine3D(pos, end_c + upv * rad, lcol, lw * 0.85f);
                        cb.drawLine3D(pos, end_c - upv * rad, lcol, lw * 0.85f);
                    }
                }

                // Camera frustum helper
                if (const auto *cam = world.getComponent<ECS::CameraComponent>(e))
                {
                    const Math::Color ccol = is_sel ? Math::Color(0.45f, 0.85f, 1.0f, 0.9f)
                                                    : Math::Color(0.45f, 0.78f, 0.95f, 0.42f);
                    const Math::Vec3 fwd = -Math::normalize(wm.zAxis());
                    const Math::Vec3 rgt = Math::normalize(wm.xAxis());
                    const Math::Vec3 upv = Math::normalize(wm.yAxis());
                    const float dist = is_sel ? 2.2f : 1.1f;
                    const float h = std::tan(Math::toRadians(cam->fov_degrees * 0.5f)) * dist;
                    const float w = h * 1.6f;
                    const Math::Vec3 fc = pos + fwd * dist;
                    const Math::Vec3 p0 = fc - rgt * w + upv * h;
                    const Math::Vec3 p1 = fc + rgt * w + upv * h;
                    const Math::Vec3 p2 = fc + rgt * w - upv * h;
                    const Math::Vec3 p3 = fc - rgt * w - upv * h;
                    cb.drawLine3D(pos, p0, ccol, lw); cb.drawLine3D(pos, p1, ccol, lw);
                    cb.drawLine3D(pos, p2, ccol, lw); cb.drawLine3D(pos, p3, ccol, lw);
                    cb.drawLine3D(p0, p1, ccol, lw);  cb.drawLine3D(p1, p2, ccol, lw);
                    cb.drawLine3D(p2, p3, ccol, lw);  cb.drawLine3D(p3, p0, ccol, lw);
                }

                // Particle emitter shape helper
                if (is_sel)
                {
                    if (const auto *pe = world.getComponent<ECS::ParticleEmitterComponent>(e))
                    {
                        const Math::Color pcol(1.0f, 0.72f, 0.24f, 0.75f);
                        if (pe->shape == ECS::EmissionShape::Sphere || pe->shape == ECS::EmissionShape::SphereSurface)
                        {
                            drawWireCircle3D(cb, pos, Math::Vec3(1, 0, 0), Math::Vec3(0, 0, 1), pe->shape_radius, pcol, lw);
                            drawWireCircle3D(cb, pos, Math::Vec3(1, 0, 0), Math::Vec3(0, 1, 0), pe->shape_radius, pcol, lw);
                        }
                        else if (pe->shape == ECS::EmissionShape::Ring)
                        {
                            drawWireCircle3D(cb, pos, Math::Vec3(1, 0, 0), Math::Vec3(0, 0, 1), pe->shape_radius, pcol, lw);
                        }
                        else if (pe->shape == ECS::EmissionShape::Box)
                        {
                            cb.drawBox3D(Math::AABB{pos - pe->shape_extents, pos + pe->shape_extents, true}, pcol, lw);
                        }
                        else if (pe->shape == ECS::EmissionShape::Cone)
                        {
                            drawWireCircle3D(cb, pos, Math::Vec3(1, 0, 0), Math::Vec3(0, 0, 1), pe->shape_radius, pcol, lw);
                            const float top_r = pe->shape_radius + std::tan(Math::toRadians(pe->shape_angle)) * 1.2f;
                            drawWireCircle3D(cb, pos + Math::Vec3(0, 1.2f, 0), Math::Vec3(1, 0, 0), Math::Vec3(0, 0, 1), top_r, pcol, lw);
                        }
                    }
                    if (const auto *tr = world.getComponent<ECS::TrailRendererComponent>(e))
                    {
                        const Math::Color tcol(0.32f, 0.85f, 1.0f, 0.85f);
                        for (size_t k = 0; k + 1 < tr->points.size(); ++k)
                            cb.drawLine3D(tr->points[k].position, tr->points[k + 1].position, tcol, lw);
                        drawWireCircle3D(cb, pos, Math::Vec3(1, 0, 0), Math::Vec3(0, 0, 1),
                                         std::max(0.08f, tr->width_start * 0.5f), tcol, lw);
                    }
                    if (const auto *ap3 = world.getComponent<ECS::AudioStreamPlayer3DComponent>(e))
                    {
                        const float r = ap3->max_distance > 0.1f ? ap3->max_distance : ap3->unit_size;
                        drawWireCircle3D(cb, pos, Math::Vec3(1, 0, 0), Math::Vec3(0, 0, 1), r,
                                         Math::Color(0.38f, 0.88f, 0.66f, 0.65f), lw);
                    }
                }
            }
        }

        void Viewport3D::handleCameraNavigation(ImVec2 vp_pos, ImVec2 vp_size, bool hovered, bool /*active*/)
        {
            (void)vp_pos;
            (void)vp_size;
            ImGuiIO &io = ImGui::GetIO();

            if (hovered && std::fabs(io.MouseWheel) > 1e-4f)
            {
                const float factor = std::pow(0.88f, io.MouseWheel);
                if (camera_.orthographic)
                    camera_.ortho_size = std::clamp(camera_.ortho_size * factor, 0.25f, 200.0f);
                else
                    camera_.distance = std::clamp(camera_.distance * factor, 0.25f, 350.0f);
            }

            if (hovered)
            {
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) nav_flying_ = true;
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Middle))
                {
                    if (io.KeyShift) nav_panning_ = true;
                    else nav_orbiting_ = true;
                }
                if (io.KeyAlt && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                    nav_orbiting_ = true;
            }

            if (!ImGui::IsMouseDown(ImGuiMouseButton_Right)) nav_flying_ = false;
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Middle) && !(io.KeyAlt && ImGui::IsMouseDown(ImGuiMouseButton_Left)))
            {
                nav_orbiting_ = false;
                nav_panning_ = false;
            }

            constexpr float kLookSensitivity = 0.15f; // Matches GenesisDemo CameraControllerComponent::look_sensitivity
            const ImVec2 delta = io.MouseDelta;
            const float move_speed = (io.KeyShift ? 12.0f : 5.0f) * io.DeltaTime *
                                     std::max(0.4f, (camera_.orthographic ? camera_.ortho_size : camera_.distance) * 0.14f);

            if (nav_orbiting_)
            {
                camera_.yaw_deg -= delta.x * kLookSensitivity;
                camera_.pitch_deg = std::clamp(camera_.pitch_deg + delta.y * kLookSensitivity, -89.0f, 89.0f);
            }
            else if (nav_panning_)
            {
                const float scale = camera_.worldUnitsPerPixel(camera_.target, vp_size.y);
                camera_.target -= camera_.right() * (delta.x * scale);
                camera_.target += camera_.up() * (delta.y * scale);
            }
            else if (nav_flying_)
            {
                const Math::Vec3 old_pos = camera_.position();
                camera_.yaw_deg -= delta.x * kLookSensitivity;
                camera_.pitch_deg = std::clamp(camera_.pitch_deg + delta.y * kLookSensitivity, -89.0f, 89.0f);
                const float yaw = Math::toRadians(camera_.yaw_deg);
                const float pitch = Math::toRadians(camera_.pitch_deg);
                const Math::Vec3 back(std::cos(pitch) * std::sin(yaw), std::sin(pitch), std::cos(pitch) * std::cos(yaw));
                camera_.target = old_pos - back * camera_.distance;

                Math::Vec3 move(0.0f);
                auto &inp = engine_->input();
                if (inp.keyDown(SDL_SCANCODE_W) || inp.keyDown(SDL_SCANCODE_UP)) move += camera_.forward();
                if (inp.keyDown(SDL_SCANCODE_S) || inp.keyDown(SDL_SCANCODE_DOWN)) move -= camera_.forward();
                if (inp.keyDown(SDL_SCANCODE_D) || inp.keyDown(SDL_SCANCODE_RIGHT)) move += camera_.right();
                if (inp.keyDown(SDL_SCANCODE_A) || inp.keyDown(SDL_SCANCODE_LEFT)) move -= camera_.right();
                if (inp.keyDown(SDL_SCANCODE_E) || inp.keyDown(SDL_SCANCODE_PAGEUP)) move += Math::Vec3(0.0f, 1.0f, 0.0f);
                if (inp.keyDown(SDL_SCANCODE_Q) || inp.keyDown(SDL_SCANCODE_PAGEDOWN)) move -= Math::Vec3(0.0f, 1.0f, 0.0f);
                if (Math::lengthSquared(move) > 1e-6f)
                    camera_.target += Math::normalize(move) * move_speed;
            }

            // Mouse-free keyboard camera movement via Arrow keys + PageUp/PageDown when viewport is hovered
            if (hovered && !nav_flying_ && !io.WantTextInput && !io.KeyCtrl && !io.KeySuper)
            {
                auto &inp = engine_->input();
                const Math::Vec3 fwd_or_up = camera_.orthographic ? camera_.up() : camera_.forward();
                Math::Vec3 key_move(0.0f);
                if (inp.keyDown(SDL_SCANCODE_UP)) key_move += fwd_or_up;
                if (inp.keyDown(SDL_SCANCODE_DOWN)) key_move -= fwd_or_up;
                if (inp.keyDown(SDL_SCANCODE_RIGHT)) key_move += camera_.right();
                if (inp.keyDown(SDL_SCANCODE_LEFT)) key_move -= camera_.right();
                if (inp.keyDown(SDL_SCANCODE_PAGEUP)) key_move += Math::Vec3(0.0f, 1.0f, 0.0f);
                if (inp.keyDown(SDL_SCANCODE_PAGEDOWN)) key_move -= Math::Vec3(0.0f, 1.0f, 0.0f);
                if (Math::lengthSquared(key_move) > 1e-6f)
                    camera_.target += Math::normalize(key_move) * move_speed;
            }

            // Viewport single-key shortcuts when hovered & no text input active
            if (hovered && !nav_flying_ && !io.WantTextInput && !io.KeyCtrl && !io.KeySuper)
            {
                auto &inp = engine_->input();
                if (inp.keyPressed(SDL_SCANCODE_Q)) gizmo_settings_.mode = GizmoMode::Select;
                if (inp.keyPressed(SDL_SCANCODE_W)) gizmo_settings_.mode = GizmoMode::Translate;
                if (inp.keyPressed(SDL_SCANCODE_E)) gizmo_settings_.mode = GizmoMode::Rotate;
                if (inp.keyPressed(SDL_SCANCODE_R)) gizmo_settings_.mode = GizmoMode::Scale;
                if (inp.keyPressed(SDL_SCANCODE_X))
                {
                    gizmo_settings_.space = (gizmo_settings_.space == GizmoSpace::World)
                                                ? GizmoSpace::Local
                                                : GizmoSpace::World;
                }
                if (inp.keyPressed(SDL_SCANCODE_F)) focusSelection();
                if (inp.keyPressed(SDL_SCANCODE_1)) camera_.snapPresetView(io.KeyShift ? -1 : 1);
                if (inp.keyPressed(SDL_SCANCODE_3)) camera_.snapPresetView(io.KeyShift ? -3 : 3);
                if (inp.keyPressed(SDL_SCANCODE_7)) camera_.snapPresetView(io.KeyShift ? -7 : 7);
                if (inp.keyPressed(SDL_SCANCODE_5)) camera_.orthographic = !camera_.orthographic;
            }
        }

        void Viewport3D::pickSceneAt(ImVec2 mouse_pos, ImVec2 vp_pos, ImVec2 vp_size, bool additive)
        {
            if (!engine_ || !selection_) return;
            ECS::World &world = engine_->world();
            const bool z01 = engine_->device() && engine_->device()->info().clip_depth_zero_to_one;
            const Math::Ray ray = camera_.screenRay(mouse_pos, vp_pos, vp_size, z01);

            ECS::Entity best_entity = ECS::nullEntity();
            float best_t = 1e30f;

            for (ECS::Entity e : world.entities())
            {
                if (!isAuthoredNode(world, e) || !isVisibleInTree(world, e)) continue;
                const auto *meta = metaOf(world, e);
                if (!meta || meta->locked || isNodeKind2D(meta->kind)) continue;

                const Math::Mat4 wm = computeEntityWorldMatrix(world, e);
                if (const auto *mc = world.getComponent<ECS::MeshComponent>(e))
                {
                    if (mc->model && mc->model->bounds.valid)
                    {
                        float box_t = 0.0f;
                        if (!rayAABB(ray, mc->model->bounds.transformed(wm), box_t) || box_t >= best_t)
                            continue;

                        bool hit_tri = false;
                        for (const auto &sub : mc->model->meshes)
                        {
                            for (size_t i = 0; i + 2 < sub.indices.size(); i += 3)
                            {
                                const auto &v0 = sub.vertices[sub.indices[i]];
                                const auto &v1 = sub.vertices[sub.indices[i + 1]];
                                const auto &v2 = sub.vertices[sub.indices[i + 2]];
                                const Math::Vec3 p0 = (wm * Math::Vec4(v0.position[0], v0.position[1], v0.position[2], 1.0f)).xyz();
                                const Math::Vec3 p1 = (wm * Math::Vec4(v1.position[0], v1.position[1], v1.position[2], 1.0f)).xyz();
                                const Math::Vec3 p2 = (wm * Math::Vec4(v2.position[0], v2.position[1], v2.position[2], 1.0f)).xyz();
                                float tri_t = 0.0f;
                                if (rayTriangleMoller(ray, p0, p1, p2, tri_t) && tri_t < best_t)
                                {
                                    best_t = tri_t;
                                    best_entity = e;
                                    hit_tri = true;
                                }
                            }
                        }
                        (void)hit_tri;
                        continue;
                    }
                }

                if (const auto *gs = world.getComponent<ECS::GaussianSplatComponent>(e))
                {
                    const auto *cloud = gs->visible ? engine_->render().getOrLoadGaussianCloud(gs->source_path) : nullptr;
                    float t = 0.f;
                    if (cloud && rayAABB(ray, cloud->bounds().transformed(wm), t) && t < best_t)
                    {
                        best_t = t;
                        best_entity = e;
                    }
                    continue;
                }

                // Non-mesh spatial nodes (Lights, Cameras, Particle Emitters, Audio3D): screen-icon proximity pick
                ImVec2 sp;
                if (camera_.projectToScreen(wm.translation(), vp_pos, vp_size, z01, sp))
                {
                    const float dist2d = std::hypot(mouse_pos.x - sp.x, mouse_pos.y - sp.y);
                    const float depth = Math::length(wm.translation() - camera_.position());
                    if (dist2d <= 16.0f && depth < best_t)
                    {
                        best_t = depth;
                        best_entity = e;
                    }
                }
            }

            selection_->selectEntity(world, best_entity, additive);
        }

        void Viewport3D::drawOrientationGizmo(ImDrawList *dl, ImVec2 vp_pos, ImVec2 vp_size)
        {
            const ImVec2 center(vp_pos.x + vp_size.x - 48.0f, vp_pos.y + 48.0f);
            const float radius = 34.0f;
            dl->AddCircleFilled(center, radius + 5.0f, IM_COL32(20, 24, 30, 175), 28);
            dl->AddCircle(center, radius + 5.0f, Theme::kBorder, 28, 1.0f);

            const Math::Mat4 view = camera_.viewMatrix();
            struct AxisArm
            {
                Math::Vec3 dir;
                ImU32 col;
                const char *label;
                int preset;
                float depth;
                ImVec2 end;
            };
            AxisArm arms[3] = {
                {Math::Vec3(1, 0, 0), Theme::kAxisX, "X", 3, 0.0f, center},
                {Math::Vec3(0, 1, 0), Theme::kAxisY, "Y", 7, 0.0f, center},
                {Math::Vec3(0, 0, 1), Theme::kAxisZ, "Z", 1, 0.0f, center},
            };
            for (auto &a : arms)
            {
                const Math::Vec3 v = view.transformDirection(a.dir);
                a.depth = v.z;
                a.end = ImVec2(center.x + v.x * radius, center.y - v.y * radius);
            }
            std::sort(arms, arms + 3, [](const AxisArm &a, const AxisArm &b) { return a.depth < b.depth; });

            const ImVec2 mouse = ImGui::GetIO().MousePos;
            for (const auto &a : arms)
            {
                dl->AddLine(center, a.end, a.col, 2.2f);
                dl->AddCircleFilled(a.end, 7.5f, a.col, 14);
                const ImVec2 ts = ImGui::CalcTextSize(a.label);
                dl->AddText(ImVec2(a.end.x - ts.x * 0.5f, a.end.y - ts.y * 0.5f), IM_COL32(15, 18, 22, 255), a.label);
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
                    std::hypot(mouse.x - a.end.x, mouse.y - a.end.y) <= 9.0f)
                {
                    camera_.snapPresetView(a.preset);
                }
            }
        }

        void Viewport3D::drawTopLeftHud(ImDrawList *dl, ImVec2 vp_pos, ImVec2 vp_size, bool game_preview_mode)
        {
            bool has_game_overlay = game_preview_mode && engine_ &&
                                    (Game::activeCamera2D(engine_->world()) || Game::hasUICanvas(engine_->world()));
            if (game_preview_mode && engine_)
            {
                for (const auto &cb : engine_->render().commandBuffers(Render::CameraEvent::AfterPost))
                    if (cb && !cb->empty()) { has_game_overlay = true; break; }
                if (!has_game_overlay)
                {
                    for (const auto &cb : engine_->render().commandBuffers(Render::CameraEvent::Overlay))
                        if (cb && !cb->empty()) { has_game_overlay = true; break; }
                }
            }

            if (!game_preview_mode || !has_game_overlay)
            {
                const std::string mode_badge = game_preview_mode
                                                   ? "Game Camera Preview"
                                                   : (camera_.orthographic ? "Orthogonal [5]" : "Perspective [5]");
                const ImVec2 b_min(vp_pos.x + 10.0f, vp_pos.y + 10.0f);
                const ImVec2 t_sz = ImGui::CalcTextSize(mode_badge.c_str());
                const ImVec2 b_max(b_min.x + t_sz.x + 16.0f, b_min.y + t_sz.y + 8.0f);
                dl->AddRectFilled(b_min, b_max, IM_COL32(20, 24, 30, 195), 4.0f);
                dl->AddRect(b_min, b_max, game_preview_mode ? Theme::kSuccess : Theme::kBorder, 4.0f);
                dl->AddText(ImVec2(b_min.x + 8.0f, b_min.y + 4.0f),
                            game_preview_mode ? Theme::kSuccess : Theme::kText, mode_badge.c_str());

                if (game_preview_mode)
                {
                    bool has_cam = false;
                    engine_->world().each<ECS::CameraComponent>([&](ECS::Entity e, ECS::CameraComponent &) {
                        if (isVisibleInTree(engine_->world(), e)) has_cam = true;
                    });
                    if (!has_cam)
                    {
                        const char *msg = "No Camera3D in scene (falling back to Editor Camera)";
                        const ImVec2 msz = ImGui::CalcTextSize(msg);
                        dl->AddRectFilled(ImVec2(vp_pos.x + 10.0f, b_max.y + 6.0f),
                                          ImVec2(vp_pos.x + 26.0f + msz.x, b_max.y + 14.0f + msz.y),
                                          IM_COL32(45, 32, 18, 210), 4.0f);
                        dl->AddText(ImVec2(vp_pos.x + 18.0f, b_max.y + 10.0f), Theme::kWarning, msg);
                    }
                }

                if (engine_->render().settings().transparent_overdraw_view)
                {
                    const auto &od = engine_->render().stats().overdraw;
                    struct Stop { const char *lbl; ImU32 col; };
                    static constexpr Stop kStops[] = {
                        {"0.25x", IM_COL32(28, 72, 178, 255)},
                        {"1x",    IM_COL32(36, 118, 245, 255)},
                        {"2x",    IM_COL32(32, 215, 228, 255)},
                        {"4x",    IM_COL32(105, 232, 62, 255)},
                        {"6x",    IM_COL32(246, 152, 34, 255)},
                        {"8x",    IM_COL32(242, 54, 42, 255)},
                        {"12x+",  IM_COL32(246, 86, 232, 255)},
                    };
                    char summary[160];
                    std::snprintf(summary, sizeof(summary),
                                  "Overdraw  Fill %.2fx (raw %.2fx)  Peak %u  Hot(>4x) %.0f%%%s",
                                  od.effective_fill_ratio, od.raw_fill_ratio, od.max_layers,
                                  od.hot_tiles_pct, od.half_res_active ? "  [Half-Res]" : "");
                    const ImVec2 sum_sz = ImGui::CalcTextSize(summary);
                    const float legend_y = b_max.y + 6.0f;
                    const float box_w = std::max(sum_sz.x + 16.0f, 360.0f);
                    const float box_h = sum_sz.y + 26.0f;
                    const ImVec2 l0(vp_pos.x + 10.0f, legend_y);
                    const ImVec2 l1(l0.x + box_w, l0.y + box_h);
                    dl->AddRectFilled(l0, l1, IM_COL32(18, 22, 28, 212), 4.0f);
                    dl->AddRect(l0, l1, Theme::kWarning, 4.0f);
                    dl->AddText(ImVec2(l0.x + 8.0f, l0.y + 4.0f), Theme::kText, summary);
                    float sx = l0.x + 8.0f;
                    const float sy = l0.y + sum_sz.y + 9.0f;
                    for (const auto &st : kStops)
                    {
                        dl->AddRectFilled(ImVec2(sx, sy + 1.0f), ImVec2(sx + 10.0f, sy + 11.0f), st.col, 2.0f);
                        dl->AddText(ImVec2(sx + 13.0f, sy - 1.0f), Theme::kTextDim, st.lbl);
                        sx += ImGui::CalcTextSize(st.lbl).x + 22.0f;
                    }
                }
            }

            // The bottom edge is frequently the game's instruction or consent bar.
            if (showStatsOverlay && !has_game_overlay)
            {
                uint32_t alive_particles = 0;
                engine_->world().each<ECS::ParticleEmitterComponent>([&](ECS::Entity, ECS::ParticleEmitterComponent &pe) {
                    alive_particles += pe.alive_count;
                });
                const auto &rstats = engine_->render().stats();
                char stats_buf[256];
                if (rstats.overdraw.raw_fill_ratio > 0.01f)
                    std::snprintf(stats_buf, sizeof(stats_buf),
                                  "%s  |  %.0f FPS (%.2f ms)  |  Draws %u  |  Tris %u  |  Particles %u  |  Fill %.2fx%s",
                                  RHI::backendTypeName(engine_->device()->backend()),
                                  engine_->fps(), engine_->frameTimeMs(),
                                  rstats.draw_calls, rstats.triangles, alive_particles,
                                  rstats.overdraw.effective_fill_ratio,
                                  rstats.overdraw.half_res_active ? " [1/2]" : "");
                else if (rstats.trails > 0 || rstats.trail_segments > 0)
                    std::snprintf(stats_buf, sizeof(stats_buf),
                                  "%s  |  %.0f FPS (%.2f ms)  |  Draws %u  |  Tris %u  |  Particles %u  |  Trails %u (%u seg)",
                                  RHI::backendTypeName(engine_->device()->backend()),
                                  engine_->fps(), engine_->frameTimeMs(),
                                  rstats.draw_calls, rstats.triangles, alive_particles,
                                  rstats.trails, rstats.trail_segments);
                else
                    std::snprintf(stats_buf, sizeof(stats_buf),
                                  "%s  |  %.0f FPS (%.2f ms)  |  Draws %u  |  Tris %u  |  Particles %u",
                                  RHI::backendTypeName(engine_->device()->backend()),
                                  engine_->fps(), engine_->frameTimeMs(),
                                  rstats.draw_calls, rstats.triangles, alive_particles);
                const ImVec2 st_sz = ImGui::CalcTextSize(stats_buf);
                const ImVec2 s_min(vp_pos.x + 10.0f, vp_pos.y + vp_size.y - st_sz.y - 16.0f);
                const ImVec2 s_max(s_min.x + st_sz.x + 16.0f, vp_pos.y + vp_size.y - 8.0f);
                dl->AddRectFilled(s_min, s_max, IM_COL32(18, 22, 28, 190), 4.0f);
                dl->AddText(ImVec2(s_min.x + 8.0f, s_min.y + 4.0f), Theme::kTextDim, stats_buf);
            }
        }

    } // namespace Editor
} // namespace Genesis
