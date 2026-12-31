/*
 * Genesis Render Editor - Godot 4 Style Scene Hierarchy Dock
 */
#include "editor/ui/scene_tree_dock.hpp"
#include "assets/asset_types.hpp"
#include "game/world_2d.hpp"
#include "game/ui_layout.hpp"
#include "scene/prefab.hpp"
#include "editor/bridge/scene_io_bridge.hpp"
#include "editor/core/component_registry.hpp"
#include "editor/core/editor_commands.hpp"
#include "editor/ui/editor_theme.hpp"
#include "particles/particle_system.hpp"
#include <SDL2/SDL.h>

#include "imgui.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>

namespace Genesis
{
    namespace Editor
    {
        namespace
        {
            bool icontainsStr(const std::string &hay, const std::string &needle)
            {
                if (needle.empty()) return true;
                auto it = std::search(hay.begin(), hay.end(), needle.begin(), needle.end(),
                                      [](char a, char b) {
                                          return std::tolower((unsigned char)a) == std::tolower((unsigned char)b);
                                      });
                return it != hay.end();
            }
        } // namespace

        void SceneTreeDock::initialize(Engine *engine,
                                       UidGenerator *uids,
                                       SelectionManager *selection,
                                       UndoRedoManager *undo_redo)
        {
            engine_ = engine;
            uids_ = uids;
            selection_ = selection;
            undo_redo_ = undo_redo;
        }

        void SceneTreeDock::openAddNodePopup(ECS::Entity parent)
        {
            add_parent_uid_ = (engine_ && parent.valid()) ? uidOf(engine_->world(), parent) : 0;
            modal_search_.clear();
            open_add_modal_ = true;
        }

        ECS::Entity SceneTreeDock::createGaussianSplat(const std::string &path, const Math::Vec3 &position)
        {
            if (!engine_ || Assets::defaultImportTypeForPath(path) != Assets::ImportResourceType::GaussianSplat)
                return ECS::nullEntity();
            std::string error;
            if (!engine_->render().getOrLoadGaussianCloud(path, &error))
            {
                if (onLog) onLog("Cannot import point cloud " + path + " / " + error);
                return ECS::nullEntity();
            }
            return createNodeInteractive(EditorNodeKind::Node3D, std::filesystem::path(path).stem().string(),
                                         "gaussian_splat", ECS::nullEntity(), [&](ECS::Entity e) {
                auto &world = engine_->world();
                world.getComponent<ECS::GaussianSplatComponent>(e)->source_path = path;
                world.getComponent<ECS::TransformComponent>(e)->setPosition(position);
            });
        }

