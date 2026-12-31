/*
 * Genesis Render Editor - Godot 4 Style Full-Featured Inspector Dock
 */
#include "editor/ui/inspector_dock.hpp"
#include "editor/ui/audio_mixer_panel.hpp"
#include "editor/ui/material_pass_info.hpp"
#include "editor/core/editor_commands.hpp"
#include "editor/ui/editor_theme.hpp"
#include "editor/ui/vfx_editor_widgets.hpp"
#include "editor/ui/animation_editor.hpp"
#include "editor/ui/nav_bt_editor.hpp"
#include "animation/animation_io.hpp"
#include "animation/animation_system.hpp"
#include "navigation/navigation_system.hpp"
#include "navigation/behavior_tree_system.hpp"
#include "audio/audio_server.hpp"
#include "assets/asset_pipeline.hpp"
#include "particles/particle_system.hpp"
#include "particles/vfx_asset.hpp"
#include "script/js_system.hpp"
#include "scene/world_2d_json.hpp"
#include "scene/terrain_json.hpp"
#include "scene/ui_layout_json.hpp"
#include "scene/vision_json.hpp"
#include "scene/prefab.hpp"
#include "scene/skeleton_json.hpp"

#include "imgui.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <string_view>

namespace Genesis
{
    namespace Editor
    {
        namespace
        {
            bool icontainsIns(const std::string &hay, const std::string &needle)
            {
                if (needle.empty()) return true;
                auto it = std::search(hay.begin(), hay.end(), needle.begin(), needle.end(),
                                      [](char a, char b) {
                                          return std::tolower((unsigned char)a) == std::tolower((unsigned char)b);
                                      });
                return it != hay.end();
            }

            std::string stripResPrefix(const std::string &path)
            {
                if (path.rfind("res://", 0) == 0) return path.substr(6);
                return path;
            }

            bool mediaText(const char *label, std::string &value, bool asset = false)
            {
                // Keep the draft in ImGui until commit; opening a stream on each keystroke is expensive.
                char buf[4096];
                std::snprintf(buf, sizeof(buf), "%s", value.c_str());
                const bool enter = ImGui::InputText(label, buf, sizeof(buf), ImGuiInputTextFlags_EnterReturnsTrue);
                if (asset && ImGui::BeginDragDropTarget())
                {
                    const auto *payload = ImGui::AcceptDragDropPayload("GENESIS_VFS_ASSET");
                    ImGui::EndDragDropTarget();
                    if (payload)
                    {
                        const auto path = stripResPrefix(static_cast<const char *>(payload->Data));
                        if (value == path) return false;
                        value = path;
                        return true;
                    }
                }
                if ((!enter && !ImGui::IsItemDeactivatedAfterEdit()) || value == buf) return false;
                value = buf;
                return true;
            }

            bool mediaNumber(const char *label, uint32_t &value, uint32_t min, uint32_t max)
            {
                ImGui::BeginDisabled(min == max);
                const bool changed = ImGui::DragScalar(label, ImGuiDataType_U32, &value, 1.f, &min, &max,
                                                       "%u", ImGuiSliderFlags_AlwaysClamp);
                ImGui::EndDisabled();
                return changed;
            }

            void seekFrame(ECS::SpriteAnimationComponent &sp, uint32_t frame)
            {
                sp.frame = sp.frame_id = std::min(frame, std::max(1u, sp.frame_count) - 1);
                sp.time = 0.f;
                sp.pingpong_dir = 1;
            }

            void seekFrame(ECS::VideoComponent &v, uint32_t frame)
            {
                // The animation system consumes frame_id != last_frame_id, including a seek to zero.
                v.frame_id = frame;
            }

            template <typename Media>
            bool drawMediaPlacement(Media &m)
            {
                if (!m.tree_visible) ImGui::TextDisabled("Hidden by scene tree");
                bool changed = ImGui::Checkbox("Visible", &m.visible);
                ImGui::SameLine();
                changed |= ImGui::Checkbox("Flip H", &m.flip_h);
                ImGui::SameLine();
                changed |= ImGui::Checkbox("Flip V", &m.flip_v);
                changed |= ImGui::Checkbox("Screen Space (2D)", &m.screen_space);
                changed |= ImGui::DragFloat(m.screen_space ? "Width (px)" : "Width (units)", &m.size,
                                            m.screen_space ? 1.f : 0.05f, 0.01f, 16384.f, "%.2f",
                                            ImGuiSliderFlags_AlwaysClamp);
                if (m.screen_space)
                {
                    changed |= ImGui::DragFloat2("Screen Position", &m.screen_position.x, 1.f);
                    changed |= ImGui::DragFloat("Rotation (deg)", &m.rotation_degrees, 0.5f);
                    changed |= ImGui::DragInt("Z Index", &m.z_index);
                }
                else
                {
                    changed |= ImGui::Checkbox("Billboard", &m.billboard);
                    ImGui::SameLine();
                    changed |= ImGui::Checkbox("Depth Test", &m.depth_test);
                }
                changed |= ImGui::ColorEdit4("Tint", &m.tint.r);
                return changed;
            }