        ECS::Entity SceneTreeDock::createNodeInteractive(EditorNodeKind kind,
                                                         const std::string &custom_name,
                                                         const std::string &extra_preset,
                                                         ECS::Entity parent,
                                                         const std::function<void(ECS::Entity)> &setup)
        {
            if (!engine_ || !uids_ || !undo_redo_ || !selection_) return ECS::nullEntity();
            ECS::World &world = engine_->world();

            const std::string base_name = makeUniqueEntityName(
                world, !custom_name.empty() ? custom_name : nodeKindName(kind));
            ECS::Entity e = world.createEntity(base_name);
            auto &tc = world.addComponent<ECS::TransformComponent>(e);
            auto &meta = world.addComponent<EditorMetaComponent>(e);
            meta.uid = uids_->next();
            meta.kind = kind;
            meta.visible = true;
            meta.locked = false;

            switch (kind)
            {
            case EditorNodeKind::Node3D:
                if (extra_preset == "terrain3d" || extra_preset == "gaussian_splat")
                    findComponentDescriptor(extra_preset)->add_default(*engine_, e);
                break;
            case EditorNodeKind::MeshInstance3D:
            {
                const std::string prim = !extra_preset.empty() ? extra_preset : "box";
                const float sz = (prim == "plane") ? 10.0f : 1.0f;
                setEntityPrimitiveMesh(*engine_, e, prim, sz, 32);
                makeEntityMaterialUnique(*engine_, e, base_name + "_Mat");
                if (prim != "plane") tc.setPosition(Math::Vec3(0.0f, 0.55f, 0.0f));
                break;
            }
            case EditorNodeKind::DirectionalLight3D:
            {
                auto &l = world.addComponent<ECS::LightComponent>(e);
                l.type = ECS::LightType::Directional;
                l.intensity = 3.2f;
                l.cast_shadow = true;
                tc.setEulerDegrees(-48.0f, 35.0f, 0.0f);
                tc.setPosition(Math::Vec3(0.0f, 5.0f, 0.0f));
                break;
            }
            case EditorNodeKind::OmniLight3D:
            {
                auto &l = world.addComponent<ECS::LightComponent>(e);
                l.type = ECS::LightType::Point;
                l.color = Math::Color(1.0f, 0.86f, 0.65f, 1.0f);
                l.intensity = 4.5f;
                l.range = 10.0f;
                tc.setPosition(Math::Vec3(0.0f, 2.0f, 0.0f));
                break;
            }
            case EditorNodeKind::SpotLight3D:
            {
                auto &l = world.addComponent<ECS::LightComponent>(e);
                l.type = ECS::LightType::Spot;
                l.intensity = 6.0f;
                l.range = 14.0f;
                l.spot_inner_degrees = 18.0f;
                l.spot_outer_degrees = 32.0f;
                tc.setPosition(Math::Vec3(0.0f, 4.0f, 2.0f));
                tc.setEulerDegrees(-55.0f, 0.0f, 0.0f);
                break;
            }
            case EditorNodeKind::Camera3D:
            {
                auto &cam = world.addComponent<ECS::CameraComponent>(e);
                cam.fov_degrees = 60.0f;
                cam.active = false;
                tc.setPosition(Math::Vec3(0.0f, 2.5f, 7.5f));
                break;
            }
            case EditorNodeKind::WorldEnvironment:
            {
                auto &env = world.addComponent<ECS::EnvironmentComponent>(e);
                env.hdr_equirect_path = "textures/sky_equirect.hdr";
                env.env_intensity = 1.0f;
                env.show_skybox = true;
                env.ibl_dirty = true;
                break;
            }
            case EditorNodeKind::ParticleEmitter3D:
            {
                ECS::ParticleEmitterComponent pe;
                Particles::ParticlePreset preset = Particles::ParticlePreset::Fire;
                Particles::parseParticlePreset(extra_preset, preset);
                Particles::applyPreset(pe, preset);
                if (pe.texture.empty()) pe.texture = "builtin:soft";
                world.addComponent<ECS::ParticleEmitterComponent>(e, pe);
                tc.setPosition(Math::Vec3(0.0f, 0.6f, 0.0f));
                break;
            }
            case EditorNodeKind::TrailRenderer3D:
            {
                ECS::TrailRendererComponent tr;
                if (extra_preset == "fire") Particles::applyTrailPreset(tr, Particles::TrailPreset::FireTrail);
                else if (extra_preset == "blade") Particles::applyTrailPreset(tr, Particles::TrailPreset::BladeSlash);
                else if (extra_preset == "smoke") Particles::applyTrailPreset(tr, Particles::TrailPreset::SmokeWake);
                else Particles::applyTrailPreset(tr, Particles::TrailPreset::EnergyRibbon);
                world.addComponent<ECS::TrailRendererComponent>(e, std::move(tr));
                tc.setPosition(Math::Vec3(0.0f, 1.0f, 0.0f));
                break;
            }
            case EditorNodeKind::RigidBody3D:
            {
                if (extra_preset == "static")
                {
                    auto &rb = world.addComponent<ECS::RigidBodyComponent>(e);
                    rb.type = ECS::BodyType::Static;
                    world.addComponent<ECS::ColliderComponent>(e);
                }
                else
                {
                    setEntityPrimitiveMesh(*engine_, e, "box", 1.0f, 24);
                    makeEntityMaterialUnique(*engine_, e, base_name + "_Mat");
                    auto &rb = world.addComponent<ECS::RigidBodyComponent>(e);
                    rb.type = ECS::BodyType::Dynamic;
                    world.addComponent<ECS::ColliderComponent>(e);
                    tc.setPosition(Math::Vec3(0.0f, 3.0f, 0.0f));
                }
                break;
            }
            case EditorNodeKind::Label3D:
            {
                auto &txt = world.addComponent<ECS::TextComponent>(e);
                txt.text = base_name;
                txt.screen_space = false;
                txt.billboard = true;
                txt.outline = 0.22f;
                txt.size = 0.28f;
                tc.setPosition(Math::Vec3(0.0f, 2.0f, 0.0f));
                break;
            }
            case EditorNodeKind::AudioStreamPlayer3D:
            {
                world.addComponent<ECS::AudioStreamPlayer3DComponent>(e);
                tc.setPosition(Math::Vec3(0.0f, 1.2f, 0.0f));
                break;
            }
            case EditorNodeKind::AudioListener3D:
            {
                world.addComponent<ECS::AudioListener3DComponent>(e);
                break;
            }
            case EditorNodeKind::TileMap:
                world.addComponent<ECS::TileMapComponent>(e);
                break;
            case EditorNodeKind::Camera2D:
                world.addComponent<ECS::Camera2DComponent>(e);
                break;
            case EditorNodeKind::Physics2D:
                world.addComponent<ECS::Body2DComponent>(e);
                break;
            case EditorNodeKind::UILayout:
            {
                auto &l = world.addComponent<ECS::UILayoutComponent>(e);
                auto &w = world.addComponent<ECS::UIWidgetComponent>(e);
                w.kind = ECS::UIWidgetKind::Panel;
                l.size = {320.0f, 220.0f};
                l.offset = {40.0f, 40.0f};
                if (extra_preset == "vbox") l.layout = ECS::UILayoutMode::Vertical;
                else if (extra_preset == "hbox") { l.layout = ECS::UILayoutMode::Horizontal; l.size = {460.0f, 80.0f}; }
                else if (extra_preset == "grid") { l.layout = ECS::UILayoutMode::Grid; l.columns = 2; }
                else if (extra_preset == "scroll")
                {
                    l.layout = ECS::UILayoutMode::Vertical;
                    l.clip_children = true;
                    l.scrollable = true;
                }
                break;
            }
            case EditorNodeKind::UIWidget:
            {
                auto &l = world.addComponent<ECS::UILayoutComponent>(e);
                auto &w = world.addComponent<ECS::UIWidgetComponent>(e);
                l.offset = {60.0f, 60.0f};
                l.padding = {0.0f, 0.0f};
                if (extra_preset == "label") { w.kind = ECS::UIWidgetKind::Label; w.text = "UI Label"; l.size = {200, 32}; }
                else if (extra_preset == "button") { w.kind = ECS::UIWidgetKind::Button; w.text = "Button"; l.size = {160, 40}; }
                else if (extra_preset == "image") { w.kind = ECS::UIWidgetKind::Image; w.texture = "textures/checker_albedo.png"; l.size = {96, 96}; }
                else if (extra_preset == "progress") { w.kind = ECS::UIWidgetKind::ProgressBar; w.value = 0.65f; l.size = {220, 24}; }
                else if (extra_preset == "toggle") { w.kind = ECS::UIWidgetKind::Toggle; w.text = "Enable Option"; w.checked = true; l.size = {220, 34}; }
                else if (extra_preset == "slider") { w.kind = ECS::UIWidgetKind::Slider; w.text = "Power"; w.min_value = 0; w.max_value = 100; w.value = 60; l.size = {240, 46}; }
                else if (extra_preset == "input") { w.kind = ECS::UIWidgetKind::TextInput; w.placeholder = "Enter text..."; l.size = {240, 38}; }
                break;
            }
            case EditorNodeKind::Node2D:
                meta.canvas_pos = Math::Vec2(120.0f, 100.0f);
                meta.canvas_size = Math::Vec2(64.0f, 64.0f);
                break;
            case EditorNodeKind::Sprite2D:
                meta.canvas_pos = Math::Vec2(160.0f, 120.0f);
                meta.canvas_size = Math::Vec2(128.0f, 128.0f);
                meta.canvas_texture = "textures/checker_albedo.png";
                break;
            case EditorNodeKind::Label2D:
                meta.canvas_pos = Math::Vec2(48.0f, 40.0f);
                meta.canvas_size = Math::Vec2(280.0f, 40.0f);
                meta.canvas_text = "Genesis 2D HUD Label";
                meta.canvas_font_size = 24.0f;
                break;
            case EditorNodeKind::ColorRect2D:
                meta.canvas_pos = Math::Vec2(80.0f, 80.0f);
                meta.canvas_size = Math::Vec2(220.0f, 96.0f);
                meta.canvas_color = Math::Color(0.16f, 0.24f, 0.36f, 0.85f);
                break;
            case EditorNodeKind::AudioStreamPlayer2D:
                meta.canvas_pos = Math::Vec2(200.0f, 180.0f);
                world.addComponent<ECS::AudioStreamPlayer2DComponent>(e);
                break;
            default:
                break;
            }

            // Snapshot the completed node, including the dropped resource and its placement.
            if (setup) setup(e);
            if (parent.valid() && world.isAlive(parent))
            {
                world.setParent(e, parent);
                syncVisibilityRecursive(world, e);
            }

            const uint64_t created_uid = meta.uid;
            const uint64_t parent_uid = parent.valid() ? uidOf(world, parent) : 0;
            const std::string snap = SceneIoBridge::serializeEntitySubtree(*engine_, e, asset_root_);
            Engine *eng = engine_;
            UidGenerator *ug = uids_;
            SelectionManager *sel = selection_;
            const std::string root = asset_root_;

            undo_redo_->push(
                "Create " + base_name,
                [eng, sel, created_uid, previous = sel->uids()]() {
                    ECS::Entity cur = findEntityByUid(eng->world(), created_uid);
                    if (cur.valid())
                    {
                        removeEntityMesh(*eng, cur);
                        eng->world().destroyEntity(cur);
                        sel->setUids(previous);
                        sel->pruneDead(eng->world());
                    }
                },
                [eng, ug, sel, snap, parent_uid, root]() {
                    ECS::Entity restored = SceneIoBridge::instantiateEntitySubtree(*eng, snap, root, *ug, true);
                    if (restored.valid())
                    {
                        ECS::Entity p = parent_uid ? findEntityByUid(eng->world(), parent_uid) : ECS::nullEntity();
                        if (p.valid()) eng->world().setParent(restored, p);
                        syncVisibilityRecursive(eng->world(), restored);
                        sel->selectEntity(eng->world(), restored, false);
                    }
                });

            selection_->selectEntity(world, e, false);
            if (onLog) onLog("Created node '" + base_name + "'");
            return e;
        }

        void SceneTreeDock::duplicateSelection()
        {
            if (!engine_ || !uids_ || !selection_ || !undo_redo_ || selection_->empty()) return;
            ECS::World &world = engine_->world();
            ECS::Entity src = selection_->primaryEntity(world);
            if (!src.valid()) return;

            ECS::Entity parent = world.parentOf(src);
            const std::string snap_src = SceneIoBridge::serializeEntitySubtree(*engine_, src, asset_root_);
            ECS::Entity dup = SceneIoBridge::instantiateEntitySubtree(*engine_, snap_src, asset_root_, *uids_, false);
            if (!dup.valid()) return;

            if (parent.valid()) world.setParent(dup, parent);
            world.setEntityName(dup, makeUniqueEntityName(world, world.entityName(dup) + " Copy", dup));
            if (auto *tc = world.getComponent<ECS::TransformComponent>(dup))
            {
                tc->position += Math::Vec3(0.6f, 0.0f, 0.6f);
                tc->local_dirty = true;
            }
            const auto *mesh = world.getComponent<ECS::MeshComponent>(dup);
            if (mesh && !usesModelMaterials(*mesh))
                makeEntityMaterialUnique(*engine_, dup);

            const uint64_t dup_uid = uidOf(world, dup);
            const uint64_t parent_uid = parent.valid() ? uidOf(world, parent) : 0;
            const std::string snap_dup = SceneIoBridge::serializeEntitySubtree(*engine_, dup, asset_root_);
            Engine *eng = engine_;
            UidGenerator *ug = uids_;
            SelectionManager *sel = selection_;
            const std::string root = asset_root_;

            undo_redo_->push(
                "Duplicate Node",
                [eng, sel, dup_uid]() {
                    ECS::Entity cur = findEntityByUid(eng->world(), dup_uid);
                    if (cur.valid())
                    {
                        removeEntityMesh(*eng, cur);
                        sel->removeUid(dup_uid);
                        eng->world().destroyEntity(cur);
                    }
                },
                [eng, ug, sel, snap_dup, parent_uid, root]() {
                    ECS::Entity r = SceneIoBridge::instantiateEntitySubtree(*eng, snap_dup, root, *ug, true);
                    if (r.valid())
                    {
                        ECS::Entity p = parent_uid ? findEntityByUid(eng->world(), parent_uid) : ECS::nullEntity();
                        if (p.valid()) eng->world().setParent(r, p);
                        sel->selectEntity(eng->world(), r, false);
                    }
                });

            selection_->selectEntity(world, dup, false);
        }