            bool drawMediaControls(ECS::SpriteAnimationComponent &sp)
            {
                bool changed = mediaText("Atlas Texture", sp.texture, true);
                if (mediaText("Sequence", sp.sequence, true))
                {
                    sp.fps = sp.sequence.empty() ? 12.f : -1.f;
                    sp.use_sequence_loop = !sp.sequence.empty();
                    sp.play_mode = ECS::SpritePlayMode::Loop;
                    sp.loop = true;
                    changed = true;
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Sequence manifest (.sprite.json / .seq.json / .gseq.json)");
                if (changed)
                {
                    sp.initial_frame = sp.last_frame = sp.last_frame_id = 0;
                    seekFrame(sp, 0);
                }
                ImGui::BeginDisabled(!sp.sequence.empty());
                changed |= mediaNumber("Columns", sp.columns, 1, 64);
                changed |= mediaNumber("Rows", sp.rows, 1, 64);
                if (mediaNumber("Frame Count", sp.frame_count, 1, 4096))
                {
                    sp.initial_frame = std::min(sp.initial_frame, sp.frame_count - 1);
                    sp.frame = sp.frame_id = sp.last_frame = sp.last_frame_id = std::min(sp.frame_id, sp.frame_count - 1);
                    changed = true;
                }
                ImGui::EndDisabled();
                if (!sp.sequence.empty())
                {
                    bool inherit = sp.fps < 0;
                    if (ImGui::Checkbox("Use sequence timing", &inherit))
                    {
                        sp.fps = inherit ? -1.f : 12.f;
                        changed = true;
                    }
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Use per-frame durations or manifest FPS. Disable for uniform FPS.");
                    if (ImGui::Checkbox("Use sequence loop mode", &sp.use_sequence_loop))
                    {
                        if (sp.use_sequence_loop)
                        {
                            sp.play_mode = ECS::SpritePlayMode::Loop;
                            sp.loop = true;
                            sp.pingpong_dir = 1;
                        }
                        changed = true;
                    }
                }
                if (sp.fps >= 0.f)
                    changed |= ImGui::DragFloat("FPS", &sp.fps, 0.5f, 0.f, 240.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
                changed |= ImGui::DragFloat("Speed", &sp.speed, 0.05f, 0.f, 10.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
                const char *modes[] = {"Loop", "Ping-Pong", "Once", "Reverse"};
                int mode = int(sp.play_mode == ECS::SpritePlayMode::Loop && !sp.loop ? ECS::SpritePlayMode::Once : sp.play_mode);
                if (ImGui::Combo("Play Mode", &mode, modes, 4))
                {
                    sp.use_sequence_loop = false;
                    sp.play_mode = static_cast<ECS::SpritePlayMode>(mode);
                    sp.loop = sp.play_mode == ECS::SpritePlayMode::Loop;
                    sp.pingpong_dir = 1;
                    changed = true;
                }
                const auto last = std::max(1u, sp.frame_count) - 1;
                changed |= mediaNumber("Start Frame", sp.start_frame, 0, last);
                changed |= mediaNumber("End Frame (0 = all)", sp.end_frame, 0, last);
                if (mediaNumber("Initial Frame", sp.initial_frame, 0, last))
                {
                    seekFrame(sp, sp.initial_frame);
                    changed = true;
                }
                changed |= ImGui::Checkbox("Playing", &sp.playing);
                changed |= drawMediaPlacement(sp);
                return changed;
            }

            bool drawMediaControls(ECS::VideoComponent &v)
            {
                bool changed = mediaText("Video Path", v.path, true);
                if (changed)
                {
                    v.initial_frame = v.frame_id = v.last_frame_id = 0;
                    v.position = 0.f;
                    v.playback_id = 0;
                }
                changed |= mediaText("Poster Texture", v.poster, true);
                if (ImGui::SmallButton("Apply Import Defaults"))
                {
                    auto *assets = Assets::AssetPipeline::active();
                    const auto *asset = assets ? assets->findAsset(v.path) : nullptr;
                    if (asset && asset->import_type == Assets::ImportResourceType::VideoStream)
                    {
                        const auto params = assets->getImportParams(v.path);
                        v.loop = params.value("loop", v.loop);
                        v.speed = params.value("playback_speed", v.speed);
                        v.audio_enabled = params.value("audio_track", v.audio_enabled);
                        changed = true;
                    }
                    else ImGui::OpenPopup("##missing_video_import");
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Copy Loop, Speed and Audio from the imported video into this instance.");
                if (ImGui::BeginPopup("##missing_video_import"))
                {
                    ImGui::TextUnformatted("Assign an indexed Video Stream in Video Path first.");
                    ImGui::EndPopup();
                }
                if (ImGui::Button(v.playing ? "Pause" : "Play"))
                {
                    v.playing = !v.playing;
                    changed = true;
                }
                ImGui::SameLine();
                if (ImGui::Checkbox("Autoplay", &v.autoplay))
                {
                    v.playing = v.autoplay;
                    changed = true;
                }
                const char *modes[] = {"Once", "Loop"};
                int mode = v.loop ? 1 : 0;
                if (ImGui::Combo("Play Mode", &mode, modes, 2))
                {
                    v.loop = mode == 1;
                    changed = true;
                }
                changed |= ImGui::DragFloat("Speed", &v.speed, 0.05f, 0.f, 8.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
                if (mediaNumber("Initial Frame", v.initial_frame, 0, INT32_MAX))
                {
                    seekFrame(v, v.initial_frame);
                    changed = true;
                }
                changed |= ImGui::Checkbox("Audio", &v.audio_enabled);
                changed |= ImGui::SliderFloat("Volume", &v.volume, 0.f, 1.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
                changed |= mediaText("Bus", v.bus);
                // Changing output size can rebuild the decoder. Apply only the final value.
                int edge = int(std::min<uint32_t>(v.max_dimension, INT32_MAX));
                if (ImGui::InputInt("Max Dimension", &edge, 0, 0, ImGuiInputTextFlags_EnterReturnsTrue))
                {
                    v.max_dimension = uint32_t(std::clamp(edge, 0, 8192));
                    changed = true;
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Longest output edge in pixels (0 = native). Press Enter to apply.");
                changed |= ImGui::Checkbox("Keep Aspect", &v.keep_aspect);
                changed |= drawMediaPlacement(v);
                ImGui::TextDisabled("Video: %dx%d  %.2f fps  %s", v.width, v.height, v.fps,
                                    v.has_video ? "decoded" : (v.last_error.empty() ? "waiting" : "unavailable"));
                ImGui::TextDisabled("%.2f / %.2f s  Audio track: %s", v.position, v.duration, v.has_audio ? "yes" : "no");
                if (!v.last_error.empty())
                    ImGui::TextColored(ImVec4(1.f, 0.45f, 0.35f, 1.f), "%s", v.last_error.c_str());
                return changed;
            }

            bool drawColoredVec3(const char *id, Math::Vec3 &v, float speed, float reset_val)
            {
                bool changed = false;
                ImGui::PushID(id);
                const float total_w = ImGui::CalcItemWidth();
                const float btn_w = 18.0f;
                const float field_w = std::max(32.0f, (total_w - btn_w * 3.0f - 12.0f) / 3.0f);

                struct AxisSpec { const char *lbl; float *val; ImU32 col; };
                AxisSpec axes[3] = {
                    {"X", &v.x, Theme::kAxisX},
                    {"Y", &v.y, Theme::kAxisY},
                    {"Z", &v.z, Theme::kAxisZ},
                };
                for (int i = 0; i < 3; ++i)
                {
                    if (i > 0) ImGui::SameLine(0.0f, 4.0f);
                    ImGui::PushStyleColor(ImGuiCol_Button, axes[i].col);
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, axes[i].col);
                    ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(16, 18, 22, 255));
                    if (ImGui::Button(axes[i].lbl, ImVec2(btn_w, 0.0f)))
                    {
                        *axes[i].val = reset_val;
                        changed = true;
                    }
                    ImGui::PopStyleColor(3);
                    ImGui::SameLine(0.0f, 1.0f);
                    ImGui::SetNextItemWidth(field_w);
                    char fid[16]; std::snprintf(fid, sizeof(fid), "##v%d", i);
                    if (ImGui::DragFloat(fid, axes[i].val, speed, 0.0f, 0.0f, "%.2f"))
                        changed = true;
                }
                ImGui::PopID();
                return changed;
            }
        } // namespace

        void InspectorDock::initialize(Engine *engine,
                                       AssetPipelineBridge *asset_bridge,
                                       SelectionManager *selection,
                                       UndoRedoManager *undo_redo)
        {
            engine_ = engine;
            bridge_ = asset_bridge;
            selection_ = selection;
            undo_redo_ = undo_redo;
        }

        void InspectorDock::beginCompEditIfActivated(const ComponentDescriptor &desc, ECS::Entity entity)
        {
            if (ImGui::IsItemActivated() && engine_)
            {
                active_edit_uid_ = uidOf(engine_->world(), entity);
                active_comp_id_ = desc.id;
                active_before_json_ = desc.capture_json(*engine_, entity).dump();
            }
        }

        void InspectorDock::commitCompEditIfDeactivated(const ComponentDescriptor &desc,
                                                        ECS::Entity entity,
                                                        const char *action_label)
        {
            // Media groups also commit single-shot controls (combo, button and asset drop).
            const bool media = desc.id == "sprite" || desc.id == "video" || desc.id == "tilemap" ||
                               desc.id == "camera2d" || desc.id == "physics2d" || desc.id == "terrain3d" ||
                               desc.id == "ui_layout" || desc.id == "ui_widget";
            if ((media ? !ImGui::IsItemActive() : ImGui::IsItemDeactivatedAfterEdit()) && engine_ && undo_redo_)
            {
                const uint64_t uid = uidOf(engine_->world(), entity);
                if (active_edit_uid_ == uid && active_comp_id_ == desc.id && !active_before_json_.empty())
                {
                    const std::string before = active_before_json_;
                    const std::string after = desc.capture_json(*engine_, entity).dump();
                    if (before != after)
                    {
                        Engine *eng = engine_;
                        const std::string cid = desc.id;
                        undo_redo_->push(
                            action_label ? action_label : ("Modify " + desc.display_name),
                            [eng, uid, cid, before]() {
                                ECS::Entity c = findEntityByUid(eng->world(), uid);
                                if (const auto *d = findComponentDescriptor(cid))
                                    if (c.valid()) d->restore_json(*eng, c, nlohmann::json::parse(before, nullptr, false));
                            },
                            [eng, uid, cid, after]() {
                                ECS::Entity c = findEntityByUid(eng->world(), uid);
                                if (const auto *d = findComponentDescriptor(cid))
                                    if (c.valid()) d->restore_json(*eng, c, nlohmann::json::parse(after, nullptr, false));
                            });
                    }
                }
                active_before_json_.clear();
            }
        }

        void InspectorDock::drawMixerLink(const std::string &bus)
        {
            if (ImGui::SmallButton("Mixer") && onFocusAudioMixer) onFocusAudioMixer(bus);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Inspect audio bus '%s' in the mixer.", bus.c_str());
        }

        void InspectorDock::draw(AudioMixerPanel &mixer)
        {
            if (!ImGui::Begin("Inspector"))
            {
                ImGui::End();
                return;
            }
            if (selection_ && !selection_->inspectedAudioBus().empty() && engine_ && engine_->hasAudio())
            {
                mixer.drawInspector();
                ImGui::End();
                return;
            }
            if (!engine_ || !selection_ || selection_->empty())
            {
                ImGui::Spacing();
                ImGui::TextDisabled("Select a node in the Scene tree or Viewport to edit its properties.");
                ImGui::End();
                return;
            }

            ECS::World &world = engine_->world();
            ECS::Entity entity = selection_->primaryEntity(world);
            auto *meta = metaOf(world, entity);
            if (!entity.valid() || !world.isAlive(entity) || !meta)
            {
                ImGui::TextDisabled("Selected node is no longer valid.");
                ImGui::End();
                return;
            }

            if (selection_->count() > 1)
            {
                ImGui::TextColored(Theme::vec4(Theme::kAccentBright),
                                   "%zu nodes selected (inspecting primary node)", selection_->count());
                ImGui::Separator();
            }

            drawNodeHeader(entity, *meta);
            ImGui::Separator();

            const auto *sprite = world.getComponent<ECS::SpriteAnimationComponent>(entity);
            const auto *video = world.getComponent<ECS::VideoComponent>(entity);
            const bool world2d = world.hasComponent<ECS::TileMapComponent>(entity) ||
                world.hasComponent<ECS::Camera2DComponent>(entity) || world.hasComponent<ECS::Body2DComponent>(entity) ||
                world.hasComponent<ECS::UILayoutComponent>(entity) || world.hasComponent<ECS::UIWidgetComponent>(entity);
            if (isNodeKind2D(meta->kind) && !sprite && !video && !world2d)
                drawCanvasItem2DSection(entity, *meta);
            else if (!isNodeKind2D(meta->kind) || (sprite && !sprite->screen_space) || (video && !video->screen_space))
                drawTransform3DSection(entity);

            if (!isNodeKind2D(meta->kind))
                drawParametricMotionSection(entity, *meta);

            // Render all attached ECS components with right-aligned `[X]` remove button!
            for (const auto &desc : allComponentDescriptors())
            {
                if (!desc.has(*engine_, entity)) continue;
                ImGui::PushID(desc.id.c_str());
                bool removed = false;
                const bool open = drawComponentHeader(desc, entity, removed);
                if (!removed && open)
                {
                    ImGui::Indent(6.0f);
                    drawComponentBody(desc, entity);
                    ImGui::Unindent(6.0f);
                    ImGui::Spacing();
                }
                ImGui::PopID();
                if (removed) break;
            }

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            ImGui::PushStyleColor(ImGuiCol_Button, Theme::kAccentDim);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Theme::kAccent);
            if (ImGui::Button("+  Add Component...", ImVec2(-1.0f, 30.0f)))
            {
                add_comp_search_.clear();
                ImGui::OpenPopup("##add_component_popup");
            }
            ImGui::PopStyleColor(2);

            drawAddComponentPopup(entity);
            ImGui::End();
        }

        void InspectorDock::edit(ECS::Entity entity, const char *path, const nlohmann::json &value)
        {
            if (!editProperty(*engine_, *undo_redo_, entity, path, value, ImGui::IsAnyItemActive()) && onLog)
                onLog(std::string("Invalid or conflicting value for ") + path);
        }

        void InspectorDock::drawNodeHeader(ECS::Entity entity, EditorMetaComponent &meta)
        {
            ECS::World &world = engine_->world();
            ImDrawList *dl = ImGui::GetWindowDrawList();
            const ImVec2 ipos = ImGui::GetCursorScreenPos();
            Theme::drawIcon(dl, Theme::iconForNodeKind(meta.kind),
                            ImVec2(ipos.x + 11.0f, ipos.y + 11.0f), 17.0f, Theme::colorForNodeKind(meta.kind));
            ImGui::Dummy(ImVec2(22.0f, 22.0f));
            ImGui::SameLine();

            std::string cur_name = world.entityName(entity);
            char nbuf[128] = {};
            std::snprintf(nbuf, sizeof(nbuf), "%s", cur_name.c_str());
            ImGui::SetNextItemWidth(std::max(80.0f, ImGui::GetContentRegionAvail().x - 114.0f));
            if (ImGui::InputText("##node_name", nbuf, sizeof(nbuf), ImGuiInputTextFlags_EnterReturnsTrue))
            {
                edit(entity, "node.name", nbuf[0] ? nbuf : "Node");
            }
            ImGui::SameLine();
            bool vis = meta.visible;
            if (ImGui::Checkbox("Vis", &vis)) edit(entity, "node.visible", vis);
            ImGui::SameLine();
            bool locked = meta.locked;
            if (ImGui::Checkbox("Lock", &locked)) edit(entity, "node.locked", locked);
            ImGui::TextDisabled("%s  |  UID #%llu", nodeKindName(meta.kind), (unsigned long long)meta.uid);
        }

        void InspectorDock::drawTransform3DSection(ECS::Entity entity)
        {
            ECS::World &world = engine_->world();
            auto *tc = world.getComponent<ECS::TransformComponent>(entity);
            if (!tc) return;

            if (!ImGui::CollapsingHeader("Transform 3D", ImGuiTreeNodeFlags_DefaultOpen))
                return;

            ImGui::Indent(6.0f);
            auto pos = tc->position;
            ImGui::TextDisabled("Position");
            if (drawColoredVec3("pos3d", pos, 0.05f, 0.0f))
                edit(entity, "transform.position", {pos.x, pos.y, pos.z});

            auto euler = tc->eulerAnglesDegrees();
            ImGui::TextDisabled("Rotation (deg)");
            if (drawColoredVec3("rot3d", euler, 0.5f, 0.0f))
            {
                ECS::TransformComponent tmp;
                tmp.setEulerDegrees(euler.x, euler.y, euler.z);
                const auto &q = tmp.rotation;
                edit(entity, "transform.rotation", {q.x, q.y, q.z, q.w});
            }

            auto scale = tc->scale;
            ImGui::TextDisabled("Scale");
            if (drawColoredVec3("scl3d", scale, 0.02f, 1.0f))
                edit(entity, "transform.scale", {scale.x, scale.y, scale.z});
            ImGui::Unindent(6.0f);
            ImGui::Spacing();
        }

        void InspectorDock::drawCanvasItem2DSection(ECS::Entity entity, EditorMetaComponent &meta)
        {
            if (!ImGui::CollapsingHeader("CanvasItem 2D", ImGuiTreeNodeFlags_DefaultOpen))
                return;
            ImGui::Indent(6.0f);
            auto pos = meta.canvas_pos, size = meta.canvas_size, scale = meta.canvas_scale;
            auto rot = meta.canvas_rot_deg;
            auto z = meta.z_index;
            auto color = meta.canvas_color;
            if (ImGui::DragFloat2("Position (px)", &pos.x, 1.0f)) edit(entity, "canvas.position", {pos.x, pos.y});
            if (ImGui::DragFloat("Rotation (deg)", &rot, 0.5f, -360.0f, 360.0f)) edit(entity, "canvas.rotation", rot);
            if (ImGui::DragFloat2("Size (px)", &size.x, 1.0f, 4.0f, 4096.0f)) edit(entity, "canvas.size", {size.x, size.y});
            if (ImGui::DragFloat2("Scale", &scale.x, 0.02f, 0.05f, 20.0f)) edit(entity, "canvas.scale", {scale.x, scale.y});
            if (ImGui::DragInt("Z Index", &z, 1, -100, 100)) edit(entity, "canvas.z_index", z);
            if (ImGui::ColorEdit4("Modulate Color", &color.r))
                edit(entity, "canvas.color", {color.r, color.g, color.b, color.a});

            if (meta.kind == EditorNodeKind::Label2D)
            {
                char tbuf[256] = {};
                std::snprintf(tbuf, sizeof(tbuf), "%s", meta.canvas_text.c_str());
                if (ImGui::InputText("HUD Text", tbuf, sizeof(tbuf))) edit(entity, "canvas.text", tbuf);
                auto font = meta.canvas_font_size;
                if (ImGui::SliderFloat("Font Size", &font, 10.0f, 96.0f)) edit(entity, "canvas.font_size", font);
            }
            else if (meta.kind == EditorNodeKind::Sprite2D)
            {
                char pbuf[256] = {};
                std::snprintf(pbuf, sizeof(pbuf), "%s", meta.canvas_texture.c_str());
                if (ImGui::InputText("Sprite Texture", pbuf, sizeof(pbuf)))
                    meta.canvas_texture = pbuf;
                if (ImGui::BeginDragDropTarget())
                {
                    if (const ImGuiPayload *pl = ImGui::AcceptDragDropPayload("GENESIS_VFS_ASSET"))
                        meta.canvas_texture = stripResPrefix(std::string((const char *)pl->Data));
                    ImGui::EndDragDropTarget();
                }
            }
            ImGui::Unindent(6.0f);
            ImGui::Spacing();
        }

        void InspectorDock::drawParametricMotionSection(ECS::Entity /*entity*/, EditorMetaComponent &meta)
        {
            const ImGuiTreeNodeFlags flags = meta.motion.enabled ? ImGuiTreeNodeFlags_DefaultOpen : 0;
            if (!ImGui::CollapsingHeader("Parametric Motion (Runtime Track)", flags))
                return;
            ImGui::Indent(6.0f);
            ImGui::Checkbox("Enable Parametric Motion", &meta.motion.enabled);
            if (meta.motion.enabled)
            {
                ImGui::DragFloat3("Center / Base Pos", &meta.motion.center.x, 0.05f);
                ImGui::DragFloat("Radius X", &meta.motion.radius_x, 0.05f, -50.0f, 50.0f);
                ImGui::DragFloat("Radius Z", &meta.motion.radius_z, 0.05f, -50.0f, 50.0f);
                ImGui::DragFloat("Angular Speed (rad/s)", &meta.motion.angular_speed, 0.05f, -20.0f, 20.0f);
                ImGui::DragFloat("Bob Y Amplitude", &meta.motion.bob_amplitude, 0.02f, -20.0f, 20.0f);
                ImGui::DragFloat("Bob Y Speed (rad/s)", &meta.motion.bob_speed, 0.05f, 0.0f, 30.0f);
                ImGui::DragFloat("Yaw Spin (deg/s)", &meta.motion.yaw_deg_per_sec, 1.0f, -720.0f, 720.0f);
            }
            ImGui::Unindent(6.0f);
            ImGui::Spacing();
        }

        bool InspectorDock::drawComponentHeader(const ComponentDescriptor &desc,
                                                ECS::Entity entity,
                                                bool &out_removed)
        {
            out_removed = false;
            const float avail_w = ImGui::GetContentRegionAvail().x;
            const ImVec2 header_pos = ImGui::GetCursorScreenPos();

            const bool open = ImGui::CollapsingHeader(
                desc.display_name.c_str(),
                ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_AllowItemOverlap);

            // Right-aligned `[X]` direct component removal button!
            ImGui::SetCursorScreenPos(ImVec2(header_pos.x + avail_w - 24.0f, header_pos.y + 2.0f));
            ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(58, 34, 38, 195));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Theme::kDanger);
            if (ImGui::Button("X##rm_comp", ImVec2(20.0f, 19.0f)))
            {
                const uint64_t uid = uidOf(engine_->world(), entity);
                const std::string cid = desc.id;
                const std::string cname = desc.display_name;
                const std::string snap_json = desc.capture_json(*engine_, entity).dump();

                desc.remove(*engine_, entity);
                out_removed = true;

                Engine *eng = engine_;
                undo_redo_->push(
                    "Remove " + cname,
                    [eng, uid, cid, snap_json]() {
                        ECS::Entity c = findEntityByUid(eng->world(), uid);
                        if (const auto *d = findComponentDescriptor(cid))
                            if (c.valid()) d->restore_json(*eng, c, nlohmann::json::parse(snap_json, nullptr, false));
                    },
                    [eng, uid, cid]() {
                        ECS::Entity c = findEntityByUid(eng->world(), uid);
                        if (const auto *d = findComponentDescriptor(cid))
                            if (c.valid()) d->remove(*eng, c);
                    });
                if (onLog) onLog("Removed component '" + cname + "'");
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Remove %s component (Cmd+Z to restore)", desc.display_name.c_str());
            ImGui::PopStyleColor(2);
            return open;
        }

        void InspectorDock::drawComponentBody(const ComponentDescriptor &desc, ECS::Entity entity)
        {
            ECS::World &world = engine_->world();
            auto track = [&](const char *lbl = nullptr) {
                beginCompEditIfActivated(desc, entity);
                commitCompEditIfDeactivated(desc, entity, lbl);
            };

            if (desc.id == "gaussian_splat")
            {
                const auto &gs = *world.getComponent<ECS::GaussianSplatComponent>(entity);
                auto path = gs.source_path;
                if (mediaText("Point cloud", path, true))
                {
                    if (path.empty() || Assets::defaultImportTypeForPath(path) == Assets::ImportResourceType::GaussianSplat)
                        edit(entity, "gaussian_splat.path", path);
                    else if (onLog) onLog("Expected a PLY, SPLAT or SPZ file");
                }
                auto &rs = engine_->render();
                if (ImGui::SmallButton("Reload")) rs.reloadGaussianCloud(gs.source_path);
                std::string error;
                const auto *cloud = rs.getOrLoadGaussianCloud(gs.source_path, &error);
                if (cloud)
                {
                    ImGui::SameLine();
                    ImGui::TextDisabled("%zu points, SH %u", cloud->count(), cloud->shDegree());
                }
                if (!error.empty()) ImGui::TextWrapped("%s%s", cloud ? "Using last valid cloud. " : "", error.c_str());
                auto toggle = [&](const char *label, const char *key, bool value) {
                    if (ImGui::Checkbox(label, &value)) edit(entity, key, value);
                };
                auto scalar = [&](const char *label, const char *key, float value, float step, float hi) {
                    if (ImGui::DragFloat(label, &value, step, 0.f, hi, "%.4f", ImGuiSliderFlags_AlwaysClamp))
                        edit(entity, key, value);
                };
                toggle("Visible", "gaussian_splat.visible", gs.visible);
                scalar("Size", "gaussian_splat.size_scale", gs.size_scale, .01f, 100.f);
                scalar("Opacity", "gaussian_splat.opacity_scale", gs.opacity_scale, .01f, 4.f);
                scalar("Max radius (px)", "gaussian_splat.max_screen_radius", gs.max_screen_radius, 1.f, 8192.f);
                auto limit = gs.max_splats;
                if (mediaNumber("Point limit (0 = all)", limit, 0, UINT32_MAX / 2))
                    edit(entity, "gaussian_splat.max_splats", limit);
                scalar("LOD distance (0 = off)", "gaussian_splat.lod_distance", gs.lod_distance, .1f, 1e6f);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Use a progressively ordered cloud. Halve the point limit at 1x, 2x and 4x this distance from the pivot.");
                float sigma = gs.large_splat_sigma;
                if (ImGui::DragFloat("Large splat sigma", &sigma, .01f, 1.5f, 3.33f, "%.2f", ImGuiSliderFlags_AlwaysClamp))
                    edit(entity, "gaussian_splat.large_splat_sigma", sigma);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("3.33 keeps full quality. Lower values trim large splat edges to reduce overdraw. Small and thin splats are preserved.");
                auto tint = gs.tint;
                if (ImGui::ColorEdit4("Tint", &tint.r)) edit(entity, "gaussian_splat.tint", {tint.r, tint.g, tint.b, tint.a});
                toggle("Depth test", "gaussian_splat.depth_test", gs.depth_test);
                toggle("Depth sort", "gaussian_splat.sort", gs.sort);
                toggle("Anisotropic", "gaussian_splat.anisotropic", gs.anisotropic);
                toggle("Use colors", "gaussian_splat.colored", gs.colored);
                toggle("Spherical harmonics", "gaussian_splat.evaluate_sh", gs.evaluate_sh);
                toggle("sRGB to linear", "gaussian_splat.srgb_to_linear", gs.srgb_to_linear);
                scalar("EWA filter", "gaussian_splat.eps2d", gs.eps2d, .001f, 4.f);
                scalar("Near plane", "gaussian_splat.near_plane", gs.near_plane, .0001f, 10.f);
                scalar("Alpha cutoff", "gaussian_splat.alpha_cutoff", gs.alpha_cutoff, .0001f, 1.f);
                scalar("Max alpha", "gaussian_splat.max_alpha", gs.max_alpha, .001f, 1.f);
            }
            else if (desc.id == "tilemap" || desc.id == "camera2d" || desc.id == "physics2d" || desc.id == "terrain3d")
            {
                const auto uid = uidOf(world, entity);
                bool pending = active_edit_uid_ == uid && active_comp_id_ == desc.id && !active_before_json_.empty();
                auto begin = [&] {
                    if (pending) return;
                    active_edit_uid_ = uid;
                    active_comp_id_ = desc.id;
                    active_before_json_ = desc.capture_json(*engine_, entity).dump();
                    pending = true;
                };
                // Copy individual controls only. Large cell arrays are captured once per edit.
                auto edit = [&](auto &field, auto widget) {
                    auto value = field;
                    if (widget(value)) { begin(); field = std::move(value); }
                };
                constexpr auto flags = ImGuiSliderFlags_AlwaysClamp;
                auto vec = [&](const char *label, Math::Vec2 &v, float lo = -1e7f) {
                    edit(v, [&](auto &p) { return ImGui::DragFloat2(label, &p.x, 1.f, lo, 1e7f, "%.2f", flags); });
                };
                auto toggle = [&](const char *label, bool &v) {
                    edit(v, [&](bool &b) { return ImGui::Checkbox(label, &b); });
                };
                auto visual = [&](auto &v) {
                    toggle("Visible", v.visible);
                    vec("Position", v.position);
                    edit(v.z_index, [&](int &n) { return ImGui::DragInt("Z Index", &n, 1, -100000, 100000, "%d", flags); });
                    edit(v.texture, [](auto &s) { return mediaText("Texture", s, true); });
                    edit(v.tint, [](auto &c) { return ImGui::ColorEdit4("Tint", &c.r); });
                };
                ImGui::BeginGroup();
                if (desc.id == "terrain3d")
                {
                    auto &t = *world.getComponent<ECS::Terrain3DComponent>(entity);
                    toggle("Stream terrain", t.enabled);
                    toggle("Jolt terrain collision", t.collision);
                    toggle("Vegetation", t.vegetation);
                    auto integer = [&](const char *label, int &v, int lo, int hi) {
                        edit(v, [&](int &n) { return ImGui::DragInt(label,&n,1,lo,hi,"%d",flags); });
                    };
                    integer("Seed", t.seed, 0, 1000000);
                    integer("Radius (tiles)", t.radius, 1, 4);
                    integer("Tiles per frame", t.budget, 1, 12);
                    integer("Tree density", t.density, 0, 64);
                    edit(t.amplitude, [&](float &v) { return ImGui::DragFloat("Height",&v,.05f,0,16,"%.2f",flags); });
                    ImGui::Text("Center %d, %d   Tiles %d   Pending %d",t.center.first,t.center.second,t.visible_tiles,t.pending);
                    ImGui::Text("Trees %d   Loaded %d   Evicted %d",t.trees,t.total_loaded,t.total_evicted);
                    if (engine_->hasPhysics())
                        ImGui::Text("Physics %s   Terrain colliders %zu",engine_->physics().activeBackend(),engine_->physics().terrainColliderCount());
                    ImGui::TextWrapped("16-unit tiles follow the game camera. Dynamic bodies pin collision tiles. Only translation moves the terrain.");
                }
                else if (desc.id == "tilemap")
                {
                    auto &m = *world.getComponent<ECS::TileMapComponent>(entity);
                    visual(m);
                    ImGui::Button("Drop .tilemap.json to replace terrain");
                    if (ImGui::BeginDragDropTarget())
                    {
                        const auto *payload = ImGui::AcceptDragDropPayload("GENESIS_VFS_ASSET");
                        ImGui::EndDragDropTarget();
                        if (payload)
                        {
                            try
                            {
                                const auto path = stripResPrefix(static_cast<const char *>(payload->Data));
                                std::string text;
                                if (!engine_->assets().loadText(path, text)) throw std::invalid_argument("Cannot read map");
                                const auto doc = nlohmann::json::parse(text);
                                if (!doc.contains("tiles")) throw std::invalid_argument("Expected generated .tilemap.json");
                                auto imported = doc.get<ECS::TileMapComponent>();
                                imported.position = m.position;
                                imported.z_index = m.z_index;
                                imported.visible = m.visible;
                                imported.tree_visible = m.tree_visible;
                                imported.tint = m.tint;
                                imported.solid = m.solid;
                                begin();
                                m = std::move(imported);
                                if (onLog) onLog("Imported terrain from " + path + " (object markers excluded)");
                            }
                            catch (const std::exception &ex)
                            {
                                if (onLog) onLog(std::string("TileMap import failed: ") + ex.what());
                            }
                        }
                    }
                    toggle("Solid tiles", m.solid);
                    int dims[] = {m.columns, m.rows};
                    if (ImGui::InputInt2("Grid (W, H)", dims, ImGuiInputTextFlags_EnterReturnsTrue))
                    {
                        begin();
                        if (!m.resize(dims[0], dims[1])) ImGui::SetTooltip("Maximum side 2048, total 1048576 tiles");
                    }
                    edit(m.tile_size, [&](int &s) { return ImGui::DragInt("Tile size", &s, 1, 1, 4096, "%d", flags); });
                    int atlas[] = {m.atlas_columns, m.atlas_rows};
                    if (ImGui::DragInt2("Atlas (W, H)", atlas, 1, 1, 256, "%d", flags))
                    {
                        if (*std::max_element(m.cells.begin(), m.cells.end()) <= atlas[0] * atlas[1])
                        {
                            begin();
                            m.atlas_columns = atlas[0];
                            m.atlas_rows = atlas[1];
                            if (m.one_way_id > atlas[0] * atlas[1]) m.one_way_id = 0;
                        }
                        else ImGui::SetTooltip("Erase higher tile IDs before shrinking the atlas");
                    }
                    auto &brush = metaOf(world, entity)->tile_brush;
                    const int last = std::min(65535, m.atlas_columns * m.atlas_rows);
                    edit(m.one_way_id, [&](int &id) {
                        return ImGui::DragInt("One-way ID", &id, 1, 0, last, id ? "%d" : "Off (0)", flags);
                    });
                    brush = std::clamp(brush, 1, last);
                    ImGui::DragInt("Brush ID", &brush, 1, 1, last, "%d", flags);
                    ImGui::TextWrapped("2D canvas: Shift + drag to paint, Alt + drag to erase. Tile IDs start at 1.");
                }
                else if (desc.id == "physics2d")
                {
                    auto &b = *world.getComponent<ECS::Body2DComponent>(entity);
                    visual(b);
                    toggle("Dynamic", b.dynamic);
                    toggle("Sensor", b.sensor);
                    vec("Size", b.size, 1);
                    vec("Velocity", b.velocity);
                    edit(b.gravity, [&](float &g) { return ImGui::DragFloat("Gravity Y", &g, 10, -1e6f, 1e6f, "%.1f", flags); });
                    edit(b.restitution, [&](float &r) { return ImGui::SliderFloat("Bounce", &r, 0, 1, "%.2f", flags); });
                    if (ImGui::Button("Reset to spawn") || pending) b.started = false;
                    if (b.started) ImGui::Text("Live  %.1f, %.1f   %s", b.current.x, b.current.y, b.grounded ? "Grounded" : "");
                }
                else
                {
                    auto &c = *world.getComponent<ECS::Camera2DComponent>(entity);
                    toggle("Active", c.active);
                    vec("Center", c.center);
                    edit(c.zoom, [&](float &z) { return ImGui::DragFloat("Zoom", &z, 0.01f, 0.05f, 100.f, "%.2f", flags); });
                    edit(c.view_height, [&](float &h) { return ImGui::DragFloat("View height", &h, 1, 1, 32768, "%.1f", flags); });
                    edit(c.follow, [](auto &s) { return mediaText("Follow body", s); });
                    vec("Offset", c.offset);
                    toggle("Limit to bounds", c.bounded);
                    if (c.bounded)
                    {
                        vec("Min", c.bounds_min);
                        vec("Max", c.bounds_max);
                        for (int axis = 0; axis < 2; ++axis)
                        {
                            c.bounds_min[axis] = std::min(c.bounds_min[axis], 9999999.f);
                            c.bounds_max[axis] = std::max(c.bounds_max[axis], c.bounds_min[axis] + 1);
                        }
                    }
                    edit(c.background, [](auto &bg) { return ImGui::ColorEdit4("Background", &bg.r); });
                }
                ImGui::EndGroup();
                if (pending) commitCompEditIfDeactivated(desc, entity, nullptr);
            }
            else if (desc.id == "ui_layout")
            {
                auto &l = *world.getComponent<ECS::UILayoutComponent>(entity);
                const auto uid = uidOf(world, entity);
                bool pending = active_edit_uid_ == uid && active_comp_id_ == desc.id && !active_before_json_.empty();
                auto begin = [&] {
                    if (pending) return;
                    active_edit_uid_ = uid;
                    active_comp_id_ = desc.id;
                    active_before_json_ = desc.capture_json(*engine_, entity).dump();
                    pending = true;
                };
                auto editF = [&](auto &field, auto widget) {
                    auto value = field;
                    if (widget(value)) { begin(); field = std::move(value); }
                };
                constexpr auto flags = ImGuiSliderFlags_AlwaysClamp;
                ImGui::BeginGroup();
                editF(l.visible, [](bool &b) { return ImGui::Checkbox("Visible", &b); });
                static const char *kPresets[] = {
                    "Apply Anchor Preset...", "Top-Left", "Top-Center", "Top-Right",
                    "Center", "Bottom-Center", "Stretch Top", "Stretch Bottom", "Stretch Left", "Stretch Full"
                };
                int preset = 0;
                if (ImGui::Combo("Anchor Preset", &preset, kPresets, 10) && preset > 0)
                {
                    begin();
                    switch (preset)
                    {
                    case 1: l.anchor_min = {0, 0}; l.anchor_max = {0, 0}; l.pivot = {0, 0}; break;
                    case 2: l.anchor_min = {0.5f, 0}; l.anchor_max = {0.5f, 0}; l.pivot = {0.5f, 0}; break;
                    case 3: l.anchor_min = {1, 0}; l.anchor_max = {1, 0}; l.pivot = {1, 0}; break;
                    case 4: l.anchor_min = {0.5f, 0.5f}; l.anchor_max = {0.5f, 0.5f}; l.pivot = {0.5f, 0.5f}; break;
                    case 5: l.anchor_min = {0.5f, 1}; l.anchor_max = {0.5f, 1}; l.pivot = {0.5f, 1}; break;
                    case 6: l.anchor_min = {0, 0}; l.anchor_max = {1, 0}; l.pivot = {0, 0}; break;
                    case 7: l.anchor_min = {0, 1}; l.anchor_max = {1, 1}; l.pivot = {0, 1}; break;
                    case 8: l.anchor_min = {0, 0}; l.anchor_max = {0, 1}; l.pivot = {0, 0}; break;
                    case 9: l.anchor_min = {0, 0}; l.anchor_max = {1, 1}; l.pivot = {0, 0}; break;
                    }
                }
                editF(l.anchor_min, [&](Math::Vec2 &v) { return ImGui::DragFloat2("Anchor Min", &v.x, 0.01f, 0.f, 1.f, "%.2f", flags); });
                editF(l.anchor_max, [&](Math::Vec2 &v) { return ImGui::DragFloat2("Anchor Max", &v.x, 0.01f, 0.f, 1.f, "%.2f", flags); });
                l.anchor_max.x = std::max(l.anchor_min.x, l.anchor_max.x);
                l.anchor_max.y = std::max(l.anchor_min.y, l.anchor_max.y);
                editF(l.pivot, [&](Math::Vec2 &v) { return ImGui::DragFloat2("Pivot", &v.x, 0.01f, 0.f, 1.f, "%.2f", flags); });
                editF(l.offset, [&](Math::Vec2 &v) { return ImGui::DragFloat2("Offset", &v.x, 1.f, -1e6f, 1e6f, "%.1f", flags); });
                if (l.anchor_min.x < l.anchor_max.x || l.anchor_min.y < l.anchor_max.y)
                    editF(l.max_offset, [&](Math::Vec2 &v) { return ImGui::DragFloat2("End Inset", &v.x, 1.f, -1e6f, 1e6f, "%.1f", flags); });
                editF(l.size, [&](Math::Vec2 &v) { return ImGui::DragFloat2("Size", &v.x, 1.f, 0.f, 32768.f, "%.1f", flags); });
                static const char *kModes[] = {"Free", "Vertical", "Horizontal", "Grid"};
                int mode = (int)l.layout;
                if (ImGui::Combo("Layout", &mode, kModes, 4)) { begin(); l.layout = (ECS::UILayoutMode)mode; }
                if (l.layout == ECS::UILayoutMode::Vertical || l.layout == ECS::UILayoutMode::Horizontal)
                {
                    static const char *kAligns[] = {"Start", "Center", "End", "Stretch"};
                    int al = (int)l.align;
                    if (ImGui::Combo("Cross Align", &al, kAligns, 4)) { begin(); l.align = (ECS::UIAlign)al; }
                }
                if (l.layout == ECS::UILayoutMode::Grid)
                    editF(l.columns, [&](int &c) { return ImGui::DragInt("Columns", &c, 1, 1, 64, "%d", flags); });
                editF(l.padding, [&](Math::Vec2 &v) { return ImGui::DragFloat2("Padding", &v.x, 1.f, 0.f, 4096.f, "%.1f", flags); });
                editF(l.spacing, [&](float &s) { return ImGui::DragFloat("Spacing", &s, 0.5f, 0.f, 4096.f, "%.1f", flags); });
                editF(l.flex_grow, [&](float &g) { return ImGui::DragFloat("Flex Grow", &g, 0.1f, 0.f, 100.f, "%.2f", flags); });
                editF(l.clip_children, [](bool &b) { return ImGui::Checkbox("Clip Children", &b); });
                editF(l.scrollable, [](bool &b) { return ImGui::Checkbox("Scrollable", &b); });
                editF(l.z_index, [&](int &z) { return ImGui::DragInt("Z Index", &z, 1, -100000, 100000, "%d", flags); });
                if (l.layout_visible)
                    ImGui::TextDisabled("Rect  %.0f, %.0f  (%.0f x %.0f)", l.rect.x, l.rect.y, l.rect.z, l.rect.w);
                ImGui::EndGroup();
                if (pending) commitCompEditIfDeactivated(desc, entity, nullptr);
            }
            else if (desc.id == "ui_widget")
            {
                auto &w = *world.getComponent<ECS::UIWidgetComponent>(entity);
                const auto uid = uidOf(world, entity);
                bool pending = active_edit_uid_ == uid && active_comp_id_ == desc.id && !active_before_json_.empty();
                auto begin = [&] {
                    if (pending) return;
                    active_edit_uid_ = uid;
                    active_comp_id_ = desc.id;
                    active_before_json_ = desc.capture_json(*engine_, entity).dump();
                    pending = true;
                };
                auto editF = [&](auto &field, auto widget) {
                    auto value = field;
                    if (widget(value)) { begin(); field = std::move(value); }
                };
                constexpr auto flags = ImGuiSliderFlags_AlwaysClamp;
                ImGui::BeginGroup();
                if (!world.hasComponent<ECS::UILayoutComponent>(entity))
                {
                    ImGui::TextColored(Theme::vec4(Theme::kWarning), "Requires UILayout to position and render.");
                    if (ImGui::SmallButton("+ Add UILayout"))
                        world.addComponent<ECS::UILayoutComponent>(entity).tree_visible = isVisibleInTree(world, entity);
                }
                static const char *kKinds[] = {"Panel", "Label", "Button", "Image", "ProgressBar", "Toggle", "Slider", "TextInput"};
                int ki = (int)w.kind;
                if (ImGui::Combo("Widget Kind", &ki, kKinds, 8)) { begin(); w.kind = (ECS::UIWidgetKind)ki; }
                editF(w.id, [](std::string &s) { return mediaText("Widget ID", s); });
                editF(w.interactable, [](bool &b) { return ImGui::Checkbox("Interactable", &b); });
                if (w.kind != ECS::UIWidgetKind::Panel && w.kind != ECS::UIWidgetKind::Image)
                    editF(w.text, [](std::string &s) { return mediaText("Text", s); });
                if (w.kind == ECS::UIWidgetKind::TextInput)
                {
                    editF(w.placeholder, [](std::string &s) { return mediaText("Placeholder", s); });
                    editF(w.max_length, [&](int &m) { return ImGui::DragInt("Max Length", &m, 1, 1, 2048, "%d", flags); });
                }
                if (w.kind == ECS::UIWidgetKind::Image)
                {
                    editF(w.texture, [](std::string &s) { return mediaText("Texture", s, true); });
                    editF(w.preserve_aspect, [](bool &b) { return ImGui::Checkbox("Preserve Aspect", &b); });
                }
                if (w.kind == ECS::UIWidgetKind::Toggle)
                    editF(w.checked, [](bool &b) { return ImGui::Checkbox("Checked", &b); });
                if (w.kind == ECS::UIWidgetKind::ProgressBar || w.kind == ECS::UIWidgetKind::Slider)
                {
                    editF(w.min_value, [&](float &v) { return ImGui::DragFloat("Min", &v, 0.1f, -1e6f, 1e6f, "%.2f", flags); });
                    editF(w.max_value, [&](float &v) { return ImGui::DragFloat("Max", &v, 0.1f, -1e6f, 1e6f, "%.2f", flags); });
                    if (w.max_value < w.min_value) w.max_value = w.min_value;
                    editF(w.value, [&](float &v) { return ImGui::SliderFloat("Value", &v, w.min_value, w.max_value, "%.2f"); });
                    if (w.kind == ECS::UIWidgetKind::Slider)
                        editF(w.step, [&](float &s) { return ImGui::DragFloat("Step", &s, 0.05f, 0.f, 1e6f, "%.2f", flags); });
                }
                if (w.kind == ECS::UIWidgetKind::Label)
                {
                    static const char *kTAlign[] = {"Left", "Center", "Right"};
                    int ta = (int)w.align;
                    if (ImGui::Combo("Text Align", &ta, kTAlign, 3)) { begin(); w.align = (Text::TextAlign)ta; }
                }
                if (w.kind != ECS::UIWidgetKind::Panel && w.kind != ECS::UIWidgetKind::Image)
                    editF(w.font_size, [&](float &f) { return ImGui::DragFloat("Font Size", &f, 0.5f, 6.f, 256.f, "%.1f", flags); });
                editF(w.border_width, [&](float &b) { return ImGui::DragFloat("Border Width", &b, 0.25f, 0.f, 32.f, "%.1f", flags); });
                editF(w.bg_color, [](Math::Color &c) { return ImGui::ColorEdit4("Background", &c.r); });
                editF(w.hover_color, [](Math::Color &c) { return ImGui::ColorEdit4("Hover Color", &c.r); });
                editF(w.accent_color, [](Math::Color &c) { return ImGui::ColorEdit4("Accent Color", &c.r); });
                editF(w.border_color, [](Math::Color &c) { return ImGui::ColorEdit4("Border Color", &c.r); });
                editF(w.text_color, [](Math::Color &c) { return ImGui::ColorEdit4("Text / Tint", &c.r); });
                ImGui::EndGroup();
                if (pending) commitCompEditIfDeactivated(desc, entity, nullptr);
            }
            else if (desc.id == "prefab")
            {
                auto &p = *world.getComponent<ECS::PrefabInstanceComponent>(entity);
                ImGui::TextDisabled("Source");
                ImGui::SameLine();
                ImGui::TextWrapped("%s", p.source.empty() ? "<unlinked>" : p.source.c_str());
                const auto ov = Scene::computePrefabOverrides(*engine_, entity, asset_root_);
                ImGui::TextDisabled("Overrides: %zu member(s)", ov.is_object() ? ov.size() : 0u);
                if (ImGui::Button("Apply to Prefab") && onApplyPrefab) onApplyPrefab(entity);
                ImGui::SameLine();
                if (ImGui::Button("Revert") && onRevertPrefab) onRevertPrefab(entity);
                ImGui::SameLine();
                if (ImGui::Button("Unpack") && onUnpackPrefab) onUnpackPrefab(entity);
            }
            else if (desc.id == "mesh")
            {
                drawMeshAndMaterialEditor(entity);
            }
            else if (desc.id == "light")
            {
                auto *l = world.getComponent<ECS::LightComponent>(entity);
                if (!l) return;
                const char *types[] = {"Directional", "Point", "Spot"};
                int ti = (int)l->type;
                if (ImGui::Combo("Light Type", &ti, types, 3)) l->type = (ECS::LightType)ti;
                auto color = l->color;
                auto intensity = l->intensity, range = l->range;
                bool shadow = l->cast_shadow;
                if (ImGui::ColorEdit3("Light Color", &color.r))
                    edit(entity, "light.color", {color.r, color.g, color.b, color.a});
                if (ImGui::DragFloat("Intensity", &intensity, 0.05f, 0.0f, 100.0f))
                    edit(entity, "light.intensity", intensity);
                if (ImGui::Checkbox("Cast Shadow", &shadow)) edit(entity, "light.cast_shadow", shadow);
                if (l->type != ECS::LightType::Directional && ImGui::DragFloat("Range", &range, 0.1f, 0.1f, 250.0f))
                    edit(entity, "light.range", range);
                if (l->type == ECS::LightType::Spot)
                {
                    ImGui::SliderFloat("Inner Cone (deg)", &l->spot_inner_degrees, 1.0f, 89.0f); track();
                    ImGui::SliderFloat("Outer Cone (deg)", &l->spot_outer_degrees, 1.0f, 89.0f); track();
                }
            }
            else if (desc.id == "camera")
            {
                auto *c = world.getComponent<ECS::CameraComponent>(entity);
                if (!c) return;
                ImGui::Checkbox("Active Game Camera", &c->active);
                bool ortho = c->orthographic;
                auto fov = c->fov_degrees, size = c->ortho_size;
                if (ImGui::Checkbox("Orthographic", &ortho)) edit(entity, "camera.orthographic", ortho);
                if (!ortho)
                {
                    if (ImGui::SliderFloat("FOV (deg)", &fov, 15.0f, 130.0f)) edit(entity, "camera.fov", fov);
                }
                else if (ImGui::DragFloat("Ortho Size", &size, 0.1f, 0.1f, 500.0f))
                    edit(entity, "camera.ortho_size", size);
                ImGui::DragFloat("Near Plane", &c->near_plane, 0.01f, 0.005f, 50.0f); track();
                ImGui::DragFloat("Far Plane", &c->far_plane, 1.0f, 1.0f, 10000.0f); track();
                ImGui::DragFloat("Exposure", &c->exposure, 0.05f, 0.05f, 10.0f); track();
            }
            else if (desc.id == "camera_capture")
            {
                using namespace Scene::VisionJson;
                const auto &c = *world.getComponent<ECS::CameraCaptureComponent>(entity);
                auto toggle = [&](const char *label, const char *path, bool value) {
                    if (ImGui::Checkbox(label, &value)) edit(entity, path, value);
                };
                auto number = [&](const char *label, const char *path, int value, int lo, int hi) {
                    if (ImGui::DragInt(label, &value, 1, lo, hi, "%d", ImGuiSliderFlags_AlwaysClamp))
                        edit(entity, path, value);
                };
                toggle("Enabled", "camera_capture.enabled", c.enabled);
                number("Device", "camera_capture.device", c.device, 0, max_device);
                number("Width", "camera_capture.width", c.width, min_width, max_width);
                number("Height", "camera_capture.height", c.height, min_height, max_height);
                number("Capture FPS", "camera_capture.fps", c.fps, 1, max_fps);
                number("Inference FPS", "camera_capture.inference_fps", c.inference_fps, 1, max_fps);
                toggle("Mirror", "camera_capture.mirror", c.mirror);
                toggle("Background", "camera_capture.background", c.background);
                if (!c.tree_visible) ImGui::TextDisabled("Hidden by scene tree");
                ImGui::TextWrapped("%s: %s", c.live ? "Live" : "Offline", c.status.c_str());
                ImGui::Text("Frame %llu  (%d x %d)", (unsigned long long)c.frame_id, c.frame_width, c.frame_height);
            }
            else if (desc.id == "face_tracker" || desc.id == "hand_tracker")
            {
                auto settings = [&](const auto &tracker) {
                    bool enabled = tracker.enabled;
                    if (ImGui::Checkbox("Enabled", &enabled)) edit(entity, (desc.id + ".enabled").c_str(), enabled);
                    auto source = tracker.source;
                    if (mediaText("Camera source", source)) edit(entity, (desc.id + ".source").c_str(), source);
                    ImGui::TextDisabled("Empty = the scene's only active camera");
                };
                auto status = [](const auto &tracker) {
                    ImGui::Text("%s  |  Confidence %.2f", tracker.tracked ? "Tracked" : "Not tracked", tracker.confidence);
                    ImGui::Text("Frame %llu  |  %zu landmarks", (unsigned long long)tracker.frame_id, tracker.landmarks.size());
                };
                auto vector = [](const char *label, const Math::Vec3 &v) {
                    ImGui::Text("%s  %.3f, %.3f, %.3f", label, v.x, v.y, v.z);
                };
                if (desc.id == "face_tracker")
                {
                    const auto &f = *world.getComponent<ECS::FaceTrackerComponent>(entity);
                    settings(f);
                    float threshold = f.pucker_threshold;
                    if (ImGui::SliderFloat("Pucker threshold", &threshold, 0, 1, "%.2f", ImGuiSliderFlags_AlwaysClamp))
                        edit(entity, "face_tracker.pucker_threshold", threshold);
                    status(f);
                    ImGui::Text("%zu blendshapes", f.blendshapes.size());
                    ImGui::Text("Pucker %.2f (%s)  |  Funnel %.2f", f.pucker, f.puckering ? "on" : "off", f.funnel);
                    ImGui::Text("Jaw %.2f (%s)  |  Smile %.2f", f.jaw_open, f.mouth_open ? "open" : "closed", f.smile);
                    ImGui::Text("Blink: %s", f.blink ? "yes" : "no");
                    vector("Mouth", f.mouth_position);
                    vector("Direction", f.face_direction);
                }
                else
                {
                    const auto &h = *world.getComponent<ECS::HandTrackerComponent>(entity);
                    settings(h);
                    int index = h.hand_index;
                    if (ImGui::SliderInt("Hand index", &index, 0, 1, "%d", ImGuiSliderFlags_AlwaysClamp))
                        edit(entity, "hand_tracker.hand_index", index);
                    status(h);
                    ImGui::Text("Hand: %s  |  Gesture: %s", h.handedness.c_str(), h.gesture.c_str());
                    ImGui::Text("Pinch %.2f  |  Openness %.2f", h.pinch, h.openness);
                    vector("Index tip", h.index_tip);
                    vector("Velocity", h.velocity);
                }
            }
            else if (desc.id == "camera_controller")
            {
                auto *cc = world.getComponent<ECS::CameraControllerComponent>(entity);
                if (!cc) return;
                const char *modes[] = {"Orbit", "Fly", "None"};
                int mi = (int)cc->mode;
                if (ImGui::Combo("Mode", &mi, modes, 3))
                    cc->mode = (ECS::CameraControllerComponent::Mode)mi;
                ImGui::DragFloat3("Orbit Target", &cc->orbit_target.x, 0.05f); track();
                ImGui::DragFloat("Orbit Distance", &cc->orbit_distance, 0.1f, 0.2f, 300.0f); track();
                ImGui::DragFloat("Orbit Yaw (deg)", &cc->orbit_yaw_degrees, 0.5f, -360.0f, 360.0f); track();
                ImGui::DragFloat("Orbit Pitch (deg)", &cc->orbit_pitch_degrees, 0.5f, -89.0f, 89.0f); track();
                ImGui::DragFloat("Move Speed", &cc->move_speed, 0.1f, 0.1f, 100.0f); track();
            }
            else if (desc.id == "particles")
            {
                if (auto *pe = world.getComponent<ECS::ParticleEmitterComponent>(entity))
                    drawParticleEmitterEditor(entity, *pe);
            }
            else if (desc.id == "trail_renderer")
            {
                if (auto *tr = world.getComponent<ECS::TrailRendererComponent>(entity))
                    drawTrailRendererEditor(entity, *tr);
            }
            else if (desc.id == "animation_player")
            {
                if (auto *ap = world.getComponent<ECS::AnimationPlayerComponent>(entity))
                    drawAnimationPlayerEditor(entity, *ap);
            }
            else if (desc.id == "animation_tree")
            {
                if (auto *at = world.getComponent<ECS::AnimationTreeComponent>(entity))
                    drawAnimationTreeEditor(entity, *at);
            }
            else if (desc.id == "nav_mesh")
            {
                if (auto *nm = world.getComponent<ECS::NavMeshVolumeComponent>(entity))
                    drawNavMeshEditor(entity, *nm);
            }
            else if (desc.id == "nav_obstacle")
            {
                if (auto *no = world.getComponent<ECS::NavObstacleComponent>(entity))
                    drawNavObstacleEditor(entity, *no);
            }
            else if (desc.id == "nav_agent")
            {
                if (auto *na = world.getComponent<ECS::NavAgentComponent>(entity))
                    drawNavAgentEditor(entity, *na);
            }
            else if (desc.id == "behavior_tree")
            {
                if (auto *bt = world.getComponent<ECS::BehaviorTreeComponent>(entity))
                    drawBehaviorTreeEditor(entity, *bt);
            }
            else if (desc.id == "environment")
            {
                auto *env = world.getComponent<ECS::EnvironmentComponent>(entity);
                if (!env) return;
                ImGui::Checkbox("Show Skybox", &env->show_skybox);
                ImGui::SameLine();
                ImGui::Checkbox("Use IBL", &env->use_ibl);
                ImGui::DragFloat("IBL Intensity", &env->env_intensity, 0.02f, 0.0f, 10.0f); track();
                ImGui::DragFloat("Sky Rotation (deg)", &env->env_rotation_degrees, 0.5f, -360.0f, 360.0f); track();

                char hbuf[256] = {};
                std::snprintf(hbuf, sizeof(hbuf), "%s", env->hdr_equirect_path.c_str());
                if (ImGui::InputText("HDR Equirect", hbuf, sizeof(hbuf), ImGuiInputTextFlags_EnterReturnsTrue))
                {
                    env->hdr_equirect_path = hbuf;
                    env->ibl_dirty = true;
                }
                if (ImGui::BeginDragDropTarget())
                {
                    if (const ImGuiPayload *pl = ImGui::AcceptDragDropPayload("GENESIS_VFS_ASSET"))
                    {
                        env->hdr_equirect_path = stripResPrefix(std::string((const char *)pl->Data));
                        env->ibl_dirty = true;
                    }
                    ImGui::EndDragDropTarget();
                }
            }
            else if (desc.id == "rigidbody")
            {
                auto *rb = world.getComponent<ECS::RigidBodyComponent>(entity);
                if (!rb) return;
                const char *btypes[] = {"Static", "Dynamic", "Kinematic"};
                int bi = (int)rb->type;
                if (ImGui::Combo("Body Type", &bi, btypes, 3)) rb->type = (ECS::BodyType)bi;
                ImGui::DragFloat("Mass", &rb->mass, 0.05f, 0.001f, 1000.0f); track();
                ImGui::SliderFloat("Friction", &rb->friction, 0.0f, 2.0f); track();
                ImGui::SliderFloat("Restitution", &rb->restitution, 0.0f, 1.0f); track();
                ImGui::Checkbox("Use Gravity", &rb->use_gravity);
            }
            else if (desc.id == "collider")
            {
                auto *col = world.getComponent<ECS::ColliderComponent>(entity);
                if (!col) return;
                const char *shapes[] = {"Sphere", "Box", "Plane", "Capsule"};
                int si = (int)col->shape;
                if (ImGui::Combo("Shape", &si, shapes, 4)) col->shape = (ECS::ColliderShape)si;
                ImGui::DragFloat3("Half Extents", &col->half_extents.x, 0.05f, 0.01f, 500.0f); track();
                ImGui::DragFloat("Radius", &col->radius, 0.02f, 0.01f, 200.0f); track();
                ImGui::DragFloat("Height", &col->height, 0.05f, 0.01f, 200.0f); track();
                ImGui::DragFloat3("Center Offset", &col->center.x, 0.02f); track();
                ImGui::Checkbox("Is Trigger", &col->is_trigger);
            }
            else if (desc.id == "hinge")
            {
                auto *hj = world.getComponent<ECS::HingeJointComponent>(entity);
                if (!hj) return;
                ImGui::DragFloat3("World Anchor", &hj->anchor.x, 0.02f);
                ImGui::DragFloat3("Hinge Axis", &hj->axis.x, 0.02f);
                ImGui::Checkbox("Enable Limits", &hj->enable_limit);
                if (hj->enable_limit)
                {
                    ImGui::DragFloat("Min Angle (deg)", &hj->min_angle_degrees, 1.0f, -180.0f, 180.0f);
                    ImGui::DragFloat("Max Angle (deg)", &hj->max_angle_degrees, 1.0f, -180.0f, 180.0f);
                }
                ImGui::Checkbox("Enable Motor", &hj->enable_motor);
                if (hj->enable_motor)
                {
                    ImGui::DragFloat("Motor Speed", &hj->motor_speed, 0.1f);
                    ImGui::DragFloat("Motor Force", &hj->motor_force, 0.1f, 0.0f, 1000.0f);
                }
            }
            else if (desc.id == "text")
            {
                auto *txt = world.getComponent<ECS::TextComponent>(entity);
                if (!txt) return;
                char tbuf[256] = {};
                std::snprintf(tbuf, sizeof(tbuf), "%s", txt->text.c_str());
                if (ImGui::InputText("Text", tbuf, sizeof(tbuf))) txt->text = tbuf;
                ImGui::ColorEdit4("Color", &txt->color.r); track();
                ImGui::DragFloat("Size", &txt->size, 0.02f, 0.02f, 120.0f); track();
                ImGui::SliderFloat("Outline Width", &txt->outline, 0.0f, 0.4f); track();
                ImGui::Checkbox("Screen Space (2D)", &txt->screen_space);
                ImGui::SameLine();
                ImGui::Checkbox("Billboard", &txt->billboard);
                ImGui::DragFloat3("Offset", &txt->offset.x, 0.05f);
            }
            else if (desc.id == "sprite" || desc.id == "video")
            {
                const auto uid = uidOf(world, entity);
                auto edit = [&](auto *media) {
                    if (!media) return;
                    // Edit a draft so the first change is included in undo even for one-click edits.
                    auto draft = *media;
                    ImGui::BeginGroup();
                    const bool changed = drawMediaControls(draft);
                    ImGui::EndGroup();
                    const bool pending = active_edit_uid_ == uid && active_comp_id_ == desc.id && !active_before_json_.empty();
                    if (changed)
                    {
                        if (!pending)
                        {
                            active_edit_uid_ = uid;
                            active_comp_id_ = desc.id;
                            active_before_json_ = desc.capture_json(*engine_, entity).dump();
                        }
                        *media = std::move(draft);
                    }
                    if (pending || changed) commitCompEditIfDeactivated(desc, entity, nullptr);

                    // Preview seeks are separate from authoring the initial pose.
                    int frame = int(std::min<uint32_t>(media->frame_id, INT32_MAX));
                    if (ImGui::InputInt("Seek Frame", &frame, 0, 0, ImGuiInputTextFlags_EnterReturnsTrue))
                        seekFrame(*media, uint32_t(std::max(0, frame)));
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Press Enter to preview a frame. Initial Frame sets the saved pose.");
                    if (ImGui::SmallButton("Go to Start")) seekFrame(*media, media->initial_frame);
                };
                ImGui::PushID(int(entity.id));
                if (desc.id == "sprite") edit(world.getComponent<ECS::SpriteAnimationComponent>(entity));
                else edit(world.getComponent<ECS::VideoComponent>(entity));
                ImGui::PopID();
            }
            else if (desc.id == "script")
            {
                auto *sc = world.getComponent<ECS::ScriptComponent>(entity);
                if (!sc) return;
                char sbuf[256] = {};
                std::snprintf(sbuf, sizeof(sbuf), "%s", sc->script_path.c_str());
                auto unloadScript = [&]() {
                    if (sc->language == ECS::ScriptLanguage::Lua && engine_->hasScript())
                        engine_->script().unloadComponentScript(*sc);
                    else if (sc->language == ECS::ScriptLanguage::JavaScript && engine_->hasJS())
                        engine_->js().unloadComponentScript(*sc);
                    sc->loaded = false;
                };
                if (ImGui::InputText("Script Path", sbuf, sizeof(sbuf), ImGuiInputTextFlags_EnterReturnsTrue))
                {
                    unloadScript();
                    sc->script_path = sbuf;
                }
                if (ImGui::BeginDragDropTarget())
                {
                    if (const ImGuiPayload *pl = ImGui::AcceptDragDropPayload("GENESIS_VFS_ASSET"))
                    {
                        unloadScript();
                        sc->script_path = stripResPrefix(std::string((const char *)pl->Data));
                    }
                    ImGui::EndDragDropTarget();
                }
                ImGui::Checkbox("Enabled", &sc->enabled);
                ImGui::SameLine();
                if (ImGui::SmallButton("Reload Script"))
                {
                    unloadScript();
                    if (engine_->hasScript()) engine_->script().clearModuleCache();
                    if (engine_->hasJS()) engine_->js().clearModuleCache();
                }
            }
            else if (desc.id == "audio_player_3d")
            {
                auto *ap = world.getComponent<ECS::AudioStreamPlayer3DComponent>(entity);
                if (!ap) return;
                auto drawTransport = [&](auto *player) {
                    const bool active_play = player->playing && !player->paused;
                    if (ImGui::SmallButton(active_play ? "Pause" : "Play"))
                    {
                        if (!player->playing)
                        {
                            if (engine_->hasAudio()) engine_->audio().setPreviewMonitor(true);
                            player->playing = true;
                            player->paused = false;
                            player->play_requested = true;
                        }
                        else
                        {
                            player->paused = !player->paused;
                        }
                    }
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Stop"))
                    {
                        player->playing = false;
                        player->paused = false;
                        player->playback_position = 0.0;
                    }
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Restart"))
                    {
                        if (engine_->hasAudio()) engine_->audio().setPreviewMonitor(true);
                        player->seek_to_seconds = 0.0;
                        player->play_requested = true;
                        player->playing = true;
                        player->paused = false;
                    }
                    ImGui::SameLine();
                    drawMixerLink(player->bus);
                    const double total_len = player->stream ? player->stream->lengthSeconds() : 0.0;
                    float pos_f = static_cast<float>(player->playback_position);
                    if (total_len > 0.0)
                    {
                        char overlay[64];
                        std::snprintf(overlay, sizeof(overlay), "%.2f / %.2f s", pos_f, total_len);
                        if (ImGui::SliderFloat("Seek", &pos_f, 0.0f, static_cast<float>(total_len), overlay))
                            player->seek_to_seconds = static_cast<double>(pos_f);
                    }
                    else if (player->playing)
                    {
                        ImGui::TextDisabled("Time: %.2f s", pos_f);
                    }
                };
                auto drawBusCombo = [&](const char *label, std::string &bus_name) {
                    if (!engine_->hasAudio()) return;
                    auto &as = engine_->audio();
                    if (ImGui::BeginCombo(label, bus_name.c_str()))
                    {
                        const int bc = as.busCount();
                        for (int i = 0; i < bc; ++i)
                        {
                            const std::string bn = as.getBusName(i);
                            if (ImGui::Selectable(bn.c_str(), bn == bus_name)) bus_name = bn;
                        }
                        ImGui::EndCombo();
                    }
                };
                char abuf[256] = {};
                std::snprintf(abuf, sizeof(abuf), "%s", ap->stream_path.c_str());
                if (ImGui::InputText("Audio Stream", abuf, sizeof(abuf))) ap->stream_path = abuf;
                if (ImGui::BeginDragDropTarget())
                {
                    if (const ImGuiPayload *pl = ImGui::AcceptDragDropPayload("GENESIS_VFS_ASSET"))
                        ap->stream_path = stripResPrefix(std::string((const char *)pl->Data));
                    ImGui::EndDragDropTarget();
                }
                drawBusCombo("Output Bus", ap->bus);
                drawTransport(ap);
                ImGui::TextDisabled("Dist: %.1fm | Occlusion: %.0f%% | Reverb: %.0f%%%s%s",
                                    ap->current_distance,
                                    ap->current_occlusion * 100.0f,
                                    ap->current_reverb_send * 100.0f,
                                    ap->active_reverb_bus.empty() ? "" : " -> ",
                                    ap->active_reverb_bus.c_str());
                ImGui::DragFloat("Volume (dB)", &ap->volume_db, 0.2f, -80.0f, 24.0f);
                ImGui::DragFloat("Pitch Scale", &ap->pitch_scale, 0.02f, 0.1f, 4.0f);
                const char *att_items[] = {"Inverse Distance", "Inverse Square", "Logarithmic", "Disabled"};
                int att_idx = static_cast<int>(ap->attenuation_model);
                if (ImGui::Combo("Attenuation", &att_idx, att_items, 4))
                    ap->attenuation_model = static_cast<Audio::AttenuationModel>(att_idx);
                ImGui::DragFloat("Unit Size", &ap->unit_size, 0.2f, 0.1f, 200.0f);
                ImGui::DragFloat("Max dB", &ap->max_db, 0.2f, -24.0f, 12.0f);
                ImGui::DragFloat("Max Distance", &ap->max_distance, 0.5f, 0.0f, 500.0f);
                ImGui::SliderFloat("Panning Strength", &ap->panning_strength, 0.0f, 2.5f);
                if (ImGui::TreeNode("Directional Cone & Doppler"))
                {
                    ImGui::Checkbox("Emission Cone", &ap->emission_angle_enabled);
                    if (ap->emission_angle_enabled)
                    {
                        ImGui::SliderFloat("Cone Half-Angle (deg)", &ap->emission_angle_degrees, 5.0f, 180.0f);
                        ImGui::SliderFloat("Outside Cone Atten (dB)", &ap->emission_angle_filter_attenuation_db, -36.0f, 0.0f);
                    }
                    ImGui::DragFloat("Air LPF Cutoff (Hz)", &ap->attenuation_filter_cutoff_hz, 50.0f, 400.0f, 18000.0f);
                    ImGui::SliderFloat("Air LPF Atten (dB)", &ap->attenuation_filter_db, -36.0f, 0.0f);
                    const char *dop_items[] = {"Disabled", "Idle Step", "Physics Step"};
                    int dop_idx = static_cast<int>(ap->doppler_tracking);
                    if (ImGui::Combo("Doppler Tracking", &dop_idx, dop_items, 3))
                        ap->doppler_tracking = static_cast<Audio::DopplerTracking>(dop_idx);
                    ImGui::SliderFloat("Doppler Scale", &ap->doppler_scale, 0.0f, 3.0f);
                    ImGui::TreePop();
                }
                if (ImGui::TreeNodeEx("Acoustic Occlusion & Reverb Send", ImGuiTreeNodeFlags_DefaultOpen))
                {
                    ImGui::Checkbox("Occlusion Enabled", &ap->occlusion_enabled);
                    if (ap->occlusion_enabled)
                    {
                        ImGui::SliderFloat("Occlusion Damp (dB)", &ap->occlusion_damp_db, -40.0f, 0.0f);
                        ImGui::SliderFloat("Occlusion Cutoff (Hz)", &ap->occlusion_cutoff_hz, 200.0f, 8000.0f, "%.0f", ImGuiSliderFlags_Logarithmic);
                        ImGui::SliderFloat("Occlusion Smooth (s)", &ap->occlusion_smoothing, 0.0f, 1.0f);
                    }
                    ImGui::SliderFloat("Reverb Send Scale", &ap->reverb_send_scale, 0.0f, 1.5f);
                    ImGui::Checkbox("Debug Gizmo", &ap->debug_draw);
                    ImGui::TreePop();
                }
                ImGui::Checkbox("Autoplay", &ap->autoplay);
                ImGui::SameLine();
                ImGui::Checkbox("Loop", &ap->loop);
                ImGui::SameLine();
                ImGui::Checkbox("Playing", &ap->playing);
            }
            else if (desc.id == "multiplayer_sync")
            {
                auto *s = world.getComponent<ECS::MultiplayerSyncComponent>(entity);
                if (!s) return;
                const auto &net = engine_->multiplayer();
                const bool zh = ImGui::GetFont()->FindGlyphNoFallback(0x8054) != nullptr;
                ImGui::BeginDisabled(net.active());
                ImGui::DragInt("Network ID", &s->network_id, 1, 1, 65535, "%d", ImGuiSliderFlags_AlwaysClamp);
                track("Change replication ID");
                ImGui::EndDisabled();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    ImGui::SetTooltip("%s", zh ? "同步 ID 必须唯一。两端的 ID 和节点名需一致，断开后可改。"
                                               : "Unique per scene. IDs and names must match both peers. Disconnect to edit.");
                ImGui::DragFloat("Smoothing", &s->smooth_ms, 1, 0, 500, "%.0f ms", ImGuiSliderFlags_AlwaysClamp);
                track("Change client smoothing");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", zh ? "客户端平滑时间。0 直接对齐，数值越大越平滑，延迟也越明显。"
                                               : "Client smoothing time. Zero snaps. Higher values add visual delay.");
                ImGui::TextDisabled("State  %d   /   %s", s->state, Net::roleName(net.status().role));
                ImGui::TextWrapped("%s", zh ? "在 Game > Multiplayer 连接。主机同步本地位置、旋转和一个运行时整数。"
                                             : "Connect under Game > Multiplayer. The host sends local position, rotation and one runtime integer.");
            }
            else if (desc.id == "audio_reverb_zone")
            {
                auto *rz = world.getComponent<ECS::AudioReverbZoneComponent>(entity);
                if (!rz) return;
                ImGui::Checkbox("Enabled", &rz->enabled);
                ImGui::SameLine();
                ImGui::Checkbox("Debug Gizmo", &rz->debug_draw);
                ImGui::SameLine();
                drawMixerLink(rz->reverb_bus);
                ImGui::ProgressBar(Math::clampf(rz->current_weight, 0.0f, 1.0f), ImVec2(-1.0f, 14.0f),
                                   ("Listener Weight: " + std::to_string(int(rz->current_weight * 100.0f)) + "%").c_str());
                const char *shapes[] = {"Sphere", "Box"};
                int sh = static_cast<int>(rz->shape);
                if (ImGui::Combo("Zone Shape", &sh, shapes, 2))
                    rz->shape = static_cast<Audio::ReverbZoneShape>(sh);
                if (rz->shape == Audio::ReverbZoneShape::Sphere)
                    ImGui::DragFloat("Radius", &rz->radius, 0.2f, 0.2f, 200.0f);
                else
                    ImGui::DragFloat3("Half Extents", &rz->half_extents.x, 0.2f, 0.2f, 200.0f);
                ImGui::DragFloat("Blend Distance", &rz->blend_distance, 0.1f, 0.0f, 50.0f);
                if (engine_->hasAudio())
                {
                    auto &as = engine_->audio();
                    if (ImGui::BeginCombo("Reverb Bus", rz->reverb_bus.c_str()))
                    {
                        for (int i = 0; i < as.busCount(); ++i)
                        {
                            const std::string bn = as.getBusName(i);
                            if (ImGui::Selectable(bn.c_str(), bn == rz->reverb_bus)) rz->reverb_bus = bn;
                        }
                        ImGui::EndCombo();
                    }
                }
                ImGui::SliderFloat("Aux Send Level", &rz->send_level, 0.0f, 1.5f);
                ImGui::Checkbox("Override Bus Reverb DSP", &rz->override_bus_reverb);
                if (rz->override_bus_reverb)
                {
                    ImGui::SliderFloat("Room Size", &rz->room_size, 0.0f, 1.0f);
                    ImGui::SliderFloat("Damping", &rz->damping, 0.0f, 1.0f);
                    ImGui::SliderFloat("Wet Mix", &rz->wet, 0.0f, 1.0f);
                    ImGui::SliderFloat("Spread", &rz->spread, 0.0f, 1.0f);
                }
                ImGui::DragInt("Priority", &rz->priority);
            }
            else if (desc.id == "audio_player_2d")
            {
                auto *ap = world.getComponent<ECS::AudioStreamPlayer2DComponent>(entity);
                if (!ap) return;
                char abuf[256] = {};
                std::snprintf(abuf, sizeof(abuf), "%s", ap->stream_path.c_str());
                if (ImGui::InputText("Audio Stream", abuf, sizeof(abuf))) ap->stream_path = abuf;
                if (engine_->hasAudio() && ImGui::BeginCombo("Output Bus", ap->bus.c_str()))
                {
                    for (int i = 0; i < engine_->audio().busCount(); ++i)
                    {
                        const std::string bn = engine_->audio().getBusName(i);
                        if (ImGui::Selectable(bn.c_str(), bn == ap->bus)) ap->bus = bn;
                    }
                    ImGui::EndCombo();
                }
                const bool active_play = ap->playing && !ap->paused;
                if (ImGui::SmallButton(active_play ? "Pause" : "Play"))
                {
                    if (!ap->playing)
                    {
                        if (engine_->hasAudio()) engine_->audio().setPreviewMonitor(true);
                        ap->playing = true; ap->paused = false; ap->play_requested = true;
                    }
                    else ap->paused = !ap->paused;
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Stop")) { ap->playing = false; ap->paused = false; ap->playback_position = 0.0; }
                ImGui::SameLine();
                if (ImGui::SmallButton("Restart"))
                {
                    if (engine_->hasAudio()) engine_->audio().setPreviewMonitor(true);
                    ap->seek_to_seconds = 0.0; ap->play_requested = true; ap->playing = true; ap->paused = false;
                }
                ImGui::SameLine();
                drawMixerLink(ap->bus);
                if (ap->stream && ap->stream->lengthSeconds() > 0.0)
                {
                    float pos_f = static_cast<float>(ap->playback_position);
                    char ov[64];
                    std::snprintf(ov, sizeof(ov), "%.2f / %.2f s", pos_f, ap->stream->lengthSeconds());
                    if (ImGui::SliderFloat("Seek", &pos_f, 0.0f, static_cast<float>(ap->stream->lengthSeconds()), ov))
                        ap->seek_to_seconds = static_cast<double>(pos_f);
                }
                ImGui::DragFloat("Volume (dB)", &ap->volume_db, 0.2f, -80.0f, 24.0f);
                ImGui::DragFloat("Max Distance (px)", &ap->max_distance, 5.0f, 10.0f, 10000.0f);
                ImGui::Checkbox("Autoplay", &ap->autoplay);
                ImGui::SameLine();
                ImGui::Checkbox("Loop", &ap->loop);
            }
            else if (desc.id == "audio_player")
            {
                auto *ap = world.getComponent<ECS::AudioStreamPlayerComponent>(entity);
                if (!ap) return;
                char abuf[256] = {};
                std::snprintf(abuf, sizeof(abuf), "%s", ap->stream_path.c_str());
                if (ImGui::InputText("Audio Stream", abuf, sizeof(abuf))) ap->stream_path = abuf;
                if (engine_->hasAudio() && ImGui::BeginCombo("Output Bus", ap->bus.c_str()))
                {
                    for (int i = 0; i < engine_->audio().busCount(); ++i)
                    {
                        const std::string bn = engine_->audio().getBusName(i);
                        if (ImGui::Selectable(bn.c_str(), bn == ap->bus)) ap->bus = bn;
                    }
                    ImGui::EndCombo();
                }
                const bool active_play = ap->playing && !ap->paused;
                if (ImGui::SmallButton(active_play ? "Pause" : "Play"))
                {
                    if (!ap->playing)
                    {
                        if (engine_->hasAudio()) engine_->audio().setPreviewMonitor(true);
                        ap->playing = true; ap->paused = false; ap->play_requested = true;
                    }
                    else ap->paused = !ap->paused;
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Stop")) { ap->playing = false; ap->paused = false; ap->playback_position = 0.0; }
                ImGui::SameLine();
                if (ImGui::SmallButton("Restart"))
                {
                    if (engine_->hasAudio()) engine_->audio().setPreviewMonitor(true);
                    ap->seek_to_seconds = 0.0; ap->play_requested = true; ap->playing = true; ap->paused = false;
                }
                ImGui::SameLine();
                drawMixerLink(ap->bus);
                if (ap->stream && ap->stream->lengthSeconds() > 0.0)
                {
                    float pos_f = static_cast<float>(ap->playback_position);
                    char ov[64];
                    std::snprintf(ov, sizeof(ov), "%.2f / %.2f s", pos_f, ap->stream->lengthSeconds());
                    if (ImGui::SliderFloat("Seek", &pos_f, 0.0f, static_cast<float>(ap->stream->lengthSeconds()), ov))
                        ap->seek_to_seconds = static_cast<double>(pos_f);
                }
                ImGui::DragFloat("Volume (dB)", &ap->volume_db, 0.2f, -80.0f, 24.0f);
                ImGui::SliderFloat("Pan", &ap->pan, -1.0f, 1.0f);
                ImGui::Checkbox("Autoplay", &ap->autoplay);
                ImGui::SameLine();
                ImGui::Checkbox("Loop", &ap->loop);
            }
            else if (desc.id == "audio_listener_3d")
            {
                auto *al = world.getComponent<ECS::AudioListener3DComponent>(entity);
                if (al) ImGui::Checkbox("Current Active Listener", &al->current);
            }
            else if (desc.id == "audio_reactive")
            {
                auto *ar = world.getComponent<ECS::AudioReactiveComponent>(entity);
                if (!ar) return;
                ImGui::Checkbox("Enabled", &ar->enabled);
                ImGui::SameLine();
                drawMixerLink(ar->bus);
                if (engine_->hasAudio() && ImGui::BeginCombo("Source Bus", ar->bus.c_str()))
                {
                    for (int i = 0; i < engine_->audio().busCount(); ++i)
                    {
                        const std::string bn = engine_->audio().getBusName(i);
                        if (ImGui::Selectable(bn.c_str(), bn == ar->bus)) ar->bus = bn;
                    }
                    ImGui::EndCombo();
                }
                const char *bands[] = {"Full", "SubBass", "Bass", "LowMid", "Mid", "HighMid", "Treble"};
                int bi = static_cast<int>(ar->band);
                if (ImGui::Combo("Band", &bi, bands, 7))
                    ar->band = static_cast<Audio::ReactiveBand>(bi);
                ImGui::ProgressBar(Math::clampf(ar->current_level, 0.0f, 1.0f), ImVec2(-1.0f, 12.0f));
                ImGui::DragFloat("Gain", &ar->gain, 0.05f, 0.0f, 20.0f);
                ImGui::SliderFloat("Smoothing", &ar->smoothing, 0.0f, 0.99f);
                ImGui::Checkbox("Drive Particles", &ar->drive_particles);
                ImGui::Checkbox("Burst On Beat", &ar->burst_on_beat);
                ImGui::Checkbox("Drive Transform Scale", &ar->drive_scale);
                if (ar->drive_scale)
                {
                    ImGui::DragFloat3("Base Scale", &ar->base_scale.x, 0.05f, 0.05f, 20.0f);
                    ImGui::DragFloat3("Reactive Scale +", &ar->reactive_scale_add.x, 0.05f, 0.0f, 20.0f);
                }
            }
            else if (desc.id == "tag")
            {
                auto *tg = world.getComponent<ECS::TagComponent>(entity);
                if (!tg) return;
                char tbuf[128] = {};
                std::snprintf(tbuf, sizeof(tbuf), "%s", tg->tag.c_str());
                if (ImGui::InputText("Tag", tbuf, sizeof(tbuf))) tg->tag = tbuf;
            }
        }

        void InspectorDock::drawMeshAndMaterialEditor(ECS::Entity entity)
        {
            ECS::World &world = engine_->world();
            auto *mc = world.getComponent<ECS::MeshComponent>(entity);
            if (!mc) return;
            const auto *mesh_desc = findComponentDescriptor("mesh");
            auto recordMeshChange = [&](const char *label, const nlohmann::json &before) {
                if (!undo_redo_) return;
                const auto after = mesh_desc->capture_json(*engine_, entity);
                if (before == after) return;
                const auto restore = [eng = engine_, uid = uidOf(world, entity), mesh_desc](const nlohmann::json &snapshot) {
                    const auto target = findEntityByUid(eng->world(), uid);
                    if (target.valid()) mesh_desc->restore_json(*eng, target, snapshot);
                };
                undo_redo_->push(label, [restore, before]() { restore(before); },
                                        [restore, after]() { restore(after); });
            };
            auto assignModel = [&](const std::string &path) {
                const auto before = mesh_desc->capture_json(*engine_, entity);
                // A primitive's auto-created material is not a model override.
                if (setEntityModelMesh(*engine_, entity, path, mc->source_kind == "model"))
                    recordMeshChange("Assign Model Mesh", before);
            };

            auto *sk = world.getComponent<ECS::SkeletonComponent>(entity);
            const bool has_pose = sk && sk->initialized && sk->model && sk->model == mc->model;
            if (has_pose && sk->model->has_morph_targets &&
                ImGui::TreeNodeEx("Morph Targets", ImGuiTreeNodeFlags_DefaultOpen))
            {
                ImGui::TextDisabled("Live weights from the current pose");
                int32_t previous_node = -1;
                for (const auto &stream : sk->skinned_meshes)
                {
                    if (!stream.hasMorph() || previous_node == stream.node_index) continue;
                    previous_node = stream.node_index;
                    const auto &targets = sk->model->meshes[stream.mesh_index].morph_targets;
                    ImGui::TextUnformatted(sk->model->nodes[stream.node_index].name.c_str());
                    for (size_t i = 0; i < targets.size() && i < stream.morph_weights.size(); ++i)
                    {
                        char label[128];
                        std::snprintf(label, sizeof(label), "%s   %.3f", targets[i].name.c_str(), stream.morph_weights[i]);
                        ImGui::ProgressBar(stream.morph_weights[i], ImVec2(-1.f, 0.f), label);
                    }
                }
                ImGui::TreePop();
            }
            if (has_pose && !sk->model->skins.empty() && !sk->skinned_meshes.empty() &&
                ImGui::TreeNodeEx("Skeleton / IK / LOD", ImGuiTreeNodeFlags_DefaultOpen))
            {
                // Snapshot settings only. Undoing a target drag must not reload
                // the mesh, its materials or the current animation clip.
                const auto uid = uidOf(world, entity);
                auto control = [&](auto &field, auto widget) {
                    auto value = field;
                    const bool changed = widget(value);
                    if (ImGui::IsItemActivated())
                    {
                        active_edit_uid_ = uid;
                        active_comp_id_ = "skeleton";
                        active_before_json_ = Scene::skeletonSettings(*sk).dump();
                    }
                    if (changed) field = value;
                    if (ImGui::IsItemDeactivatedAfterEdit() && active_comp_id_ == "skeleton" &&
                        active_edit_uid_ == uid && !active_before_json_.empty() && undo_redo_)
                    {
                        auto before = nlohmann::json::parse(active_before_json_);
                        auto after = Scene::skeletonSettings(*sk);
                        auto restore = [eng = engine_, uid](const nlohmann::json &settings) {
                            auto e = findEntityByUid(eng->world(), uid);
                            if (auto *s = eng->world().getComponent<ECS::SkeletonComponent>(e))
                                Scene::applySkeletonSettings(*s, settings);
                        };
                        if (before != after)
                            undo_redo_->push("Edit skeleton", [restore,before] { restore(before); },
                                                           [restore,after] { restore(after); });
                        active_before_json_.clear();
                    }
                };
                control(sk->gpu_skinning, [](bool &v) { return ImGui::Checkbox("GPU skinning", &v); });
                const auto &st = engine_->render().stats();
                ImGui::TextDisabled("Frame: GPU %u  CPU %u  Dispatches %u", st.skin_gpu, st.skin_cpu, st.skin_dispatches);
                control(sk->animation_lod, [](bool &v) { return ImGui::Checkbox("Animation LOD", &v); });
                if (sk->animation_lod)
                {
                    control(sk->lod_near, [&](float &v) { return ImGui::DragFloat("Half rate", &v, .1f, .01f, sk->lod_far, "%.2f", ImGuiSliderFlags_AlwaysClamp); });
                    control(sk->lod_far, [&](float &v) { return ImGui::DragFloat("Quarter rate", &v, .1f, sk->lod_near, 10000.f, "%.2f", ImGuiSliderFlags_AlwaysClamp); });
                    ImGui::TextDisabled("Sample every %u frame(s)", sk->lod_stride);
                }
                control(sk->ik.enabled, [](bool &v) { return ImGui::Checkbox("Two-bone IK", &v); });
                if (sk->ik.enabled)
                {
                    const auto &nodes = sk->model->nodes;
                    control(sk->ik.tip, [&](int &v) {
                        return ImGui::SliderInt("Tip node", &v, 0, int(nodes.size()) - 1, "%d", ImGuiSliderFlags_AlwaysClamp);
                    });
                    if (size_t(sk->ik.tip) < nodes.size())
                        ImGui::TextDisabled("%s / %s", nodes[sk->ik.tip].name.c_str(), sk->ik_solved ? "solved" : "inactive");
                    ImGui::TextDisabled("Target and pole in model space");
                    control(sk->ik.target, [](auto &v) { return ImGui::DragFloat3("Target", &v.x, .01f); });
                    control(sk->ik.pole, [](auto &v) { return ImGui::DragFloat3("Pole", &v.x, .01f); });
                    control(sk->ik.weight, [](float &v) { return ImGui::SliderFloat("IK weight", &v, 0.f, 1.f, "%.2f", ImGuiSliderFlags_AlwaysClamp); });
                }
                ImGui::TreePop();
            }

            // ---- 6 Primitives + External Model Drop -------------------------
            const char *prims[] = {"box", "sphere", "cylinder", "capsule", "plane", "torus"};
            int prim_idx = -1;
            for (int i = 0; i < 6; ++i)
                if (mc->source_kind == prims[i]) prim_idx = i;

            if (ImGui::Combo("Primitive Shape", &prim_idx, prims, 6))
            {
                const auto before = mesh_desc->capture_json(*engine_, entity);
                const float sz = (std::string(prims[prim_idx]) == "plane") ? 10.0f : 1.0f;
                setEntityPrimitiveMesh(*engine_, entity, prims[prim_idx], sz, 32);
                recordMeshChange("Change Primitive Shape", before);
            }

            char mbuf[256] = {};
            std::snprintf(mbuf, sizeof(mbuf), "%s", mc->source_path.c_str());
            if (ImGui::InputTextWithHint("Model Asset", "Drop .glb / .gltf / .obj from FileSystem...", mbuf, sizeof(mbuf),
                                         ImGuiInputTextFlags_EnterReturnsTrue))
            {
                if (mbuf[0]) assignModel(mbuf);
            }
            if (ImGui::BeginDragDropTarget())
            {
                if (const ImGuiPayload *pl = ImGui::AcceptDragDropPayload("GENESIS_VFS_ASSET"))
                {
                    assignModel(static_cast<const char *>(pl->Data));
                }
                ImGui::EndDragDropTarget();
            }

            ImGui::Checkbox("Cast Shadow", &mc->cast_shadow);
            ImGui::SameLine();
            ImGui::Checkbox("Receive Shadow", &mc->receive_shadow);
            ImGui::SameLine();
            ImGui::Checkbox("Wireframe", &mc->wireframe);

            // ---- Dedicated PBR Material Instance Editor ---------------------
            ImGui::Separator();
            if (usesModelMaterials(*mc))
            {
                ImGui::TextDisabled("Using original model materials");
                if (ImGui::SmallButton("Override all slots"))
                {
                    const auto before = mesh_desc->capture_json(*engine_, entity);
                    makeEntityMaterialUnique(*engine_, entity);
                    recordMeshChange("Override Model Materials", before);
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Apply one editable copy of the first submesh material to every submesh.");
                return;
            }
            Render::MaterialPtr mat = activeEntityMaterial(*engine_, entity);
            if (!mat) mat = makeEntityMaterialUnique(*engine_, entity);
            if (!mat) return;

            ImGui::TextColored(Theme::vec4(Theme::kAccentBright), "Material: %s", mat->name.c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton("Make Unique"))
                mat = makeEntityMaterialUnique(*engine_, entity);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Clone an isolated material instance so edits never bleed onto other meshes");

            if (ImGui::Button("Open Material Graph") && onFocusMaterialGraph) onFocusMaterialGraph();
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Connect shader nodes and edit surface expressions. Shared materials affect every user.");
            if (mat->graph())
            {
                if (ImGui::GetContentRegionAvail().x >= 380.f) ImGui::SameLine();
                drawMaterialPassInfo(*mat, engine_->render());
            }

            auto trackMat = [&](const char *lbl = "Edit Material") {
                beginCompEditIfActivated(*mesh_desc, entity);
                commitCompEditIfDeactivated(*mesh_desc, entity, lbl);
            };

            const char *smodels[] = {"Renderer Default", "Cook-Torrance PBR", "Blinn-Phong", "Unlit", "Subsurface", "Cloth", "Surface FX"};
            int sm = (int)mat->shading;
            if (ImGui::Combo("Shading Model", &sm, smodels, IM_ARRAYSIZE(smodels)))
            {
                const auto before = mesh_desc->capture_json(*engine_, entity);
                mat->shading = (Render::MaterialShading)sm;
                mat->touch();
                recordMeshChange("Change Shading Model", before);
            }
            const bool fx = mat->shading == Render::MaterialShading::SurfaceFx;

            const char *bmodes[] = {"Opaque", "Alpha Masked", "Transparent", "Additive"};
            int bm = (int)mat->blend;
            if (fx)
            {
                auto &f = mat->fx;
                ImGui::TextWrapped("Unlit transparent surface. Uses base color, emission and UVs. No depth writes.");
                bool add = f.distortion <= 0.f && mat->blend == Render::MaterialBlend::Additive;
                ImGui::BeginDisabled(f.distortion > 0.f);
                if (ImGui::Checkbox("Additive", &add))
                {
                    const auto before = mesh_desc->capture_json(*engine_, entity);
                    mat->blend = add ? Render::MaterialBlend::Additive : Render::MaterialBlend::Transparent;
                    mat->touch();
                    recordMeshChange("Surface FX Blend", before);
                }
                ImGui::EndDisabled();
                if (f.distortion > 0.f)
                    ImGui::TextWrapped("Distortion uses alpha blending. Lower Base Color alpha to reveal the background.");
            }
            else if (ImGui::Combo("Blend Mode", &bm, bmodes, 4))
            { mat->blend = (Render::MaterialBlend)bm; mat->touch(); }

            surface_fx_editor_.draw(mat, undo_redo_, engine_->render().surfaceTime());

            if (ImGui::ColorEdit4("Base Color", &mat->base_color.r)) mat->touch();
            trackMat("Edit Base Color");
            if (!fx)
            {
                if (ImGui::SliderFloat("Metallic", &mat->metallic, 0.0f, 1.0f)) mat->touch();
                trackMat("Edit Metallic");
                if (ImGui::SliderFloat("Roughness", &mat->roughness, 0.0f, 1.0f)) mat->touch();
                trackMat("Edit Roughness");
            }
            if (mat->isLit() && ImGui::TreeNodeEx("Advanced PBR", ImGuiTreeNodeFlags_DefaultOpen))
            {
                const float label = ImGui::CalcTextSize("Glass Thickness").x + ImGui::GetStyle().ItemInnerSpacing.x;
                ImGui::PushItemWidth(std::max(60.f, ImGui::GetContentRegionAvail().x - label));
                auto slider = [&](const char *name, float &value, float lo, float hi, const char *help) {
                    // Snapshot before applying the first click, even if it jumps the slider.
                    float next = value;
                    const bool changed = ImGui::SliderFloat(name, &next, lo, hi, "%.3f", ImGuiSliderFlags_AlwaysClamp);
                    beginCompEditIfActivated(*mesh_desc, entity);
                    if (changed) { value = next; mat->touch(); }
                    commitCompEditIfDeactivated(*mesh_desc, entity, name);
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", help);
                };
                slider("Clearcoat", mat->clearcoat, 0, 1, "Adds a protective dielectric layer above the base material.");
                slider("Coat Roughness", mat->clearcoat_roughness, 0, 1, "Higher values spread the coat highlight.");
                slider("Transmission", mat->transmission, 0, 1, "Pass background light through non-metals. Keep Blend Mode Opaque for glass.");
                slider("IOR", mat->ior, 1, 3, "Index of refraction. Water 1.33, glass 1.5, diamond 2.42.");
                slider("Glass Thickness", mat->transmission_thickness, 0, 2, "World units. Zero is a thin sheet. Increase to bend the background.");
                slider("Anisotropy", mat->anisotropy, 0, 1, "Stretches specular highlights along the tangent for brushed surfaces.");
                slider("Sheen", mat->sheen, 0, 1, "Adds a soft fabric reflection at grazing angles.");
                if (mat->sheen > 0.f)
                {
                    slider("Sheen Roughness", mat->sheen_roughness, .04f, 1, "Controls how widely the fabric scatters light.");
                    if (ImGui::ColorEdit3("Sheen Color", &mat->sheen_color.r)) mat->touch();
                    trackMat("Edit Sheen Color");
                }
                float angle = mat->anisotropy_rotation;
                const bool rotated = ImGui::SliderAngle("Brush Angle", &angle, -180, 180, "%.0f deg", ImGuiSliderFlags_AlwaysClamp);
                beginCompEditIfActivated(*mesh_desc, entity);
                if (rotated) { mat->anisotropy_rotation = angle; mat->touch(); }
                commitCompEditIfDeactivated(*mesh_desc, entity, "Anisotropy Rotation");
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Rotate the brush direction in the tangent plane.");
                ImGui::PopItemWidth();
                if (mat->transmission > 0 && !mat->transmits())
                    ImGui::TextWrapped("Transmission needs a non-metallic surface and a non-additive blend mode.");
                ImGui::TreePop();
            }
            if (ImGui::ColorEdit3("Emissive", &mat->emissive.r)) mat->touch();
            trackMat("Edit Emissive");
            if (ImGui::DragFloat("Emissive Strength", &mat->emissive_strength, 0.05f, 0.0f, 50.0f)) mat->touch();
            trackMat("Edit Emissive");

            if (ImGui::Checkbox("Double Sided", &mat->double_sided)) mat->touch();
            if (!fx)
            {
                if (ImGui::SliderFloat("Normal Scale", &mat->normal_scale, 0.0f, 3.0f)) mat->touch();
                trackMat();
                if (ImGui::SliderFloat("AO Strength", &mat->occlusion_strength, 0.0f, 1.0f)) mat->touch();
                trackMat();
            }
            if (ImGui::DragFloat2("UV Scale", &mat->uv_scale.x, 0.05f)) mat->touch();
            trackMat();

            if (mat->shading == Render::MaterialShading::Subsurface)
            {
                if (ImGui::SliderFloat("Subsurface", &mat->subsurface, 0.0f, 1.0f)) mat->touch();
                if (ImGui::ColorEdit3("Subsurface Tint", &mat->subsurface_color.r)) mat->touch();
                if (ImGui::SliderFloat("Thickness", &mat->thickness, 0.0f, 1.0f)) mat->touch();
            }
            else if (mat->shading == Render::MaterialShading::Cloth)
            {
                if (ImGui::SliderFloat("Sheen", &mat->sheen, 0.0f, 1.0f)) mat->touch();
                if (ImGui::ColorEdit3("Sheen Color", &mat->sheen_color.r)) mat->touch();
                if (ImGui::SliderFloat("Sheen Roughness", &mat->sheen_roughness, 0.04f, 1.0f)) mat->touch();
            }

            // Base textures and optional packed maps.
            if (ImGui::TreeNodeEx("Material Texture Maps", ImGuiTreeNodeFlags_DefaultOpen))
            {
                drawMaterialTextureSlot("Albedo / BaseColor", entity, Render::TextureSlot::BaseColor);
                if (!fx)
                {
                    drawMaterialTextureSlot("Metallic-Roughness", entity, Render::TextureSlot::MetallicRoughness);
                    drawMaterialTextureSlot("Normal Map", entity, Render::TextureSlot::Normal);
                    drawMaterialTextureSlot("Occlusion (AO)", entity, Render::TextureSlot::Occlusion);
                }
                drawMaterialTextureSlot("Emissive Map", entity, Render::TextureSlot::Emissive);
                if (mat->isLit() && ImGui::TreeNode("Physical Maps"))
                {
                    ImGui::TextWrapped("Surface RGBA stores coat strength, coat roughness, transmission and thickness.");
                    drawMaterialTextureSlot("Surface RGBA", entity, Render::TextureSlot::Surface);
                    drawMaterialTextureSlot("Coat Normal", entity, Render::TextureSlot::CoatNormal);
                    drawMaterialTextureSlot("Anisotropy", entity, Render::TextureSlot::Anisotropy);
                    drawMaterialTextureSlot("Sheen RGBA", entity, Render::TextureSlot::Sheen);
                    ImGui::TreePop();
                }
                ImGui::TreePop();
            }
        }

        void InspectorDock::drawMaterialTextureSlot(const char *label,
                                                    ECS::Entity entity,
                                                    Render::TextureSlot slot_kind)
        {
            ImGui::PushID((int)slot_kind);
            const auto *mesh_desc = findComponentDescriptor("mesh");
            Render::MaterialPtr mat = activeEntityMaterial(*engine_, entity);
            if (!mat) { ImGui::PopID(); return; }

            auto assignSlotTexture = [&](const std::string &vpath_or_rel) {
                const std::string before = mesh_desc->capture_json(*engine_, entity).dump();
                Render::MaterialPtr u_mat = makeEntityMaterialUnique(*engine_, entity);
                if (!u_mat) return;

                if (vpath_or_rel.empty())
                {
                    u_mat->clearTexture(slot_kind);
                }
                else
                {
                    const std::string rel = stripResPrefix(vpath_or_rel);
                    const auto ext = ResourceIO::pathExtension(rel);
                    if (bridge_ && (ext == "gvt" || ext == "ktx2"))
                        u_mat->setTexture(slot_kind, bridge_->toPhysical(vpath_or_rel));
                    else if (!u_mat->setTexture(slot_kind, rel) && bridge_)
                        u_mat->setTexture(slot_kind, bridge_->toPhysical(vpath_or_rel));
                }

                const std::string after = mesh_desc->capture_json(*engine_, entity).dump();
                const uint64_t uid = uidOf(engine_->world(), entity);
                Engine *eng = engine_;
                undo_redo_->push(
                    std::string("Set ") + label + " Texture",
                    [eng, uid, before]() { findComponentDescriptor("mesh")->restore_json(*eng, findEntityByUid(eng->world(), uid), nlohmann::json::parse(before, nullptr, false)); },
                    [eng, uid, after]()  { findComponentDescriptor("mesh")->restore_json(*eng, findEntityByUid(eng->world(), uid), nlohmann::json::parse(after, nullptr, false)); });
            };

            bool en = mat->slots[(size_t)slot_kind].enabled;
            if (ImGui::Checkbox("##en", &en))
                mat->setTextureEnabled(slot_kind, en);
            ImGui::SameLine();
            ImGui::Text("%s", label);

            const std::string src = mat->textureSource(slot_kind);
            const std::string disp = src.empty() ? "<None - Drop or Pick>" : src;
            const float btn_w = std::max(80.0f, ImGui::GetContentRegionAvail().x - 32.0f);
            if (ImGui::Button((disp + "##pick_btn").c_str(), ImVec2(btn_w, 22.0f)))
            {
                tex_picker_search_.clear();
                ImGui::OpenPopup("##tex_slot_popup");
            }
            if (ImGui::BeginDragDropTarget())
            {
                if (const ImGuiPayload *pl = ImGui::AcceptDragDropPayload("GENESIS_VFS_ASSET"))
                    assignSlotTexture(std::string((const char *)pl->Data));
                ImGui::EndDragDropTarget();
            }

            ImGui::SameLine();
            if (ImGui::Button("X##clr_tex", ImVec2(24.0f, 22.0f)))
                assignSlotTexture("");
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Clear texture slot");

            const auto &gpu = mat->slots[(size_t)slot_kind].texture;
            if (gpu.texture && !gpu.pages && !src.empty() && src == gpu.key)
            {
                const auto format = gpu.texture->format();
                const auto levels = gpu.texture->mipLevels();
                const auto bytes = RHI::textureMipBytes(format, gpu.width, gpu.height, levels);
                ImGui::TextWrapped("%s -> %s", gpu.ktx_codec ? gpu.ktx_codec : "Image", RHI::pixelFormatName(format));
                ImGui::TextDisabled("%u x %u, %u levels, %.1f KiB", gpu.width, gpu.height, levels, bytes / 1024.0);
                if (gpu.ktx_codec && !RHI::pixelFormatIsCompressed(format) && std::string_view(gpu.ktx_codec) != "RGBA8")
                    ImGui::TextWrapped("RGBA fallback: compressed format or extent unavailable on this device.");
            }

            if (ImGui::BeginPopup("##tex_slot_popup"))
            {
                char sbuf[128] = {};
                std::snprintf(sbuf, sizeof(sbuf), "%s", tex_picker_search_.c_str());
                ImGui::SetNextItemWidth(250.0f);
                if (ImGui::InputTextWithHint("##tp_s", "Filter project textures...", sbuf, sizeof(sbuf)))
                    tex_picker_search_ = sbuf;
                ImGui::Separator();
                ImGui::BeginChild("##tp_list", ImVec2(270.0f, 200.0f), false);
                if (ImGui::Selectable("<None / Clear>", src.empty()))
                {
                    assignSlotTexture("");
                    ImGui::CloseCurrentPopup();
                }
                if (bridge_)
                {
                    for (const auto &rec : bridge_->queryTextures(false, slot_kind == Render::TextureSlot::BaseColor))
                    {
                        if (!icontainsIns(rec.virtual_path, tex_picker_search_)) continue;
                        if (ImGui::Selectable(rec.virtual_path.c_str(), false))
                        {
                            assignSlotTexture(rec.virtual_path);
                            ImGui::CloseCurrentPopup();
                        }
                    }
                }
                ImGui::EndChild();
                ImGui::EndPopup();
            }

            ImGui::PopID();
        }

        void InspectorDock::drawParticleEmitterEditor(ECS::Entity entity, ECS::ParticleEmitterComponent &pe)
        {
            const auto *pdesc = findComponentDescriptor("particles");
            auto track = [&](const char *lbl = "Edit Particle Emitter") {
                beginCompEditIfActivated(*pdesc, entity);
                commitCompEditIfDeactivated(*pdesc, entity, lbl);
            };
            auto pushSnap = [&](const char *lbl, const std::string &before_json) {
                const std::string after_json = pdesc->capture_json(*engine_, entity).dump();
                if (after_json == before_json) return;
                const uint64_t uid = uidOf(engine_->world(), entity);
                Engine *eng = engine_;
                undo_redo_->push(lbl,
                    [eng, uid, before_json]() { findComponentDescriptor("particles")->restore_json(*eng, findEntityByUid(eng->world(), uid), nlohmann::json::parse(before_json, nullptr, false)); },
                    [eng, uid, after_json]()  { findComponentDescriptor("particles")->restore_json(*eng, findEntityByUid(eng->world(), uid), nlohmann::json::parse(after_json, nullptr, false)); });
            };
            auto commitWidget = [&](const char *lbl, const std::string &before_json, const VfxWidgetEditResult &r) {
                const uint64_t uid = uidOf(engine_->world(), entity);
                if (r.started && active_comp_id_.empty())
                {
                    active_edit_uid_ = uid;
                    active_comp_id_ = pdesc->id;
                    active_before_json_ = before_json;
                }
                if (r.finished && active_comp_id_ == pdesc->id && active_edit_uid_ == uid)
                {
                    pushSnap(lbl, active_before_json_);
                    active_comp_id_.clear();
                    active_edit_uid_ = 0;
                    active_before_json_.clear();
                }
            };

            ImGui::TextColored(Theme::vec4(Theme::kNodeVfx), "Alive %u/%u | Sub %llu | Col %llu",
                               pe.alive_count, pe.capacity,
                               (unsigned long long)pe.sub_emitted,
                               (unsigned long long)pe.collisions);
            if (ImGui::SmallButton("Restart"))
                engine_->particles().restartHierarchy(engine_->world(), entity);
            ImGui::SameLine();
            if (ImGui::SmallButton("Burst +35"))
                engine_->particles().burst(engine_->world(), entity, 35);
            if (onSaveAsVfx)
            {
                ImGui::SameLine();
                if (ImGui::SmallButton("Save .vfx.json"))
                    onSaveAsVfx(entity);
            }
            if (!pe.vfx_asset.empty())
                ImGui::TextDisabled("Asset: %s", pe.vfx_asset.c_str());

            ImGui::TextDisabled("Presets:");
            for (uint32_t i = 0; i < Particles::kParticlePresetCount; ++i)
            {
                if (i > 0 && i != 4 && i != 7) ImGui::SameLine();
                const auto preset = (Particles::ParticlePreset)i;
                const char *pname = Particles::particlePresetName(preset);
                if (ImGui::SmallButton(pname))
                {
                    const std::string before = pdesc->capture_json(*engine_, entity).dump();
                    Particles::applyPreset(pe, preset);
                    engine_->particles().restart(engine_->world(), entity);
                    pushSnap((std::string("Apply VFX Preset ") + pname).c_str(), before);
                }
            }

            ImGui::Separator();
            const std::string flags_before = pdesc->capture_json(*engine_, entity).dump();
            bool flags_changed = false;
            flags_changed |= ImGui::Checkbox("Enabled", &pe.enabled);
            ImGui::SameLine();
            flags_changed |= ImGui::Checkbox("Emitting", &pe.emitting);
            ImGui::SameLine();
            flags_changed |= ImGui::Checkbox("One Shot", &pe.one_shot);
            flags_changed |= ImGui::Checkbox("Local Space", &pe.local_coords);
            ImGui::SameLine();
            flags_changed |= ImGui::Checkbox("Looping", &pe.looping);
            if (flags_changed) pushSnap("Toggle Particle Flags", flags_before);

            if (ImGui::Checkbox("GPU Simulation", &pe.gpu_simulation))
            {
                engine_->particles().restart(engine_->world(), entity);
                pushSnap("Toggle GPU Particle Simulation", flags_before);
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Simulate additive camera billboards or meshes on the GPU.\n"
                                  "Switching paths restarts this emitter. Unsupported features use the CPU.");
            if (pe.gpu_simulation)
            {
                if (const char *reason = engine_->particles().gpuFallbackReason(pe))
                    ImGui::TextWrapped("CPU fallback: %s", reason);
                else if (pe.gpu.id)
                    ImGui::TextColored(Theme::vec4(Theme::kNodeVfx), "GPU | Compute + instanced draw");
                else ImGui::TextDisabled("GPU pending next simulation update");
            }
            else ImGui::TextDisabled("CPU simulation");

            int cap = (int)pe.capacity;
            if (ImGui::DragInt("Capacity", &cap, 4, 1, 131072))
                pe.capacity = (uint32_t)std::max(1, cap);
            track();
            ImGui::DragFloat("Emission Rate (/s)", &pe.emission_rate, 0.5f, 0.0f, 131072.0f); track();
            ImGui::DragFloat("Start Delay (s)", &pe.start_delay, 0.02f, 0.0f, 30.0f); track();
            ImGui::DragFloat("Duration (s, 0=inf)", &pe.duration, 0.05f, 0.0f, 60.0f); track();
            ImGui::DragFloat("Prewarm (s)", &pe.prewarm, 0.05f, 0.0f, 10.0f); track();
            int seed_i = (int)pe.seed;
            if (ImGui::DragInt("Seed", &seed_i, 1, 1, 999999)) pe.seed = (uint32_t)std::max(1, seed_i);
            track();

            const char *blends[] = {"Alpha Blend", "Additive Glow"};
            int bl_i = (int)pe.blend_mode;
            if (ImGui::Combo("Blend Mode", &bl_i, blends, 2))
            {
                const std::string before = pdesc->capture_json(*engine_, entity).dump();
                pe.blend_mode = (ECS::BlendMode)bl_i;
                pe.additive = (pe.blend_mode == ECS::BlendMode::Additive);
                pushSnap("Change Particle Blend Mode", before);
            }

            const char *render_modes[] = {"Camera Billboard", "Stretched (Velocity)", "Horizontal (Ground)", "Vertical (Upright)", "Mesh"};
            int rm_i = (int)pe.render_mode;
            if (ImGui::Combo("Render Mode", &rm_i, render_modes, IM_ARRAYSIZE(render_modes)))
            {
                const std::string before = pdesc->capture_json(*engine_, entity).dump();
                pe.render_mode = (ECS::ParticleRenderMode)rm_i;
                pushSnap("Change Particle Render Mode", before);
            }
            if (pe.render_mode == ECS::ParticleRenderMode::Mesh)
            {
                auto &world = engine_->world();
                if (ImGui::BeginCombo("Mesh Source", pe.mesh_source.empty() ? "Unit Cube" : pe.mesh_source.c_str()))
                {
                    auto choice = [&](const std::string &name) {
                        if (!ImGui::Selectable(name.empty() ? "Unit Cube" : name.c_str(), pe.mesh_source == name)) return;
                        const auto before = pdesc->capture_json(*engine_, entity).dump();
                        pe.mesh_source = name;
                        pushSnap("Change Particle Mesh", before);
                    };
                    choice("");
                    world.each<ECS::MeshComponent>([&](ECS::Entity source, ECS::MeshComponent &) {
                        const auto &name = world.entityName(source);
                        if (name.empty() || !engine_->render().particleSourceMesh(world, source)) return;
                        ImGui::PushID((int)source.id);
                        choice(name);
                        ImGui::PopID();
                    });
                    ImGui::EndCombo();
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("First static mesh of a uniquely named scene node. The source can be hidden.\n"
                                      "Particle size sets the longest axis. Particle color and a fixed light shade the faces.");
                if (!pe.mesh_source.empty() && !engine_->render().particleSourceMesh(world, world.findEntity(pe.mesh_source)))
                    ImGui::TextWrapped("No static mesh found. Using the unit cube.");
                ImGui::TextDisabled("Uses geometry and particle color only");
            }
            ImGui::DragFloat("Soft Distance", &pe.soft_distance, .005f, 0.f, 100.f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
            track("Change Particle Soft Distance");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Fade near opaque surfaces over this distance in world units.\n"
                                  "Zero disables the effect. Requires a sampleable scene depth buffer.");
            if (pe.render_mode == ECS::ParticleRenderMode::StretchedBillboard)
            {
                ImGui::DragFloat("Velocity Stretch", &pe.velocity_stretch, 0.005f, 0.0f, 2.0f); track();
                ImGui::DragFloat("Length Scale", &pe.length_scale, 0.05f, 0.1f, 20.0f); track();
            }

            if (pe.render_mode != ECS::ParticleRenderMode::Mesh)
            {
                char tbuf[256] = {};
                std::snprintf(tbuf, sizeof(tbuf), "%s", pe.texture.c_str());
                if (ImGui::InputText("Sprite Texture", tbuf, sizeof(tbuf))) pe.texture = tbuf;
                track("Edit Particle Texture");
                if (ImGui::BeginDragDropTarget())
                {
                    if (const ImGuiPayload *pl = ImGui::AcceptDragDropPayload("GENESIS_VFS_ASSET"))
                    {
                        const std::string before = pdesc->capture_json(*engine_, entity).dump();
                        pe.texture = stripResPrefix(std::string((const char *)pl->Data));
                        pushSnap("Assign Particle Texture", before);
                    }
                    ImGui::EndDragDropTarget();
                }
                {
                    const std::string before = pdesc->capture_json(*engine_, entity).dump();
                    if (drawVfxBuiltinTextureBar("##pe_tex", pe.texture))
                        pushSnap("Select Builtin VFX Texture", before);
                }

                if (ImGui::TreeNode("Flipbook / Sprite Sheet"))
                {
                    int cols = (int)pe.sheet_columns;
                    int rows = (int)pe.sheet_rows;
                    if (ImGui::DragInt("Columns", &cols, 1, 1, 64)) pe.sheet_columns = (uint32_t)std::clamp(cols, 1, 64);
                    track();
                    if (ImGui::DragInt("Rows", &rows, 1, 1, 64)) pe.sheet_rows = (uint32_t)std::clamp(rows, 1, 64);
                    track();
                    ImGui::DragFloat("Flipbook FPS (0=Life)", &pe.sheet_fps, 0.5f, 0.0f, 120.0f); track();
                    const std::string rb = pdesc->capture_json(*engine_, entity).dump();
                    if (ImGui::Checkbox("Random Start Frame", &pe.sheet_random_start))
                        pushSnap("Toggle Flipbook Random Start", rb);
                    ImGui::TreePop();
                }
            }

            ImGui::DragFloat2("Lifetime Min/Max", &pe.lifetime_min, 0.02f, 0.02f, 30.0f); track();
            if (pe.lifetime_max < pe.lifetime_min) pe.lifetime_max = pe.lifetime_min;
            ImGui::DragFloat2("Speed Min/Max", &pe.speed_min, 0.05f, 0.0f, 100.0f); track();
            if (pe.speed_max < pe.speed_min) pe.speed_max = pe.speed_min;
            ImGui::DragFloat("Base Size", &pe.base_size, 0.005f, 0.005f, 20.0f); track();
            ImGui::DragFloat3("Direction", &pe.direction.x, 0.05f); track();
            ImGui::SliderFloat("Spread (deg)", &pe.spread, 0.0f, 180.0f); track();
            ImGui::DragFloat3("Gravity", &pe.gravity.x, 0.1f, -50.0f, 50.0f); track();
            ImGui::SliderFloat("Damping", &pe.damping, 0.0f, 10.0f); track();
            ImGui::DragFloat("Turbulence", &pe.turbulence, 0.05f, 0.0f, 30.0f); track();
            ImGui::DragFloat("Turb Frequency", &pe.turbulence_frequency, 0.05f, 0.05f, 20.0f); track();
            ImGui::DragFloat("Radial Accel", &pe.radial_acceleration, 0.1f, -50.0f, 50.0f); track();
            ImGui::DragFloat("Vortex Swirl", &pe.vortex_strength, 0.1f, -50.0f, 50.0f); track();
            ImGui::DragFloat2("Start Rot (deg)", &pe.start_rotation_min, 1.0f, -360.0f, 360.0f); track();
            ImGui::DragFloat("Angular Vel (rad/s)", &pe.angular_velocity, 0.05f, -30.0f, 30.0f); track();

            const char *shapes[] = {"Point", "Sphere", "SphereSurface", "Box", "Cone", "Ring"};
            int sh_i = (int)pe.shape;
            if (ImGui::Combo("Emission Shape", &sh_i, shapes, 6))
            {
                const std::string before = pdesc->capture_json(*engine_, entity).dump();
                pe.shape = (ECS::EmissionShape)sh_i;
                pushSnap("Change Emission Shape", before);
            }
            if (pe.shape == ECS::EmissionShape::Box)
            {
                ImGui::DragFloat3("Box Extents", &pe.shape_extents.x, 0.02f, 0.01f, 100.0f); track();
            }
            else if (pe.shape != ECS::EmissionShape::Point)
            {
                ImGui::DragFloat("Shape Radius", &pe.shape_radius, 0.02f, 0.0f, 100.0f); track();
                if (pe.shape == ECS::EmissionShape::Cone)
                {
                    ImGui::SliderFloat("Cone Angle", &pe.shape_angle, 0.5f, 120.0f); track();
                }
            }

            if (ImGui::TreeNodeEx("Color Over Lifetime Gradient", ImGuiTreeNodeFlags_DefaultOpen))
            {
                const std::string before = pdesc->capture_json(*engine_, entity).dump();
                const auto r = drawVfxColorGradientEditor("##pe_grad", pe.color_gradient, vfx_grad_sel_);
                commitWidget("Edit Particle Color Gradient", before, r);
                ImGui::TreePop();
            }

            if (ImGui::TreeNodeEx("Size Curve Over Lifetime", ImGuiTreeNodeFlags_DefaultOpen))
            {
                const std::string before = pdesc->capture_json(*engine_, entity).dump();
                const auto r = drawVfxCurveEditor("##pe_size", "Drag handles | Double-click to add | Right-click to delete",
                                                  pe.size_curve, 0.0f, 2.5f, vfx_size_sel_);
                commitWidget("Edit Particle Size Curve", before, r);
                ImGui::TreePop();
            }

            if (ImGui::TreeNode("Velocity Curve Over Lifetime"))
            {
                const std::string before = pdesc->capture_json(*engine_, entity).dump();
                const auto r = drawVfxCurveEditor("##pe_vel", "Speed multiplier along particle life (empty = 1.0)",
                                                  pe.velocity_curve, 0.0f, 2.5f, vfx_vel_sel_);
                commitWidget("Edit Particle Velocity Curve", before, r);
                ImGui::TreePop();
            }

            if (ImGui::TreeNode("Timed Bursts"))
            {
                for (size_t i = 0; i < pe.bursts.size(); ++i)
                {
                    ImGui::PushID((int)(2000 + i));
                    auto &b = pe.bursts[i];
                    ImGui::SetNextItemWidth(62.0f);
                    ImGui::DragFloat("##bt", &b.time, 0.02f, 0.0f, 30.0f, "t=%.2f"); track("Edit Burst");
                    ImGui::SameLine();
                    int cnt = (int)b.count;
                    ImGui::SetNextItemWidth(58.0f);
                    if (ImGui::DragInt("##bc", &cnt, 1, 1, 5000, "n=%d")) b.count = (uint32_t)std::max(1, cnt);
                    track("Edit Burst");
                    ImGui::SameLine();
                    int cyc = (int)b.cycles;
                    ImGui::SetNextItemWidth(54.0f);
                    if (ImGui::DragInt("##bcy", &cyc, 1, 0, 100, "x%d")) b.cycles = (uint32_t)std::max(0, cyc);
                    track("Edit Burst");
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(62.0f);
                    ImGui::DragFloat("##bi", &b.interval, 0.02f, 0.0f, 30.0f, "dt=%.2f"); track("Edit Burst");
                    ImGui::SameLine();
                    if (ImGui::SmallButton("X"))
                    {
                        const std::string before = pdesc->capture_json(*engine_, entity).dump();
                        pe.bursts.erase(pe.bursts.begin() + (ptrdiff_t)i);
                        pe.burst_states.clear();
                        pushSnap("Remove Particle Burst", before);
                        ImGui::PopID();
                        break;
                    }
                    ImGui::PopID();
                }
                if (ImGui::SmallButton("+ Add Burst"))
                {
                    const std::string before = pdesc->capture_json(*engine_, entity).dump();
                    pe.bursts.push_back({0.0f, 32, 1, 0.5f});
                    pushSnap("Add Particle Burst", before);
                }
                ImGui::TreePop();
            }

            if (ImGui::TreeNode("Particle Ribbon Trails"))
            {
                const std::string before = pdesc->capture_json(*engine_, entity).dump();
                if (ImGui::Checkbox("Enable Particle Trails", &pe.trail_enabled))
                    pushSnap("Toggle Particle Trails", before);
                if (pe.trail_enabled)
                {
                    int segs = (int)pe.trail_segments;
                    if (ImGui::DragInt("Segments", &segs, 1, 2, 32)) pe.trail_segments = (uint32_t)std::clamp(segs, 2, 32);
                    track();
                    ImGui::DragFloat("Trail Lifetime", &pe.trail_lifetime, 0.02f, 0.02f, 5.0f); track();
                    ImGui::DragFloat("Trail Width Scale", &pe.trail_width_scale, 0.02f, 0.05f, 3.0f); track();
                    ImGui::DragFloat("Trail Min Distance", &pe.trail_min_distance, 0.005f, 0.005f, 1.0f); track();
                }
                ImGui::TreePop();
            }

            if (ImGui::TreeNode("Sub-Emitters"))
            {
                std::vector<std::string> emitter_names;
                engine_->world().each<ECS::ParticleEmitterComponent>([&](ECS::Entity cand, ECS::ParticleEmitterComponent &) {
                    if (cand != entity) emitter_names.push_back(engine_->world().entityName(cand));
                });
                const char *triggers[] = {"OnBirth", "OnCollision", "OnDeath"};
                for (size_t i = 0; i < pe.sub_emitters.size(); ++i)
                {
                    ImGui::PushID((int)(3000 + i));
                    auto &se = pe.sub_emitters[i];
                    int tr_i = (int)se.trigger;
                    ImGui::SetNextItemWidth(96.0f);
                    if (ImGui::Combo("##se_tr", &tr_i, triggers, 3))
                    {
                        const std::string before = pdesc->capture_json(*engine_, entity).dump();
                        se.trigger = (ECS::SubEmitterTrigger)tr_i;
                        pushSnap("Edit Sub-Emitter Trigger", before);
                    }
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(std::max(80.0f, ImGui::GetContentRegionAvail().x - 28.0f));
                    const char *preview = se.target.empty() ? "<Select Emitter>" : se.target.c_str();
                    if (ImGui::BeginCombo("##se_tgt", preview))
                    {
                        for (const std::string &ename : emitter_names)
                        {
                            const bool selected = (se.target == ename);
                            if (ImGui::Selectable(ename.c_str(), selected))
                            {
                                const std::string before = pdesc->capture_json(*engine_, entity).dump();
                                se.target = ename;
                                pushSnap("Set Sub-Emitter Target", before);
                            }
                        }
                        ImGui::EndCombo();
                    }
                    ImGui::SameLine();
                    if (ImGui::SmallButton("X"))
                    {
                        const std::string before = pdesc->capture_json(*engine_, entity).dump();
                        pe.sub_emitters.erase(pe.sub_emitters.begin() + (ptrdiff_t)i);
                        pushSnap("Remove Sub-Emitter", before);
                        ImGui::PopID();
                        break;
                    }
                    int cnt = (int)se.count;
                    ImGui::SetNextItemWidth(70.0f);
                    if (ImGui::DragInt("Count", &cnt, 1, 1, 256)) se.count = (uint32_t)std::clamp(cnt, 1, 256);
                    track("Edit Sub-Emitter");
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(72.0f);
                    ImGui::SliderFloat("Prob", &se.probability, 0.0f, 1.0f, "%.2f"); track("Edit Sub-Emitter");
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(72.0f);
                    ImGui::SliderFloat("InheritV", &se.inherit_velocity, 0.0f, 1.5f, "%.2f"); track("Edit Sub-Emitter");
                    ImGui::PopID();
                }
                if (ImGui::SmallButton("+ Add Sub-Emitter"))
                {
                    const std::string before = pdesc->capture_json(*engine_, entity).dump();
                    ECS::ParticleSubEmitter se;
                    se.trigger = ECS::SubEmitterTrigger::OnDeath;
                    if (!emitter_names.empty()) se.target = emitter_names.front();
                    pe.sub_emitters.push_back(std::move(se));
                    pushSnap("Add Sub-Emitter", before);
                }
                ImGui::TreePop();
            }

            if (ImGui::TreeNode("Collision & Bounce"))
            {
                const std::string before = pdesc->capture_json(*engine_, entity).dump();
                bool cb = ImGui::Checkbox("Enable World Collision", &pe.collision_enabled);
                ImGui::DragFloat("Particle Radius", &pe.collision_radius, 0.005f, 0.005f, 2.0f); track();
                ImGui::SliderFloat("Bounce", &pe.bounce, 0.0f, 1.0f); track();
                ImGui::SliderFloat("Friction", &pe.friction, 0.0f, 1.0f); track();
                cb |= ImGui::Checkbox("Kill On Impact", &pe.kill_on_collision);
                if (cb) pushSnap("Toggle Particle Collision", before);
                ImGui::TreePop();
            }
        }

        void InspectorDock::drawTrailRendererEditor(ECS::Entity entity, ECS::TrailRendererComponent &tr)
        {
            const auto *tdesc = findComponentDescriptor("trail_renderer");
            auto track = [&](const char *lbl = "Edit Trail Renderer") {
                beginCompEditIfActivated(*tdesc, entity);
                commitCompEditIfDeactivated(*tdesc, entity, lbl);
            };
            auto pushSnap = [&](const char *lbl, const std::string &before_json) {
                const std::string after_json = tdesc->capture_json(*engine_, entity).dump();
                if (after_json == before_json) return;
                const uint64_t uid = uidOf(engine_->world(), entity);
                Engine *eng = engine_;
                undo_redo_->push(lbl,
                    [eng, uid, before_json]() { findComponentDescriptor("trail_renderer")->restore_json(*eng, findEntityByUid(eng->world(), uid), nlohmann::json::parse(before_json, nullptr, false)); },
                    [eng, uid, after_json]()  { findComponentDescriptor("trail_renderer")->restore_json(*eng, findEntityByUid(eng->world(), uid), nlohmann::json::parse(after_json, nullptr, false)); });
            };
            auto commitWidget = [&](const char *lbl, const std::string &before_json, const VfxWidgetEditResult &r) {
                const uint64_t uid = uidOf(engine_->world(), entity);
                if (r.started && active_comp_id_.empty())
                {
                    active_edit_uid_ = uid;
                    active_comp_id_ = tdesc->id;
                    active_before_json_ = before_json;
                }
                if (r.finished && active_comp_id_ == tdesc->id && active_edit_uid_ == uid)
                {
                    pushSnap(lbl, active_before_json_);
                    active_comp_id_.clear();
                    active_edit_uid_ = 0;
                    active_before_json_.clear();
                }
            };

            ImGui::TextColored(Theme::vec4(Theme::kNodeVfx), "Points: %zu / %u", tr.points.size(), tr.max_points);
            ImGui::SameLine();
            if (ImGui::SmallButton("Clear")) engine_->particles().clearTrail(engine_->world(), entity);
            if (onSaveAsVfx)
            {
                ImGui::SameLine();
                if (ImGui::SmallButton("Save .vfx.json")) onSaveAsVfx(entity);
            }

            ImGui::TextDisabled("Trail Presets:");
            for (uint32_t i = 0; i < Particles::kTrailPresetCount; ++i)
            {
                if (i > 0) ImGui::SameLine();
                const auto preset = (Particles::TrailPreset)i;
                const char *pname = Particles::trailPresetName(preset);
                if (ImGui::SmallButton(pname))
                {
                    const std::string before = tdesc->capture_json(*engine_, entity).dump();
                    Particles::applyTrailPreset(tr, preset);
                    engine_->particles().clearTrail(engine_->world(), entity);
                    pushSnap((std::string("Apply Trail Preset ") + pname).c_str(), before);
                }
            }

            ImGui::Separator();
            const std::string fb = tdesc->capture_json(*engine_, entity).dump();
            bool fc = ImGui::Checkbox("Enabled", &tr.enabled);
            ImGui::SameLine();
            fc |= ImGui::Checkbox("Emitting", &tr.emitting);
            ImGui::SameLine();
            fc |= ImGui::Checkbox("Local Space", &tr.local_coords);
            if (fc) pushSnap("Toggle Trail Flags", fb);

            ImGui::DragFloat("Lifetime (s)", &tr.lifetime, 0.02f, 0.02f, 15.0f); track();
            ImGui::DragFloat("Min Vertex Dist", &tr.min_vertex_distance, 0.005f, 0.005f, 5.0f); track();
            int max_pts = (int)tr.max_points;
            if (ImGui::DragInt("Max Points", &max_pts, 2, 2, 1024)) tr.max_points = (uint32_t)std::clamp(max_pts, 2, 1024);
            track();
            ImGui::DragFloat("Width Start", &tr.width_start, 0.01f, 0.0f, 10.0f); track();
            ImGui::DragFloat("Width End", &tr.width_end, 0.01f, 0.0f, 10.0f); track();

            const char *blends[] = {"Alpha Blend", "Additive Glow"};
            int bl_i = (int)tr.blend_mode;
            if (ImGui::Combo("Blend Mode", &bl_i, blends, 2))
            {
                const std::string before = tdesc->capture_json(*engine_, entity).dump();
                tr.blend_mode = (ECS::BlendMode)bl_i;
                pushSnap("Change Trail Blend Mode", before);
            }
            const char *aligns[] = {"View (Camera)", "World Up (Flat)", "Local Y (Blade)"};
            int al_i = (int)tr.alignment;
            if (ImGui::Combo("Alignment", &al_i, aligns, 3))
            {
                const std::string before = tdesc->capture_json(*engine_, entity).dump();
                tr.alignment = (ECS::TrailAlignment)al_i;
                pushSnap("Change Trail Alignment", before);
            }
            const char *uvs[] = {"Stretch (0..1)", "Tile (World Length)"};
            int uv_i = (int)tr.uv_mode;
            if (ImGui::Combo("UV Mode", &uv_i, uvs, 2))
            {
                const std::string before = tdesc->capture_json(*engine_, entity).dump();
                tr.uv_mode = (ECS::TrailUVMode)uv_i;
                pushSnap("Change Trail UV Mode", before);
            }
            if (tr.uv_mode == ECS::TrailUVMode::Tile)
            {
                ImGui::DragFloat("Tile Length", &tr.tile_length, 0.05f, 0.05f, 20.0f); track();
            }

            char tbuf[256] = {};
            std::snprintf(tbuf, sizeof(tbuf), "%s", tr.texture.c_str());
            if (ImGui::InputText("Trail Texture", tbuf, sizeof(tbuf))) tr.texture = tbuf;
            track("Edit Trail Texture");
            if (ImGui::BeginDragDropTarget())
            {
                if (const ImGuiPayload *pl = ImGui::AcceptDragDropPayload("GENESIS_VFS_ASSET"))
                {
                    const std::string before = tdesc->capture_json(*engine_, entity).dump();
                    tr.texture = stripResPrefix(std::string((const char *)pl->Data));
                    pushSnap("Assign Trail Texture", before);
                }
                ImGui::EndDragDropTarget();
            }
            {
                const std::string before = tdesc->capture_json(*engine_, entity).dump();
                if (drawVfxBuiltinTextureBar("##tr_tex", tr.texture))
                    pushSnap("Select Builtin Trail Texture", before);
            }

            if (ImGui::TreeNodeEx("Trail Color Gradient", ImGuiTreeNodeFlags_DefaultOpen))
            {
                const std::string before = tdesc->capture_json(*engine_, entity).dump();
                const auto r = drawVfxColorGradientEditor("##tr_grad", tr.color_gradient, trail_grad_sel_);
                commitWidget("Edit Trail Color Gradient", before, r);
                ImGui::TreePop();
            }
            if (ImGui::TreeNode("Trail Width Curve"))
            {
                const std::string before = tdesc->capture_json(*engine_, entity).dump();
                const auto r = drawVfxCurveEditor("##tr_width", "Width multiplier along trail lifetime",
                                                  tr.width_curve, 0.0f, 2.5f, trail_width_sel_);
                commitWidget("Edit Trail Width Curve", before, r);
                ImGui::TreePop();
            }
        }

        void InspectorDock::drawAddComponentPopup(ECS::Entity entity)
        {
            ImGui::SetNextWindowSize(ImVec2(320.0f, 380.0f), ImGuiCond_Appearing);
            if (!ImGui::BeginPopup("##add_component_popup"))
                return;

            char sbuf[128] = {};
            std::snprintf(sbuf, sizeof(sbuf), "%s", add_comp_search_.c_str());
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::InputTextWithHint("##ac_s", "Search components (e.g. Video, Sequence)...", sbuf, sizeof(sbuf)))
                add_comp_search_ = sbuf;
            ImGui::Separator();

            ImGui::BeginChild("##ac_list", ImVec2(0.0f, 0.0f), false);
            // Group by category so related components stay together with no duplicate headings.
            std::vector<std::string> cat_order;
            const auto &all = allComponentDescriptors();
            for (const auto &desc : all)
            {
                if (desc.has(*engine_, entity)) continue;
                if (!icontainsIns(desc.display_name, add_comp_search_) &&
                    !icontainsIns(desc.category, add_comp_search_) &&
                    !icontainsIns(desc.id, add_comp_search_))
                    continue;
                if (std::find(cat_order.begin(), cat_order.end(), desc.category) == cat_order.end())
                    cat_order.push_back(desc.category);
            }
            for (const std::string &cat : cat_order)
            {
                ImGui::Spacing();
                ImGui::TextColored(Theme::vec4(Theme::kAccentBright), "%s", cat.c_str());
                for (const auto &desc : all)
                {
                    if (desc.category != cat || desc.has(*engine_, entity)) continue;
                    if (!icontainsIns(desc.display_name, add_comp_search_) &&
                        !icontainsIns(desc.category, add_comp_search_) &&
                        !icontainsIns(desc.id, add_comp_search_))
                        continue;
                    if (ImGui::Selectable(("  " + desc.display_name).c_str()))
                    {
                        desc.add_default(*engine_, entity);
                        const std::string snap = desc.capture_json(*engine_, entity).dump();
                        const uint64_t uid = uidOf(engine_->world(), entity);
                        const std::string cid = desc.id;
                        const std::string cname = desc.display_name;
                        Engine *eng = engine_;

                        undo_redo_->push(
                            "Add " + cname,
                            [eng, uid, cid]() {
                                ECS::Entity c = findEntityByUid(eng->world(), uid);
                                if (const auto *d = findComponentDescriptor(cid))
                                    if (c.valid()) d->remove(*eng, c);
                            },
                            [eng, uid, cid, snap]() {
                                ECS::Entity c = findEntityByUid(eng->world(), uid);
                                if (const auto *d = findComponentDescriptor(cid))
                                    if (c.valid()) d->restore_json(*eng, c, nlohmann::json::parse(snap, nullptr, false));
                            });
                        if (onLog) onLog("Added component '" + cname + "'");
                        ImGui::CloseCurrentPopup();
                    }
                }
            }
            ImGui::EndChild();
            ImGui::EndPopup();
        }

        void InspectorDock::drawAnimationPlayerEditor(ECS::Entity entity, ECS::AnimationPlayerComponent &ap)
        {
            ECS::World &world = engine_->world();
            auto *at = world.getComponent<ECS::AnimationTreeComponent>(entity);
            const bool tree_driving = at && at->enabled && at->tree.active && at->tree.root;
            ImGui::Checkbox("Enabled##ap", &ap.enabled);
            ImGui::SameLine();
            ImGui::Checkbox("Auto Play##ap", &ap.auto_play);
            if (tree_driving)
            {
                ImGui::TextColored(Theme::vec4(Theme::kWarning),
                                   "Overridden by AnimationTree");
            }
            ImGui::BeginDisabled(tree_driving);
            const std::vector<std::string> clip_names = ap.library ? ap.library->names() : std::vector<std::string>{};
            const std::string cur = tree_driving ? std::string("(Driven by AnimationTree)")
                                                 : ap.player.currentClip();
            if (ImGui::BeginCombo("Clip##ap", cur.empty() ? "(none)" : cur.c_str()))
            {
                for (const auto &cname : clip_names)
                {
                    if (ImGui::Selectable(cname.c_str(), cur == cname))
                    {
                        ap.initial_clip = cname;
                        ap.player.crossFade(cname, 0.2f);
                    }
                }
                ImGui::EndCombo();
            }
            float spd = ap.player.speed();
            if (ImGui::DragFloat("Speed##ap", &spd, 0.05f, -3.0f, 3.0f, "%.2fx")) ap.player.setSpeed(spd);
            ImGui::Checkbox("Apply Root Motion##ap", &ap.apply_root_motion);
            if (ImGui::SmallButton(ap.player.isPaused() ? "Resume##ap" : "Pause##ap"))
                ap.player.pause(!ap.player.isPaused());
            ImGui::SameLine();
            if (ImGui::SmallButton("Stop##ap")) ap.player.stop();
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::SmallButton("Open Animation Editor##ap") && onFocusAnimationEditor)
                onFocusAnimationEditor();
            if (!ap.clip_assets.empty())
            {
                ImGui::TextDisabled("Clip Assets: %zu", ap.clip_assets.size());
            }
        }

        void InspectorDock::drawAnimationTreeEditor(ECS::Entity entity, ECS::AnimationTreeComponent &at)
        {
            const auto *adesc = findComponentDescriptor("animation_tree");
            ImGui::Checkbox("Enabled##at", &at.enabled);
            ImGui::SameLine();
            ImGui::Checkbox("Active##at", &at.tree.active);
            if (!at.tree.graph_asset.empty())
                ImGui::TextDisabled("Graph: %s", at.tree.graph_asset.c_str());
            if (auto *sm = Animation::findStateMachine(at.tree.root))
            {
                ImGui::TextColored(Theme::vec4(Theme::kSuccess), "State: %s%s",
                                   sm->currentState().empty() ? "(none)" : sm->currentState().c_str(),
                                   sm->transitioning() ? " (blending)" : "");
                for (size_t i = 0; i < sm->states.size(); ++i)
                {
                    if (i > 0 && i % 3 != 0) ImGui::SameLine();
                    if (ImGui::SmallButton((sm->states[i].name + "##qt").c_str()))
                        sm->travel(sm->states[i].name);
                }
            }
            for (const auto &kv : at.tree.parameters())
            {
                float v = kv.second;
                if (ImGui::SliderFloat((kv.first + "##atp").c_str(), &v, -1.0f, 1.5f, "%.2f"))
                {
                    at.tree.setParameter(kv.first, v);
                    if (auto *sm = Animation::findStateMachine(at.tree.root)) sm->setFloat(kv.first, v);
                }
            }
            for (const auto &kv : at.tree.boolParameters())
            {
                bool b = kv.second;
                if (ImGui::Checkbox((kv.first + "##atb").c_str(), &b))
                {
                    at.tree.setBool(kv.first, b);
                    if (auto *sm = Animation::findStateMachine(at.tree.root)) sm->setCondition(kv.first, b);
                }
            }
            if (ImGui::SmallButton("Open Animation Editor##at") && onFocusAnimationEditor)
                onFocusAnimationEditor();
            if (onSaveAnimGraph)
            {
                ImGui::SameLine();
                if (ImGui::SmallButton("Save .animgraph.json##at")) onSaveAnimGraph(entity);
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Locomotion Preset##at"))
            {
                const std::string before = adesc ? adesc->capture_json(*engine_, entity).dump() : std::string();
                AnimationEditor::applyLocomotionPreset(*engine_, entity, true);
                if (adesc && undo_redo_ && !before.empty())
                {
                    const std::string after = adesc->capture_json(*engine_, entity).dump();
                    const uint64_t uid = uidOf(engine_->world(), entity);
                    Engine *eng = engine_;
                    undo_redo_->push("Apply Locomotion Preset",
                        [eng, uid, before]() { findComponentDescriptor("animation_tree")->restore_json(*eng, findEntityByUid(eng->world(), uid), nlohmann::json::parse(before, nullptr, false)); },
                        [eng, uid, after]()  { findComponentDescriptor("animation_tree")->restore_json(*eng, findEntityByUid(eng->world(), uid), nlohmann::json::parse(after, nullptr, false)); });
                }
            }
        }

        void InspectorDock::drawNavMeshEditor(ECS::Entity /*entity*/, ECS::NavMeshVolumeComponent &nm)
        {
            ImGui::Checkbox("Enabled##nm", &nm.enabled);
            ImGui::SameLine();
            ImGui::Checkbox("Debug Draw##nm", &nm.debug_draw);
            ImGui::Checkbox("Auto Bake##nm", &nm.auto_bake);
            bool changed = false;
            changed |= ImGui::DragFloat("Cell Size##nm", &nm.settings.cell_size, 0.02f, 0.15f, 2.0f, "%.2fm");
            changed |= ImGui::DragFloat("Agent Radius##nm", &nm.settings.agent_radius, 0.02f, 0.1f, 2.0f, "%.2fm");
            changed |= ImGui::DragFloat("Max Slope##nm", &nm.settings.max_slope_degrees, 1.0f, 10.0f, 75.0f, "%.0f deg");
            changed |= ImGui::DragFloat("Max Step##nm", &nm.settings.max_step_height, 0.02f, 0.05f, 2.0f, "%.2fm");
            if (changed) nm.dirty = true;
            if (ImGui::SmallButton("Bake NavMesh##nm") && engine_ && engine_->hasNavigation())
                engine_->navigation().bakeNavMesh(engine_->world());
            if (nm.nav_mesh && nm.nav_mesh->valid())
            {
                const auto &s = nm.nav_mesh->stats();
                ImGui::TextDisabled("Grid %dx%d | Walkable %u | Carved %u", s.width, s.depth, s.walkable_cells, s.carved_cells);
            }
        }

        void InspectorDock::drawNavObstacleEditor(ECS::Entity /*entity*/, ECS::NavObstacleComponent &no)
        {
            ImGui::Checkbox("Enabled##no", &no.enabled);
            ImGui::SameLine();
            ImGui::Checkbox("Carve NavMesh##no", &no.carve);
            const char *shapes[] = {"Box", "Cylinder"};
            int si = (int)no.shape;
            if (ImGui::Combo("Shape##no", &si, shapes, 2)) no.shape = (ECS::NavObstacleShape)si;
            if (no.shape == ECS::NavObstacleShape::Box)
                ImGui::DragFloat3("Half Extents##no", &no.half_extents.x, 0.05f, 0.05f, 20.0f);
            else
            {
                ImGui::DragFloat("Radius##no", &no.radius, 0.05f, 0.05f, 20.0f);
                ImGui::DragFloat("Height##no", &no.height, 0.05f, 0.1f, 20.0f);
            }
            ImGui::DragFloat("Area Cost (0=Block)##no", &no.area_cost, 0.1f, 0.0f, 50.0f, "%.1f");
        }

        void InspectorDock::drawNavAgentEditor(ECS::Entity entity, ECS::NavAgentComponent &na)
        {
            ImGui::Checkbox("Enabled##na", &na.enabled);
            ImGui::SameLine();
            ImGui::Checkbox("Debug Path##na", &na.debug_draw);
            ImGui::DragFloat("Max Speed##na", &na.max_speed, 0.1f, 0.0f, 25.0f, "%.2f m/s");
            ImGui::DragFloat("Acceleration##na", &na.acceleration, 0.2f, 0.1f, 50.0f);
            ImGui::DragFloat("Stopping Dist##na", &na.stopping_distance, 0.05f, 0.05f, 5.0f);
            ImGui::Checkbox("Crowd Avoidance##na", &na.avoidance_enabled);
            if (na.avoidance_enabled)
                ImGui::DragFloat("Avoid Radius##na", &na.avoidance_radius, 0.05f, 0.1f, 5.0f);
            ImGui::Checkbox("Sync Anim Speed##na", &na.sync_animation_speed);
            ImGui::TextDisabled("Waypoints: %zu | Rem: %.2fm", na.path.size(), na.remaining_distance);
            if (ImGui::SmallButton("Stop##na") && engine_ && engine_->hasNavigation())
                engine_->navigation().stopAgent(engine_->world(), entity);
            ImGui::SameLine();
            if (ImGui::SmallButton("Open AI & Nav Editor##na") && onFocusNavBtEditor)
                onFocusNavBtEditor();
        }

        void InspectorDock::drawBehaviorTreeEditor(ECS::Entity entity, ECS::BehaviorTreeComponent &bt)
        {
            ImGui::Checkbox("Enabled##bt", &bt.enabled);
            ImGui::SameLine();
            ImGui::Checkbox("Active##bt", &bt.active);
            ImGui::DragFloat("Tick Interval##bt", &bt.tick_interval, 0.01f, 0.0f, 2.0f, "%.2fs");
            if (!bt.tree_asset.empty()) ImGui::TextDisabled("Asset: %s", bt.tree_asset.c_str());
            ImGui::TextColored(Theme::vec4(Theme::kSuccess), "Status: %s (%s)",
                               Navigation::btStatusName(bt.last_status),
                               bt.active_node_name.empty() ? "-" : bt.active_node_name.c_str());
            if (ImGui::SmallButton("Open AI & Nav Editor##bt") && onFocusNavBtEditor)
                onFocusNavBtEditor();
            if (onSaveBehaviorTree)
            {
                ImGui::SameLine();
                if (ImGui::SmallButton("Save .bt.json##bt")) onSaveBehaviorTree(entity);
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Reset##bt")) bt.tree.reset();
        }

    } // namespace Editor
} // namespace Genesis