        void SceneTreeDock::deleteSelection()
        {
            if (!engine_ || !uids_ || !selection_ || !undo_redo_ || selection_->empty()) return;
            ECS::World &world = engine_->world();
            ECS::Entity target = selection_->primaryEntity(world);
            if (!target.valid()) return;

            const std::string label = world.entityName(target);
            const uint64_t del_uid = uidOf(world, target);
            const ECS::Entity parent = world.parentOf(target);
            const uint64_t parent_uid = parent.valid() ? uidOf(world, parent) : 0;
            const std::string snap = SceneIoBridge::serializeEntitySubtree(*engine_, target, asset_root_);

            // Recursively unbind GPU meshes in subtree before destroying
            std::function<void(ECS::Entity)> cleanMeshes = [&](ECS::Entity cur) {
                for (ECS::Entity ch : world.childrenOf(cur)) cleanMeshes(ch);
                removeEntityMesh(*engine_, cur);
            };
            cleanMeshes(target);
            selection_->removeUid(del_uid);
            world.destroyEntity(target);

            Engine *eng = engine_;
            UidGenerator *ug = uids_;
            SelectionManager *sel = selection_;
            const std::string root = asset_root_;
            undo_redo_->push(
                "Delete " + label,
                [eng, ug, sel, snap, parent_uid, root]() {
                    ECS::Entity r = SceneIoBridge::instantiateEntitySubtree(*eng, snap, root, *ug, true);
                    if (r.valid())
                    {
                        ECS::Entity p = parent_uid ? findEntityByUid(eng->world(), parent_uid) : ECS::nullEntity();
                        if (p.valid()) eng->world().setParent(r, p);
                        sel->selectEntity(eng->world(), r, false);
                    }
                },
                [eng, sel, del_uid]() {
                    ECS::Entity cur = findEntityByUid(eng->world(), del_uid);
                    if (cur.valid())
                    {
                        removeEntityMesh(*eng, cur);
                        sel->removeUid(del_uid);
                        eng->world().destroyEntity(cur);
                    }
                });
            if (onLog) onLog("Deleted node '" + label + "'");
        }

        void SceneTreeDock::reparentWithUndo(ECS::Entity child, ECS::Entity new_parent)
        {
            if (!engine_ || !undo_redo_) return;
            ECS::World &world = engine_->world();
            if (!world.isAlive(child) || wouldCreateCycle(world, child, new_parent))
                return;
            ECS::Entity old_parent = world.parentOf(child);
            if (old_parent == new_parent) return;

            const uint64_t child_uid = uidOf(world, child);
            const uint64_t old_p_uid = old_parent.valid() ? uidOf(world, old_parent) : 0;
            const uint64_t new_p_uid = new_parent.valid() ? uidOf(world, new_parent) : 0;

            const Math::Mat4 world_before = computeEntityWorldMatrix(world, child);
            world.setParent(child, new_parent);
            Math::Vec3 wp, ws; Math::Quat wr;
            decomposeTRS(world_before, wp, wr, ws);
            setEntityWorldTRS(world, child, wp, wr, ws);
            syncVisibilityRecursive(world, child);

            Engine *eng = engine_;
            undo_redo_->push(
                "Reparent Node",
                [eng, child_uid, old_p_uid]() {
                    ECS::World &w = eng->world();
                    ECS::Entity c = findEntityByUid(w, child_uid);
                    ECS::Entity p = old_p_uid ? findEntityByUid(w, old_p_uid) : ECS::nullEntity();
                    if (!c.valid()) return;
                    const Math::Mat4 wm = computeEntityWorldMatrix(w, c);
                    w.setParent(c, p);
                    Math::Vec3 pos, scl; Math::Quat rot;
                    decomposeTRS(wm, pos, rot, scl);
                    setEntityWorldTRS(w, c, pos, rot, scl);
                    syncVisibilityRecursive(w, c);
                },
                [eng, child_uid, new_p_uid]() {
                    ECS::World &w = eng->world();
                    ECS::Entity c = findEntityByUid(w, child_uid);
                    ECS::Entity p = new_p_uid ? findEntityByUid(w, new_p_uid) : ECS::nullEntity();
                    if (!c.valid()) return;
                    const Math::Mat4 wm = computeEntityWorldMatrix(w, c);
                    w.setParent(c, p);
                    Math::Vec3 pos, scl; Math::Quat rot;
                    decomposeTRS(wm, pos, rot, scl);
                    setEntityWorldTRS(w, c, pos, rot, scl);
                    syncVisibilityRecursive(w, c);
                });
        }

        void SceneTreeDock::reveal(ECS::Entity entity)
        {
            auto &world = engine_->world();
            selection_->selectEntity(world, entity);
            filter_text_.clear();
            reveal_path_.clear();
            for (auto e = entity; e.valid() && reveal_path_.size() < world.entityCount(); e = world.parentOf(e))
                reveal_path_.push_back(uidOf(world, e));
        }

        void SceneTreeDock::draw()
        {
            // Components can be added or restored while the Scene dock is collapsed.
            if (engine_ && uids_) ensureWorldEditorMeta(engine_->world(), *uids_);
            if (!ImGui::Begin("Scene"))
            {
                ImGui::End();
                return;
            }
            if (!engine_ || !uids_ || !selection_)
            {
                ImGui::End();
                return;
            }

            ECS::World &world = engine_->world();

            if (Theme::iconToolbarButton("##add_node_btn", EditorIcon::Plus, false,
                                         "Add a new 3D / 2D / VFX / Audio node (Cmd+A)", 24.0f))
            {
                openAddNodePopup(selection_->primaryEntity(world));
            }
            ImGui::SameLine();
            char fbuf[128] = {};
            std::snprintf(fbuf, sizeof(fbuf), "%s", filter_text_.c_str());
            ImGui::SetNextItemWidth(std::max(60.0f, ImGui::GetContentRegionAvail().x - 62.0f));
            if (ImGui::InputTextWithHint("##scene_filter", "Filter nodes...", fbuf, sizeof(fbuf)))
                filter_text_ = fbuf;
            ImGui::SameLine();
            if (ImGui::Button("Dup", ImVec2(32.0f, 24.0f)))
                duplicateSelection();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Duplicate Selected Subtree (Cmd+D)");
            ImGui::SameLine();
            if (Theme::iconToolbarButton("##del_node_btn", EditorIcon::Trash, false, "Delete Selected (Del)", 24.0f))
                deleteSelection();

            ImGui::Separator();
            ImGui::BeginChild("##scene_tree_scroll", ImVec2(0, 0), false);

            ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(34, 40, 50, 140));
            ImGui::Button("Scene Root (drop node here to unparent)", ImVec2(-1.0f, 20.0f));
            ImGui::PopStyleColor();
            if (ImGui::BeginDragDropTarget())
            {
                if (const ImGuiPayload *pl = ImGui::AcceptDragDropPayload("GENESIS_NODE_UID"))
                {
                    const uint64_t uid = *(const uint64_t *)pl->Data;
                    ECS::Entity dragged = findEntityByUid(world, uid);
                    if (dragged.valid()) reparentWithUndo(dragged, ECS::nullEntity());
                }
                ImGui::EndDragDropTarget();
            }

            if (engine_->input().keyPressed(SDL_SCANCODE_F2) && !selection_->empty())
            {
                ECS::Entity pe = selection_->primaryEntity(world);
                if (pe.valid())
                {
                    renaming_uid_ = uidOf(world, pe);
                    const std::string nm = world.entityName(pe);
                    std::snprintf(rename_buf_, sizeof(rename_buf_), "%s", nm.c_str());
                }
            }

            for (ECS::Entity e : world.entities())
            {
                if (!isAuthoredNode(world, e)) continue;
                if (world.parentOf(e).valid()) continue;
                drawEntityRow(e);
            }

            reveal_path_.clear();
            if (ImGui::IsWindowHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsAnyItemHovered())
                selection_->clear();

            ImGui::EndChild();
            drawAddNodeModal();
            ImGui::End();
        }

        void SceneTreeDock::drawEntityRow(ECS::Entity entity)
        {
            ECS::World &world = engine_->world();
            if (!world.isAlive(entity) || !isAuthoredNode(world, entity)) return;

            auto *meta = metaOf(world, entity);
            if (!meta) return;
            const std::string name = world.entityName(entity);

            std::vector<ECS::Entity> kids;
            for (ECS::Entity ch : world.childrenOf(entity))
            {
                if (isAuthoredNode(world, ch)) kids.push_back(ch);
            }

            if (!filter_text_.empty() && !icontainsStr(name, filter_text_))
            {
                for (ECS::Entity ch : kids) drawEntityRow(ch);
                return;
            }

            ImGui::PushID((int)meta->uid);
            const bool selected = selection_->containsUid(meta->uid);

            ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow |
                                       ImGuiTreeNodeFlags_SpanAvailWidth |
                                       ImGuiTreeNodeFlags_DefaultOpen |
                                       ImGuiTreeNodeFlags_AllowItemOverlap;
            if (kids.empty()) flags |= ImGuiTreeNodeFlags_Leaf;
            if (selected) flags |= ImGuiTreeNodeFlags_Selected;

            const ImVec2 row_pos = ImGui::GetCursorScreenPos();
            const float avail_w = ImGui::GetContentRegionAvail().x;
            if (!reveal_path_.empty() && std::find(reveal_path_.begin() + 1, reveal_path_.end(), meta->uid) != reveal_path_.end())
                ImGui::SetNextItemOpen(true);
            const bool open = ImGui::TreeNodeEx("##node", flags, "");
            if (!reveal_path_.empty() && reveal_path_.front() == meta->uid)
                ImGui::SetScrollHereY(0.5f);

            if (ImGui::IsItemClicked(ImGuiMouseButton_Left) &&
                ImGui::GetMousePos().x < row_pos.x + avail_w - 46.0f)
            {
                const ImGuiIO &io = ImGui::GetIO();
                selection_->selectEntity(world, entity, io.KeyShift || io.KeySuper || io.KeyCtrl);
            }
            if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) &&
                ImGui::GetMousePos().x < row_pos.x + avail_w - 46.0f)
            {
                if (onFocusRequested) onFocusRequested();
            }

            if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID))
            {
                const uint64_t uid = meta->uid;
                ImGui::SetDragDropPayload("GENESIS_NODE_UID", &uid, sizeof(uint64_t));
                ImGui::Text("Reparent '%s'", name.c_str());
                ImGui::EndDragDropSource();
            }
            if (ImGui::BeginDragDropTarget())
            {
                if (const ImGuiPayload *pl = ImGui::AcceptDragDropPayload("GENESIS_NODE_UID"))
                {
                    const uint64_t dragged_uid = *(const uint64_t *)pl->Data;
                    ECS::Entity dragged = findEntityByUid(world, dragged_uid);
                    if (dragged.valid() && dragged != entity)
                        reparentWithUndo(dragged, entity);
                }
                ImGui::EndDragDropTarget();
            }

            if (ImGui::BeginPopupContextItem("##node_ctx"))
            {
                selection_->selectEntity(world, entity, false);
                if (ImGui::MenuItem("Add Child Node..."))
                    openAddNodePopup(entity);
                if (ImGui::MenuItem("Duplicate Subtree", "Cmd+D"))
                    duplicateSelection();
                if (ImGui::MenuItem("Focus in Viewport", "F"))
                {
                    if (onFocusRequested) onFocusRequested();
                }
                if (ImGui::MenuItem("Rename", "F2"))
                {
                    renaming_uid_ = meta->uid;
                    std::snprintf(rename_buf_, sizeof(rename_buf_), "%s", name.c_str());
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Save as Prefab..."))
                {
                    if (onSaveAsPrefab) onSaveAsPrefab(entity);
                }
                if (world.hasComponent<ECS::ParticleEmitterComponent>(entity) ||
                    world.hasComponent<ECS::TrailRendererComponent>(entity))
                {
                    if (ImGui::MenuItem("Save as VFX Asset (.vfx.json)..."))
                        if (onSaveAsVfx) onSaveAsVfx(entity);
                }
                if (world.hasComponent<ECS::PrefabInstanceComponent>(entity))
                {
                    if (ImGui::MenuItem("Apply to Prefab") && onApplyPrefab) onApplyPrefab(entity);
                    if (ImGui::MenuItem("Revert from Prefab") && onRevertPrefab) onRevertPrefab(entity);
                    if (ImGui::MenuItem("Unpack Prefab") && onUnpackPrefab) onUnpackPrefab(entity);
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Delete Node", "Del"))
                {
                    ImGui::EndPopup();
                    if (open) ImGui::TreePop();
                    ImGui::PopID();
                    deleteSelection();
                    return;
                }
                ImGui::EndPopup();
            }

            ImDrawList *dl = ImGui::GetWindowDrawList();
            const float icon_cx = row_pos.x + 26.0f;
            const float icon_cy = row_pos.y + 9.5f;
            const bool visible_in_tree = isVisibleInTree(world, entity);
            Theme::drawIcon(dl, Theme::iconForNodeKind(meta->kind),
                            ImVec2(icon_cx, icon_cy), 14.0f,
                            visible_in_tree ? Theme::colorForNodeKind(meta->kind) : Theme::kTextDisabled);

            if (renaming_uid_ == meta->uid)
            {
                ImGui::SameLine(0.0f, 22.0f);
                ImGui::SetNextItemWidth(std::max(60.0f, avail_w - 86.0f));
                if (ImGui::InputText("##rename_inp", rename_buf_, sizeof(rename_buf_),
                                     ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll))
                {
                    editProperty(*engine_, *undo_redo_, entity, "node.name", rename_buf_[0] ? rename_buf_ : "Node");
                    renaming_uid_ = 0;
                }
                if (!ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                    renaming_uid_ = 0;
            }
            else
            {
                const bool is_prefab = world.hasComponent<ECS::PrefabInstanceComponent>(entity);
                const std::string display = is_prefab ? (name + "  [Prefab]") : name;
                const ImU32 text_col = !visible_in_tree ? Theme::kTextDisabled
                                                        : (is_prefab ? IM_COL32(118, 214, 255, 255) : Theme::kText);
                dl->AddText(ImVec2(icon_cx + 11.0f, row_pos.y + 2.0f), text_col, display.c_str());
            }

            // Right-aligned [Eye visible] & [Lock] vector buttons
            ImGui::SameLine(avail_w - 38.0f);
            if (ImGui::InvisibleButton("##vis_btn", ImVec2(18.0f, 18.0f)))
            {
                editProperty(*engine_, *undo_redo_, entity, "node.visible", !meta->visible);
            }
            {
                const ImVec2 b0 = ImGui::GetItemRectMin();
                Theme::drawIcon(dl, meta->visible ? EditorIcon::EyeOpen : EditorIcon::EyeClosed,
                                ImVec2(b0.x + 9.0f, b0.y + 9.0f), 13.0f,
                                visible_in_tree ? Theme::kTextDim : Theme::kTextDisabled);
                if (meta->visible && !visible_in_tree && ImGui::IsItemHovered())
                    ImGui::SetTooltip("Hidden by an ancestor");
            }

            ImGui::SameLine(0.0f, 2.0f);
            if (ImGui::InvisibleButton("##lock_btn", ImVec2(18.0f, 18.0f)))
                editProperty(*engine_, *undo_redo_, entity, "node.locked", !meta->locked);
            {
                const ImVec2 b0 = ImGui::GetItemRectMin();
                Theme::drawIcon(dl, meta->locked ? EditorIcon::LockClosed : EditorIcon::LockOpen,
                                ImVec2(b0.x + 9.0f, b0.y + 9.0f), 13.0f,
                                meta->locked ? Theme::kWarning : IM_COL32(130, 140, 155, 105));
            }

            if (open)
            {
                for (ECS::Entity ch : kids)
                    drawEntityRow(ch);
                ImGui::TreePop();
            }
            ImGui::PopID();
        }

        void SceneTreeDock::drawAddNodeModal()
        {
            if (open_add_modal_)
            {
                ImGui::OpenPopup("Create New Node");
                open_add_modal_ = false;
            }

            ImGui::SetNextWindowSize(ImVec2(480.0f, 520.0f), ImGuiCond_Appearing);
            if (!ImGui::BeginPopupModal("Create New Node", nullptr, ImGuiWindowFlags_NoCollapse))
                return;

            char sbuf[128] = {};
            std::snprintf(sbuf, sizeof(sbuf), "%s", modal_search_.c_str());
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::InputTextWithHint("##create_node_search", "Search 3D / 2D / VFX / Physics / Audio nodes...", sbuf, sizeof(sbuf)))
                modal_search_ = sbuf;

            ImGui::Separator();
            ImGui::BeginChild("##create_node_list", ImVec2(0.0f, -38.0f), true);

            struct CreateChoice
            {
                const char *category;
                const char *title;
                const char *desc;
                EditorNodeKind kind;
                const char *preset;
            };
            static const CreateChoice kChoices[] = {
                {"3D Spatial & Primitives", "Node3D", "Empty 3D grouping pivot", EditorNodeKind::Node3D, ""},
                {"3D Spatial & Primitives", "GaussianSplat3D", "Render a PLY, SPLAT or SPZ point cloud", EditorNodeKind::Node3D, "gaussian_splat"},
                {"3D Spatial & Primitives", "Terrain3D", "Stream hills, vegetation and Jolt collision", EditorNodeKind::Node3D, "terrain3d"},
                {"3D Spatial & Primitives", "Box Mesh", "Unit cube mesh with unique PBR material", EditorNodeKind::MeshInstance3D, "box"},
                {"3D Spatial & Primitives", "Sphere Mesh", "UV sphere mesh with unique PBR material", EditorNodeKind::MeshInstance3D, "sphere"},
                {"3D Spatial & Primitives", "Cylinder Mesh", "Procedural cylinder mesh with unique PBR material", EditorNodeKind::MeshInstance3D, "cylinder"},
                {"3D Spatial & Primitives", "Capsule Mesh", "Procedural capsule mesh with unique PBR material", EditorNodeKind::MeshInstance3D, "capsule"},
                {"3D Spatial & Primitives", "Plane Mesh", "Ground plane mesh with unique PBR material", EditorNodeKind::MeshInstance3D, "plane"},
                {"3D Spatial & Primitives", "Torus Mesh", "Procedural torus ring with unique PBR material", EditorNodeKind::MeshInstance3D, "torus"},
                {"3D Lighting & Camera", "DirectionalLight3D", "Sun / directional shadow-casting light", EditorNodeKind::DirectionalLight3D, ""},
                {"3D Lighting & Camera", "OmniLight3D", "Omnidirectional point light with range falloff", EditorNodeKind::OmniLight3D, ""},
                {"3D Lighting & Camera", "SpotLight3D", "Cone spotlight with inner/outer angles", EditorNodeKind::SpotLight3D, ""},
                {"3D Lighting & Camera", "Camera3D", "Perspective scene / game camera", EditorNodeKind::Camera3D, ""},
                {"3D Lighting & Camera", "WorldEnvironment", "HDR equirectangular skybox + IBL lighting", EditorNodeKind::WorldEnvironment, ""},
                {"3D Particles & VFX", "Particle Fire", "Additive rising flame emitter", EditorNodeKind::ParticleEmitter3D, "fire"},
                {"3D Particles & VFX", "Particle Fountain", "Gravity-driven glowing spark fountain", EditorNodeKind::ParticleEmitter3D, "fountain"},
                {"3D Particles & VFX", "Particle Sparks", "High-speed burst sparks", EditorNodeKind::ParticleEmitter3D, "sparks"},
                {"3D Particles & VFX", "Particle Magic", "Swirling arcane ring particles", EditorNodeKind::ParticleEmitter3D, "magic"},
                {"3D Particles & VFX", "Particle Smoke", "Alpha-blended soft rising smoke plume", EditorNodeKind::ParticleEmitter3D, "smoke"},
                {"3D Particles & VFX", "Particle Snow", "Wide gentle falling snow volume", EditorNodeKind::ParticleEmitter3D, "snow"},
                {"3D Particles & VFX", "Particle Explosion", "Stretched radial spark blast with velocity curve", EditorNodeKind::ParticleEmitter3D, "explosion"},
                {"3D Particles & VFX", "Particle Trail", "Swirling star particles with per-particle ribbon trails", EditorNodeKind::ParticleEmitter3D, "trail"},
                {"3D Particles & VFX", "Particle SkillNova", "Horizontal expanding ground shockwave ring", EditorNodeKind::ParticleEmitter3D, "skill_nova"},
                {"3D Particles & VFX", "Particle HitImpact", "One-shot high-speed directional impact sparks", EditorNodeKind::ParticleEmitter3D, "hit_impact"},
                {"3D Particles & VFX", "TrailRenderer3D", "3D ribbon trail for weapons, spells and projectiles", EditorNodeKind::TrailRenderer3D, "energy"},
                {"3D Physics, Text & Audio", "StaticBody3D", "Static physics collider", EditorNodeKind::RigidBody3D, "static"},
                {"3D Physics, Text & Audio", "RigidBody3D", "Dynamic simulated rigid body box", EditorNodeKind::RigidBody3D, "dynamic"},
                {"3D Physics, Text & Audio", "Label3D", "3D billboard SDF text label in world space", EditorNodeKind::Label3D, ""},
                {"3D Physics, Text & Audio", "AudioStreamPlayer3D", "3D spatialized sound emitter", EditorNodeKind::AudioStreamPlayer3D, ""},
                {"3D Physics, Text & Audio", "AudioListener3D", "3D spatial audio listener", EditorNodeKind::AudioListener3D, ""},
                {"2D Canvas & HUD", "Node2D", "2D transform group in CanvasItem space", EditorNodeKind::Node2D, ""},
                {"2D Canvas & HUD", "TileMap", "Paint world tiles and solid terrain", EditorNodeKind::TileMap, ""},
                {"2D Canvas & HUD", "Camera2D", "World camera, follow and bounds", EditorNodeKind::Camera2D, ""},
                {"2D Canvas & HUD", "Physics2D", "Moving or static box, trigger and sprite", EditorNodeKind::Physics2D, ""},
                {"2D Canvas & HUD", "UIPanel", "Responsive anchored UI panel container", EditorNodeKind::UILayout, "panel"},
                {"2D Canvas & HUD", "UIVBox", "Vertical flex layout container", EditorNodeKind::UILayout, "vbox"},
                {"2D Canvas & HUD", "UIHBox", "Horizontal flex layout container", EditorNodeKind::UILayout, "hbox"},
                {"2D Canvas & HUD", "UIGrid", "Multi-column grid layout container", EditorNodeKind::UILayout, "grid"},
                {"2D Canvas & HUD", "UIScrollView", "Scrollable clipped vertical container", EditorNodeKind::UILayout, "scroll"},
                {"2D Canvas & HUD", "UILabel", "Responsive SDF UI text label", EditorNodeKind::UIWidget, "label"},
                {"2D Canvas & HUD", "UIButton", "Interactive clickable UI button", EditorNodeKind::UIWidget, "button"},
                {"2D Canvas & HUD", "UIToggle", "Interactive boolean toggle switch", EditorNodeKind::UIWidget, "toggle"},
                {"2D Canvas & HUD", "UISlider", "Interactive numeric range slider", EditorNodeKind::UIWidget, "slider"},
                {"2D Canvas & HUD", "UITextInput", "Editable single-line UTF-8 text box", EditorNodeKind::UIWidget, "input"},
                {"2D Canvas & HUD", "UIProgressBar", "Fillable progress meter widget", EditorNodeKind::UIWidget, "progress"},
                {"2D Canvas & HUD", "UIImage", "Textured UI image widget", EditorNodeKind::UIWidget, "image"},
                {"2D Canvas & HUD", "Sprite2D", "2D textured quad (exports to screen-space runtime sprite)", EditorNodeKind::Sprite2D, ""},
                {"2D Canvas & HUD", "Label2D", "2D HUD screen text (exports cleanly to .gpkg)", EditorNodeKind::Label2D, ""},
                {"2D Canvas & HUD", "ColorRect2D", "2D tinted UI panel / backdrop", EditorNodeKind::ColorRect2D, ""},
                {"2D Canvas & HUD", "AudioStreamPlayer2D", "2D stereo panned sound emitter", EditorNodeKind::AudioStreamPlayer2D, ""},
            };

            std::string cur_cat;
            for (const auto &ch : kChoices)
            {
                if (!modal_search_.empty() &&
                    !icontainsStr(ch.title, modal_search_) &&
                    !icontainsStr(ch.category, modal_search_) &&
                    !icontainsStr(ch.desc, modal_search_))
                {
                    continue;
                }
                if (cur_cat != ch.category)
                {
                    cur_cat = ch.category;
                    ImGui::Spacing();
                    ImGui::TextColored(Theme::vec4(Theme::kAccentBright), "%s", ch.category);
                    ImGui::Separator();
                }

                ImGui::PushID(ch.title);
                if (ImGui::Selectable(ch.title, false, ImGuiSelectableFlags_DontClosePopups))
                {
                    ECS::Entity p = add_parent_uid_ ? findEntityByUid(engine_->world(), add_parent_uid_) : ECS::nullEntity();
                    createNodeInteractive(ch.kind, ch.title, ch.preset, p);
                    ImGui::CloseCurrentPopup();
                }
                ImGui::TextDisabled("    %s", ch.desc);
                ImGui::PopID();
            }

            ImGui::EndChild();
            if (ImGui::Button("Cancel", ImVec2(110.0f, 0.0f)))
                ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }

    } // namespace Editor
} // namespace Genesis
