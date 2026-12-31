/*
 * Genesis Render Editor - Godot 4 Style Standalone IDE Application
 */
#include "editor/ui/editor_app.hpp"
#include "editor/bridge/editor_socket.hpp"
#include "editor/bridge/rhi_report.hpp"
#include "editor/core/editor_commands.hpp"
#include "editor/core/component_registry.hpp"
#include "editor/core/scene_templates.hpp"
#include "editor/ui/editor_theme.hpp"
#include "assets/asset_pipeline.hpp"
#include "assets/memory_budget.hpp"
#include "assets/resource_closure.hpp"
#include "game/game_storage.hpp"
#include "game/world_2d.hpp"
#include "game/ui_layout.hpp"
#include "scene/prefab.hpp"
#include "animation/animation_io.hpp"
#include "animation/animation_system.hpp"
#include "animation/skeleton.hpp"
#include "navigation/navigation_system.hpp"
#include "navigation/behavior_tree_system.hpp"
#include "audio/audio_components.hpp"
#include "audio/audio_server.hpp"
#include "audio/audio_system.hpp"
#include "particles/vfx_asset.hpp"
#include "game/game_ui.hpp"
#include "game/project_manifest.hpp"
#include "particles/particle_system.hpp"
#include "resource/resource_types.hpp"
#include "vision/vision_system.hpp"

#include <SDL2/SDL.h>

#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <numeric>
#include <vector>

namespace Genesis
{
    namespace Editor
    {
        namespace fs = std::filesystem;

        namespace
        {
            std::string locateAssetRoot(const std::string &hint)
            {
                if (!hint.empty() && fs::exists(hint))
                    return fs::weakly_canonical(hint).string();
                const char *candidates[] = {
                    "assets",
                    "../assets",
                    "../../assets",
                };
                for (const char *c : candidates)
                {
                    if (fs::exists(c) && fs::is_directory(c))
                        return fs::weakly_canonical(c).string();
                }
                return "assets";
            }

            std::string trimWhitespace(const std::string &in)
            {
                size_t a = 0;
                while (a < in.size() && std::isspace((unsigned char)in[a])) ++a;
                size_t b = in.size();
                while (b > a && std::isspace((unsigned char)in[b - 1])) --b;
                return in.substr(a, b - a);
            }

            bool detectProjectRootForScene(const std::string &scene_path,
                                           std::string &out_root,
                                           std::string &out_storage_ns)
            {
                std::error_code ec;
                fs::path p = fs::weakly_canonical(fs::path(scene_path), ec);
                if (ec) p = fs::path(scene_path);
                fs::path dir = p.has_parent_path() ? p.parent_path() : fs::current_path();
                for (int depth = 0; depth < 3 && !dir.empty(); ++depth)
                {
                    const fs::path manifest_path = dir / "genesis.project.json";
                    if (fs::exists(manifest_path, ec) && fs::is_regular_file(manifest_path, ec))
                    {
                        Game::ProjectManifest manifest;
                        if (Game::ProjectManifest::loadFromFile(manifest_path.string(), manifest))
                        {
                            out_root = manifest.resolvedAssetRoot();
                            out_storage_ns = !manifest.storage_namespace.empty() ? manifest.storage_namespace : manifest.name;
                            return true;
                        }
                        out_root = dir.string();
                        out_storage_ns = dir.filename().string();
                        return true;
                    }
                    if (!dir.has_parent_path() || dir.parent_path() == dir) break;
                    dir = dir.parent_path();
                }
                // Fallback: <project>/scenes/<name>.scene.json with sibling scripts/ folder
                fs::path scene_dir = p.has_parent_path() ? p.parent_path() : fs::path();
                if (scene_dir.filename() == "scenes" && scene_dir.has_parent_path())
                {
                    const fs::path parent = scene_dir.parent_path();
                    if (fs::is_directory(parent / "scripts", ec))
                    {
                        out_root = parent.string();
                        out_storage_ns = parent.filename().string();
                        return true;
                    }
                }
                return false;
            }
        } // namespace

        void GamePreviewPlayback::sync(Engine &engine, bool game_scene, WorkspaceTab workspace) const
        {
            if (workspace != WorkspaceTab::GamePreview && engine.multiplayer().active())
                engine.multiplayer().close();
            if (workspace != WorkspaceTab::GamePreview && engine.vision().cameraAllowed())
                engine.vision().stop(engine.world());
            engine.setSimulationSuspended(workspace != WorkspaceTab::GamePreview &&
                                          (game_scene || Game::hasWorld2D(engine.world()) || Game::hasUICanvas(engine.world())));
            // The timeline controls automatic stepping only. Scrubbing is
            // explicit, and neither switch owns the game's particle flags.
            if (engine.hasParticles())
            {
                if (!vfx_playing)
                    engine.particles().update_mode = ECS::System::UpdateMode::Manual;
                else
                    engine.particles().update_mode = ECS::System::UpdateMode::Simulation;
            }
        }

        void GamePreviewPlayback::onGameReplaced(Engine &engine) const
        {
            engine.vision().stop(engine.world());
            engine.multiplayer().close();
            // A deferred load or a script's physics pause belongs to the old
            // game. Leave the new scene's authored physics settings intact.
            engine.cancelPendingSceneLoad();
            engine.physics().setPaused(false);
            engine.physics().resetAccumulator();
        }

        bool EditorApp::initializeEngine(const EditorLaunchOptions &options)
        {
            asset_root_ = locateAssetRoot(options.asset_root);
            const std::string builtin_assets = locateAssetRoot("");

            EngineConfig cfg;
            cfg.app_name = "Genesis Editor — Godot 4 Style 3D / 2D / VFX Studio";
            cfg.backend = options.backend;
            cfg.width = options.width;
            cfg.height = options.height;
            cfg.headless = options.headless;
            cfg.enable_validation = options.validation;
            cfg.vsync = !options.headless && !options.benchmark_frames;
            if (options.benchmark_frames) cfg.fixed_delta_time = 1.0f / 60.0f;
            benchmark_legacy_main_ = options.benchmark_legacy_main;
            cfg.enable_ui = !options.run_selftest && options.make_particles_gpkg.empty();
            cfg.asset_dir = asset_root_;
            cfg.quit_on_escape = false;      // Esc cancels Gizmo drags rather than quitting!
            cfg.ui_enable_docking = true;    // Enable native ImGui DockSpace!
            cfg.ui_font_size = 15.0f;
            cfg.ui_font_dpi_scale = true;

            auto findFont = [&](const char *rel) -> std::string {
                const std::string p1 = ResourceIO::joinPath(asset_root_, rel);
                if (ResourceIO::fileExists(p1)) return p1;
                const std::string p2 = ResourceIO::joinPath(builtin_assets, rel);
                if (ResourceIO::fileExists(p2)) return p2;
                return {};
            };
            const std::string roboto = findFont("fonts/Roboto-Regular.ttf");
            const std::string dejavu = findFont("fonts/DejaVuSans.ttf");
            if (!roboto.empty())
            {
                cfg.sdf_font_path = roboto;
                cfg.ui_font_path = roboto;
            }
            else if (!dejavu.empty())
            {
                cfg.sdf_font_path = dejavu;
                cfg.ui_font_path = dejavu;
            }

            if (!engine_.initialize(cfg))
                return false;
            if (options.benchmark_frames && !engine_.config().enable_ui)
            {
                std::fprintf(stderr, "[Benchmark] Editor UI did not initialize.\n");
                engine_.shutdown();
                return false;
            }

            if (engine_.hasAssets())
                engine_.assets().mountRoot(asset_root_);
            if (engine_.hasStorage())
            {
                const std::string manifest_file = ResourceIO::joinPath(asset_root_, "genesis.project.json");
                Game::ProjectManifest manifest;
                if (ResourceIO::fileExists(manifest_file) && Game::ProjectManifest::loadFromFile(manifest_file, manifest))
                {
                    const std::string ns = !manifest.storage_namespace.empty() ? manifest.storage_namespace : manifest.name;
                    engine_.storage().configure(asset_root_, ns);
                    engine_.storage().load();
                }
            }

            // The editor viewport owns a separate camera and command stream.
            engine_.render().settings().shadows_enabled = true;
            engine_.render().setSuppressPresentOverlays(cfg.enable_ui);

            asset_bridge_.bind(&engine_);
            viewport_3d_.initialize(&engine_, &selection_, &undo_redo_);
            viewport_2d_.initialize(&engine_, &selection_, &undo_redo_);
            scene_tree_.initialize(&engine_, &uids_, &selection_, &undo_redo_);
            scene_tree_.setAssetRoot(asset_root_);
            inspector_.initialize(&engine_, &asset_bridge_, &selection_, &undo_redo_);
            inspector_.setAssetRoot(asset_root_);
            fs_dock_.initialize(&engine_, &asset_bridge_);
            bottom_panels_.initialize(&engine_, &selection_, &undo_redo_);
            bottom_panels_.setAssetRoot(asset_root_);

            // Wire inter-panel callbacks
            auto logInfo = [this](const std::string &m) { bottom_panels_.addLog(LogSeverity::Info, m); };
            scene_tree_.onLog = logInfo;
            inspector_.onLog = logInfo;
            fs_dock_.onLog = logInfo;
            scene_tree_.onSaveAsPrefab = [this](ECS::Entity e) { saveEntityAsPrefab(e); };
            scene_tree_.onApplyPrefab = [this](ECS::Entity e) { applyPrefabInstance(e); };
            scene_tree_.onRevertPrefab = [this](ECS::Entity e) { revertPrefabInstance(e); };
            scene_tree_.onUnpackPrefab = [this](ECS::Entity e) { unpackPrefabInstance(e); };
            scene_tree_.onSaveAsVfx = [this](ECS::Entity e) { saveEntityAsVfx(e); };
            inspector_.onApplyPrefab = [this](ECS::Entity e) { applyPrefabInstance(e); };
            inspector_.onRevertPrefab = [this](ECS::Entity e) { revertPrefabInstance(e); };
            inspector_.onUnpackPrefab = [this](ECS::Entity e) { unpackPrefabInstance(e); };
            inspector_.onSaveAsVfx = [this](ECS::Entity e) { saveEntityAsVfx(e); };
            inspector_.onSaveAnimGraph = [this](ECS::Entity e) { saveEntityAnimGraph(e); };
            inspector_.onFocusMaterialGraph = []() { ImGui::SetWindowFocus("Material Graph"); };
            inspector_.onFocusAnimationEditor = []() { ImGui::SetWindowFocus("Animation Editor"); };
            inspector_.onSaveBehaviorTree = [this](ECS::Entity e) { saveEntityBehaviorTree(e); };
            inspector_.onFocusNavBtEditor = []() { ImGui::SetWindowFocus("AI & Nav Editor"); };
            inspector_.onFocusAudioMixer = [this](const std::string &bus) {
                bottom_panels_.audioMixer().inspectBus(bus);
                ImGui::SetWindowFocus("Audio Mixer");
            };
            bottom_panels_.audioMixer().onRevealNode = [this](ECS::Entity e) {
                scene_tree_.reveal(e);
                ImGui::SetWindowFocus("Scene");
            };
            bottom_panels_.onSpawnVfxTemplate = [this](int tid) { spawnVfxTemplateInteractive(tid); };
            bottom_panels_.onSaveAsVfx = [this](ECS::Entity e) { saveEntityAsVfx(e); };
            bottom_panels_.onSaveAnimGraph = [this](ECS::Entity e) { saveEntityAnimGraph(e); };
            bottom_panels_.onSaveBehaviorTree = [this](ECS::Entity e) { saveEntityBehaviorTree(e); };
            scene_tree_.onFocusRequested = [this]() {
                if (workspace_ == WorkspaceTab::Space2D) viewport_2d_.focusSelection();
                else viewport_3d_.focusSelection();
            };

            fs_dock_.onOpenSceneRequested = [this](const std::string &p) { openSceneFrom(p); };
            fs_dock_.onImportGpkgRequested = [this](const std::string &p) { importGpkgForEditing(p); };
            fs_dock_.onInstantiatePrefabRequested = [this](const std::string &p) {
                instantiatePrefabFromPath(p, selection_.primaryEntity(engine_.world()));
            };
            fs_dock_.onInstantiateVfxRequested = [this](const std::string &p) {
                instantiateVfxFromPath(p, selection_.primaryEntity(engine_.world()));
            };
            fs_dock_.onApplyAnimGraphRequested = [this](const std::string &p) {
                applyAnimGraphFromPath(p, selection_.primaryEntity(engine_.world()));
            };
            fs_dock_.onApplyBehaviorTreeRequested = [this](const std::string &p) {
                applyBehaviorTreeFromPath(p, selection_.primaryEntity(engine_.world()));
            };
            fs_dock_.onLoadBusLayoutRequested = [this](const std::string &p) {
                if (!engine_.hasAudio()) return;
                std::string err;
                if (engine_.audio().loadBusLayoutFile(p, &err))
                {
                    bottom_panels_.audioMixer().inspectBus("Master");
                    ImGui::SetWindowFocus("Audio Mixer");
                    bottom_panels_.addLog(LogSeverity::Success, "Loaded Audio Bus Layout: " + p);
                }
                else
                {
                    bottom_panels_.addLog(LogSeverity::Error, "Load Audio Bus Layout failed: " + err);
                }
            };
            fs_dock_.onInstantiateSplatRequested = [this](const std::string &path) {
                if (scene_tree_.createGaussianSplat(path, Math::Vec3(0.f)).valid())
                    viewport_3d_.focusSelection();
            };
            fs_dock_.onInstantiateModelRequested = [this](const std::string &vpath) {
                ECS::Entity e = scene_tree_.createNodeInteractive(EditorNodeKind::MeshInstance3D, "ModelInstance");
                if (e.valid()) setEntityModelMesh(engine_, e, vpath, false);
            };

            viewport_3d_.onAssetDropped = [this](const std::string &vpath, const Math::Vec3 &drop_pos) {
                if (vpath.size() >= 11 && vpath.substr(vpath.size() - 11) == ".scene.json")
                {
                    openSceneFrom(asset_bridge_.toPhysical(vpath));
                    return;
                }
                if (vpath.size() >= 12 && vpath.substr(vpath.size() - 12) == ".prefab.json")
                {
                    instantiatePrefabFromPath(asset_bridge_.toPhysical(vpath));
                    return;
                }
                if (vpath.size() >= 9 && vpath.substr(vpath.size() - 9) == ".vfx.json")
                {
                    instantiateVfxFromPath(asset_bridge_.toPhysical(vpath), ECS::nullEntity(), &drop_pos);
                    return;
                }
                if (vpath.size() >= 15 && vpath.substr(vpath.size() - 15) == ".animgraph.json")
                {
                    applyAnimGraphFromPath(asset_bridge_.toPhysical(vpath), selection_.primaryEntity(engine_.world()));
                    return;
                }
                if (vpath.size() >= 8 && vpath.substr(vpath.size() - 8) == ".bt.json")
                {
                    applyBehaviorTreeFromPath(asset_bridge_.toPhysical(vpath), selection_.primaryEntity(engine_.world()));
                    return;
                }
                if (Assets::defaultImportTypeForPath(vpath) == Assets::ImportResourceType::GaussianSplat)
                {
                    scene_tree_.createGaussianSplat(asset_bridge_.toPhysical(vpath), drop_pos);
                    return;
                }
                ECS::Entity e = scene_tree_.createNodeInteractive(EditorNodeKind::MeshInstance3D, "DroppedModel");
                if (e.valid())
                {
                    if (setEntityModelMesh(engine_, e, vpath, false))
                    {
                        if (auto *tc = engine_.world().getComponent<ECS::TransformComponent>(e))
                            tc->setPosition(drop_pos);
                    }
                }
            };

            bottom_panels_.onApplyAiScene = [this](const std::string &json_text) {
                std::string loaded_name;
                EditorCameraPersistState cam_st;
                std::string err;
                if (SceneIoBridge::loadSceneFromText(engine_, json_text, asset_root_, uids_, &loaded_name, &cam_st, &err))
                {
                    current_scene_name_ = loaded_name.empty() ? "AI Generated Scene" : loaded_name;
                    current_scene_path_.clear();
                    bindStudioProject();
                    applyCameraPersistState(cam_st);
                    undo_redo_.clear();
                    undo_redo_.markExplicitDirty();
                    if (engine_.hasAssets()) engine_.assets().scan();
                }
                else
                {
                    bottom_panels_.addLog(LogSeverity::Error, "Failed to load AI scene: " + err);
                }
            };

            bottom_panels_.onSpawnAiModel = [this](const std::string &rel_path, const std::string &node_name, bool replace_selected) {
                if (engine_.hasAssets()) engine_.assets().scan();

                ECS::Entity target;
                if (replace_selected)
                    target = selection_.primaryEntity(engine_.world());
                if (!target.valid() || !engine_.world().isAlive(target))
                    target = scene_tree_.createNodeInteractive(EditorNodeKind::MeshInstance3D, node_name);
                if (!target.valid()) return;

                const std::string vpath = (rel_path.rfind("res://", 0) == 0) ? rel_path : ("res://" + rel_path);
                if (setEntityModelMesh(engine_, target, vpath, false))
                {
                    if (auto *mc = engine_.world().getComponent<ECS::MeshComponent>(target))
                    {
                        if (mc->model && mc->model->bounds.valid)
                        {
                            const Math::Vec3 ext = mc->model->bounds.maxPoint - mc->model->bounds.minPoint;
                            const float max_ext = std::max(ext.x, std::max(ext.y, ext.z));
                            if (max_ext > 1e-4f)
                            {
                                const float ns = 2.2f / max_ext;
                                if (auto *tc = engine_.world().getComponent<ECS::TransformComponent>(target))
                                {
                                    tc->scale = Math::Vec3(ns, ns, ns);
                                    const Math::Vec3 c = mc->model->bounds.center();
                                    tc->position = Math::Vec3(-c.x * ns, -mc->model->bounds.minPoint.y * ns, -c.z * ns);
                                    tc->local_dirty = true;
                                }
                            }
                        }
                    }
                    selection_.selectSingle(uidOf(engine_.world(), target));
                    bottom_panels_.addLog(LogSeverity::Success, "Placed AI 3D asset in scene: " + rel_path);
                }
                else
                {
                    bottom_panels_.addLog(LogSeverity::Error, "Failed to attach generated GLB: " + rel_path);
                }
            };

            if (cfg.enable_ui)
            {
                engine_.setUiDrawCallback([this](Engine &) { drawEditorUI(); });
            }

            return true;
        }

        void EditorApp::shutdown()
        {
            if (studio_.task && studio_.running.valid())
            {
                if (studio_.op == Studio::AgentTask::Op::Generate || studio_.op == Studio::AgentTask::Op::Verify)
                    studio_.task->cancel();
                studio_.running.wait();
            }
            regression_.shutdown(engine_);
            game_center_.shutdown(engine_);
            bottom_panels_.shutdown();
            viewport_2d_.shutdown();
            viewport_3d_.shutdown();
            asset_bridge_.unbind();
            if (engine_.isInitialized())
                engine_.shutdown();
        }

        void EditorApp::applyCameraPersistState(const EditorCameraPersistState &st)
        {
            pg_before_edit_.reset();
            pg_canvas_ = PipelineCanvas{};
            pg_output_node_ = 0;
            pg_selected_preview_ = -1;
            pg_error_.clear();
            viewport_3d_.camera().target = st.orbit_target;
            viewport_3d_.camera().distance = st.orbit_distance;
            viewport_3d_.camera().yaw_deg = st.orbit_yaw_deg;
            viewport_3d_.camera().pitch_deg = st.orbit_pitch_deg;
            viewport_3d_.camera().fov_deg = st.fov_deg;
            viewport_3d_.camera().orthographic = st.orthographic;
            viewport_3d_.camera().ortho_size = st.ortho_size;
            viewport_2d_.pan = st.canvas2d_pan;
            viewport_2d_.zoom = st.canvas2d_zoom;
            workspace_ = (WorkspaceTab)std::clamp(st.active_workspace, 0, 3);
        }

        EditorCameraPersistState EditorApp::captureCameraPersistState() const
        {
            EditorCameraPersistState st;
            st.orbit_target = viewport_3d_.camera().target;
            st.orbit_distance = viewport_3d_.camera().distance;
            st.orbit_yaw_deg = viewport_3d_.camera().yaw_deg;
            st.orbit_pitch_deg = viewport_3d_.camera().pitch_deg;
            st.fov_deg = viewport_3d_.camera().fov_deg;
            st.orthographic = viewport_3d_.camera().orthographic;
            st.ortho_size = viewport_3d_.camera().ortho_size;
            st.canvas2d_pan = viewport_2d_.pan;
            st.canvas2d_zoom = viewport_2d_.zoom;
            st.active_workspace = int(workspace_ >= WorkspaceTab::GameStudio ? WorkspaceTab::GamePreview : workspace_);
            return st;
        }

        bool EditorApp::saveCurrentSceneTo(const std::string &path)
        {
            std::string err;
            const EditorCameraPersistState st = captureCameraPersistState();
            if (!SceneIoBridge::saveSceneToFile(engine_, path, current_scene_name_, asset_root_, &st, &err))
            {
                bottom_panels_.addLog(LogSeverity::Error, "Save failed: " + err);
                return false;
            }
            if (current_scene_path_ != path)
            {
                current_scene_path_ = path;
                bindStudioProject(game_scene_); // Save As does not replace the running scene.
            }
            undo_redo_.markSaved();
            std::error_code ec;
            scene_write_time_ = fs::last_write_time(path, ec);
            bottom_panels_.addLog(LogSeverity::Success, "Saved Schema v2 scene -> " + path);
            return true;
        }

        void EditorApp::switchProjectRoot(const std::string &new_root, const std::string &storage_ns)
        {
            if (new_root.empty()) return;
            std::error_code ec;
            const std::string canonical = fs::exists(new_root, ec)
                                              ? fs::weakly_canonical(new_root, ec).string()
                                              : new_root;
            if (canonical != asset_root_)
            {
                asset_root_ = canonical;
                engine_.setAssetDir(asset_root_);
                if (engine_.hasAssets())
                    engine_.assets().mountRoot(asset_root_);
                scene_tree_.setAssetRoot(asset_root_);
                inspector_.setAssetRoot(asset_root_);
                bottom_panels_.setAssetRoot(asset_root_);
                bottom_panels_.addLog(LogSeverity::Info, "Switched project root -> " + asset_root_);
            }
            if (engine_.hasStorage() && !storage_ns.empty())
            {
                engine_.storage().configure(asset_root_, storage_ns);
                engine_.storage().load();
            }
        }

        void EditorApp::autoSelectWorkspaceForLoadedScene()
        {
            ECS::World &world = engine_.world();
            bool has_scripts = false;
            bool has_3d_visuals = false;
            bool has_2d_canvas = false;
            world.each<ECS::ScriptComponent>([&](ECS::Entity, ECS::ScriptComponent &) { has_scripts = true; });
            world.each<ECS::MeshComponent>([&](ECS::Entity, ECS::MeshComponent &) { has_3d_visuals = true; });
            world.each<ECS::ParticleEmitterComponent>([&](ECS::Entity, ECS::ParticleEmitterComponent &) { has_3d_visuals = true; });
            world.each<ECS::TrailRendererComponent>([&](ECS::Entity, ECS::TrailRendererComponent &) { has_3d_visuals = true; });
            world.each<EditorMetaComponent>([&](ECS::Entity, EditorMetaComponent &m) {
                if (!m.hidden_internal && isNodeKind2D(m.kind)) has_2d_canvas = true;
            });

            // The first frame may use the full window before docking resolves.
            const bool pure_2d = (Game::hasWorld2D(world) || Game::hasUICanvas(world)) && !has_3d_visuals;
            viewport_2d_.cameraFitFrames = pure_2d ? 2 : 0;
            if (pure_2d)
                workspace_ = WorkspaceTab::Space2D;
            else if (has_scripts && !has_3d_visuals && !has_2d_canvas)
            {
                game_scene_ = true;
                workspace_ = WorkspaceTab::GamePreview;
                if (viewport_3d_.lastWidth() > 0 && viewport_3d_.lastHeight() > 0)
                    engine_.render().setLogicalViewportSize(viewport_3d_.lastWidth(), viewport_3d_.lastHeight());
                bottom_panels_.addLog(LogSeverity::Info, "Script-driven 2D game detected: switched to Game preview tab");
            }
        }

        bool EditorApp::openSceneFrom(const std::string &path)
        {
            const std::string clean_path = trimWhitespace(path);
            if (clean_path.empty()) return false;
            if (clean_path.size() >= 5)
            {
                std::string ext = clean_path.substr(clean_path.size() - 5);
                std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return (char)std::tolower(c); });
                if (ext == ".gpkg")
                    return importGpkgForEditing(clean_path);
            }

            std::string detected_root;
            std::string detected_ns;
            const bool remount = detectProjectRootForScene(clean_path, detected_root, detected_ns);

            std::string loaded_name;
            EditorCameraPersistState st;
            std::string err;
            if (!SceneIoBridge::loadSceneFromFile(engine_, clean_path, remount ? detected_root : asset_root_,
                                                  uids_, &loaded_name, &st, &err, [&] {
                    if (remount) switchProjectRoot(detected_root, detected_ns);
                }))
            {
                bottom_panels_.addLog(LogSeverity::Error, "Open scene failed: " + err);
                return false;
            }
            current_scene_path_ = clean_path;
            std::error_code stamp_error;
            scene_write_time_ = fs::last_write_time(clean_path, stamp_error);
            current_scene_name_ = loaded_name.empty() ? fs::path(clean_path).stem().string() : loaded_name;
            bindStudioProject();
            if (!engine_.config().headless) game_center_.remember(clean_path);
            selection_.clear();
            undo_redo_.clear();
            bottom_panels_.resetTimeline();
            applyCameraPersistState(st);
            autoSelectWorkspaceForLoadedScene();
            if (studio_.editing) workspace_ = WorkspaceTab::GamePreview;
            bottom_panels_.addLog(LogSeverity::Success, "Opened scene '" + current_scene_name_ + "' from " + clean_path);
            return true;
        }

        bool EditorApp::exportCurrentSceneGpkg(const std::string &gpkg_path, const std::string &staging_dir)
        {
            PackageExportOptions opts;
            opts.package_path = gpkg_path;
            opts.package_name = current_scene_name_;
            opts.source_scene = current_scene_path_;
            opts.asset_root = asset_root_;
            opts.staging_dir = staging_dir;
            opts.keep_staging_dir = !staging_dir.empty();
            opts.view_state = captureCameraPersistState();

            const PackageExportResult res = PackageExporter::exportSceneToGpkg(engine_, opts);
            if (!res.ok)
            {
                bottom_panels_.addLog(LogSeverity::Error, "Export .gpkg failed: " + res.error);
                return false;
            }
            if (engine_.hasAssets()) engine_.assets().scan();
            if (!engine_.config().headless) game_center_.remember(res.package_path);
            bottom_panels_.addLog(
                LogSeverity::Success,
                "Exported GENPKG01 '" + res.package_path + "' (" +
                    std::to_string(res.file_count) + " files, " +
                    std::to_string(res.package_bytes / 1024) + " KB, verified)");
            return true;
        }

        bool EditorApp::importGpkgForEditing(const std::string &gpkg_path)
        {
            const std::string clean_path = trimWhitespace(gpkg_path);
            if (clean_path.empty()) return false;
            std::string loaded_name;
            EditorCameraPersistState st;
            std::string err;
            if (!PackageExporter::importGpkgIntoEditor(engine_, clean_path, uids_, &loaded_name, &st, &err))
            {
                bottom_panels_.addLog(LogSeverity::Error, "Import .gpkg failed: " + err);
                import_error_msg_ = err;
                open_import_error_dialog_ = true;
                return false;
            }
            current_scene_name_ = loaded_name.empty() ? fs::path(clean_path).stem().string() : loaded_name;
            current_scene_path_.clear();
            bindStudioProject();
            if (!engine_.config().headless) game_center_.remember(clean_path);
            selection_.clear();
            undo_redo_.clear();
            bottom_panels_.resetTimeline();
            applyCameraPersistState(st);
            // Runtime game .gpkg with gameplay scripts opens straight in Game tab so
            // 2D and 3D+HUD games (e.g. cascade, billiards, neon_dodge) are immediately playable.
            // Editor-exported VFX scenes (e.g. particles_replica) have no gameplay scripts after
            // __EditorMotionDriver is stripped, so they stay in 3D editing tab.
            bool has_scripts = false;
            engine_.world().each<ECS::ScriptComponent>([&](ECS::Entity, ECS::ScriptComponent &) { has_scripts = true; });
            if (has_scripts)
            {
                game_scene_ = true;
                workspace_ = WorkspaceTab::GamePreview;
                if (viewport_3d_.lastWidth() > 0 && viewport_3d_.lastHeight() > 0)
                    engine_.render().setLogicalViewportSize(viewport_3d_.lastWidth(), viewport_3d_.lastHeight());
                bottom_panels_.addLog(LogSeverity::Info, "Imported runtime game .gpkg: switched to Game tab (switch to 3D tab to edit)");
            }
            else
            {
                autoSelectWorkspaceForLoadedScene();
            }
            bottom_panels_.addLog(LogSeverity::Success, "Imported .gpkg into Editor: " + clean_path);
            return true;
        }

        int EditorApp::run(const EditorLaunchOptions &options)
        {
            if (!initializeEngine(options))
                return 1;

            // CLI Mode A: `--make-particles-replica <out.gpkg>`
            if (!options.make_particles_gpkg.empty())
            {
                const auto st = SceneTemplates::buildOriginalParticlesReplica(engine_, uids_, asset_root_);
                current_scene_name_ = "3D Particles Replica";
                applyCameraPersistState(st);

                const fs::path out_p(options.make_particles_gpkg);
                const fs::path scene_save = fs::path(asset_root_) / "scenes" / (out_p.stem().string() + ".scene.json");
                saveCurrentSceneTo(scene_save.string());
                const bool ok = exportCurrentSceneGpkg(options.make_particles_gpkg);
                shutdown();
                return ok ? 0 : 2;
            }

            // CLI Mode B: `--selftest`
            if (options.run_selftest)
            {
                const int rc = executeAutomatedSelfTest(options);
                shutdown();
                return rc;
            }

            // Load requested scene / package, or default Aurora Ember Studio showcase
            if (!options.new_game_dir.empty())
            {
                Studio::Design design;
                if (!options.game_template.empty()) design.archetype = options.game_template;
                if (!options.game_prompt.empty())
                    design = Studio::propose(options.game_prompt, design, !options.game_template.empty()).design;
                Studio::Project project;
                std::string error;
                auto dir = fs::path(options.new_game_dir).lexically_normal();
                if (dir.filename().empty()) dir = dir.parent_path();
                if (!Studio::create(options.new_game_dir, dir.filename().string(), design, project, error) ||
                    !openSceneFrom(project.scene))
                {
                    std::fprintf(stderr, "[Studio] %s\n", error.empty() ? "Cannot open generated scene." : error.c_str());
                    shutdown();
                    return 4;
                }
                std::printf("[Studio] %s: %s\n", design.archetype.c_str(), project.scene.c_str());
            }
            else if (!options.import_package_path.empty() || !options.initial_scene_path.empty())
            {
                const bool loaded = !options.import_package_path.empty()
                    ? importGpkgForEditing(options.import_package_path)
                    : openSceneFrom(options.initial_scene_path);
                if (!loaded && (options.headless || !options.editor_socket.empty() || !options.export_package_path.empty() || options.max_frames ||
                                options.benchmark_frames))
                {
                    std::fprintf(stderr, "[Editor] Cannot open requested scene or package.\n");
                    shutdown();
                    return 4;
                }
            }
            else
            {
                const auto st = SceneTemplates::buildAuroraShowcase(engine_, uids_);
                current_scene_name_ = "Aurora Ember Studio";
                applyCameraPersistState(st);
                undo_redo_.clear();
            }

            if (options.initial_workspace >= 0 && options.initial_workspace <= int(WorkspaceTab::GameLibrary))
                workspace_ = (WorkspaceTab)options.initial_workspace;
            if (options.game_agent) studio_.use_agent = true;
            pg_show_rhi_ = options.show_rhi;
            pg_profiler_ = options.show_profiler;
            pg_regression_ = options.show_regression;
            regression_.setReportFolder(options.regression_dir);
            history_.threshold = options.slow_ms;
            history_.enabled = !options.no_profile && (!options.benchmark_frames || options.benchmark_profile);
            export_rhi_ = !options.rhi_report.empty();
            rhi_features_ = RHI::capabilityMatrix(*engine_.device());
            engine_.render().inspectRoutes(export_rhi_);

            if (options.select_first_emitter)
            {
                engine_.world().each<ECS::ParticleEmitterComponent>([&](ECS::Entity e, ECS::ParticleEmitterComponent &) {
                    if (selection_.empty())
                        selection_.selectSingle(uidOf(engine_.world(), e));
                });
            }

            if (!options.export_package_path.empty())
            {
                const bool ok = exportCurrentSceneGpkg(options.export_package_path);
                if (options.headless && (!ok || options.max_frames == 0))
                {
                    shutdown();
                    return ok ? 0 : 3;
                }
            }

            EditorSocket socket;
            std::optional<EditorCommands> commands;
            if (!options.editor_socket.empty())
            {
                if (!socket.start(options.editor_socket))
                {
                    std::fprintf(stderr, "[Editor] Cannot bind --editor-socket. Use an unused absolute path "
                                         "in your private 0700 directory on macOS/Linux.\n");
                    shutdown();
                    return 6;
                }
                commands.emplace(engine_, selection_, undo_redo_);
                bottom_panels_.addLog(LogSeverity::Info, "Local MCP enabled: " + options.editor_socket);
            }

            // Interactive or bounded-frame loop
            using Clock = std::chrono::steady_clock;
            constexpr uint32_t warmup = 30;
            uint64_t frames_run = 0;
            std::vector<double> samples;
            samples.reserve(std::min(options.benchmark_frames, 1000000u));
            uint64_t skipped = 0, draws = 0, passes = 0;
            preview_playback_.sync(engine_, game_scene_, workspace_);
            while (true)
            {
                const auto before = options.benchmark_frames ? engine_.render().stats().frame_index : 0;
                const auto start = options.benchmark_frames ? Clock::now() : Clock::time_point{};
                auto sample = history_.enabled ? std::make_shared<FrameSample>() : nullptr;
                Profile::Capture capture(sample);
                // Authoring views share one playhead, including Game view for a
                // component-only scene. Scripted games own their runtime clock.
                engine_.render().previewSurfaceFx(game_scene_ && workspace_ != WorkspaceTab::Space3D
                                                   ? -1.f : bottom_panels_.timelineTime());
                if (!engine_.tick()) break;
                std::optional<Profile::Scope> editor_tasks;
                if (Profile::current && Profile::current->index)
                {
                    editor_tasks.emplace(GS_PROFILE_SITE(Editor));
                    static constexpr const char *names[] = {"3D", "2D", "Pipeline", "Game", "Studio", "Center"};
                    Profile::current->workspace = workspace_ == WorkspaceTab::Pipeline && pg_profiler_ ?
                        "Profiler" : names[int(workspace_)];
                    if (sample)
                    {
                        sample->simulation_ms = engine_.simulationDelta() * 1000.0;
                        sample->render = engine_.render().stats();
                        sample->routes = engine_.render().passRoutes();
                        sample->source_error = engine_.render().pipelineSourceError();
                    }
                }
                // Switch projects only after this frame's UI draw lists have been submitted.
                pollAgent();
                if (game_action_.kind != GameCenter::Action::None) handleGameCenterAction();
                if (studio_.pending_play) applyStudioProject();
                preview_playback_.sync(engine_, game_scene_, workspace_);
                if (options.benchmark_frames && engine_.render().stats().frame_index == before) continue;

                for (const std::string &os_path : engine_.input().droppedFiles())
                {
                    std::string err;
                    const std::string vp = asset_bridge_.importExternalFile(os_path, true, "imported_drops", &err);
                    if (!vp.empty())
                    {
                        bottom_panels_.addLog(LogSeverity::Success, "Imported external file -> " + vp);
                        fs_dock_.selectAssetVPath(vp);
                    }
                    else
                    {
                        bottom_panels_.addLog(LogSeverity::Error, "Drop import failed: " + err);
                    }
                }

                const float sim_dt = std::min(0.05f, engine_.simulationDelta());
                const bool live_3d_vfx = preview_playback_.vfx_playing && !game_scene_ &&
                                         workspace_ == WorkspaceTab::Space3D && !Game::hasWorld2D(engine_.world());
                const float vfx_dt = sim_dt > 0.0f ? sim_dt
                                                   : (live_3d_vfx ? std::min(0.05f, (float)(engine_.frameTimeMs() * 0.001)) : 0.0f);
                bottom_panels_.tick(vfx_dt, preview_playback_.vfx_playing && vfx_dt > 0.0f);
                if (live_3d_vfx && engine_.simulationSuspended() && vfx_dt > 0.0f && engine_.hasParticles())
                {
                    if (engine_.hasBehaviorTrees())
                        engine_.behaviorTrees().stepForPreview(engine_.world(), vfx_dt);
                    if (engine_.hasNavigation())
                        engine_.navigation().stepForPreview(engine_.world(), vfx_dt);
                    if (auto *transforms = engine_.world().scheduler().find("TransformSystem"))
                        transforms->update(engine_.world(), vfx_dt);
                    if (engine_.hasAnimation())
                    {
                        engine_.animation().stepPlayersForPreview(engine_.world(), vfx_dt);
                        if (auto *skel = engine_.world().scheduler().find("SkeletonSystem"))
                            skel->update(engine_.world(), vfx_dt);
                    }
                    if (engine_.hasAudio() && engine_.audioSystem())
                        engine_.audioSystem()->stepForPreview(engine_.world(), vfx_dt);
                    engine_.particles().update(engine_.world(), vfx_dt);
                }
                selection_.pruneDead(engine_.world());
                if (commands)
                {
                    commands->observeSelection();
                    socket.poll([&](const nlohmann::json &request) {
                        const bool busy = remote_busy_ || studio_.running.valid() || studio_.review ||
                            (workspace_ != WorkspaceTab::Space3D && workspace_ != WorkspaceTab::Space2D);
                        return commands->execute(request, current_scene_path_, busy, [&]() -> std::string {
                            std::error_code ec;
                            if (fs::last_write_time(current_scene_path_, ec) != scene_write_time_ || ec)
                                return "file_changed";
                            return saveCurrentSceneTo(current_scene_path_) ? "" : "save_failed";
                        });
                    });
                }

                editor_tasks.reset();
                capture.finish();
                if (sample && history_.enabled && sample->index) history_.append(std::move(sample));
                ++frames_run;
                if (options.benchmark_frames)
                {
                    // frameTimeMs() reports the fixed simulation step. Time real
                    // end-to-end latency, including asynchronous Metal submissions.
                    if (frames_run < warmup) continue;
                    engine_.device()->waitIdle();
                    if (engine_.device()->deviceLost()) break;
                    if (frames_run == warmup) continue;
                    samples.push_back(std::chrono::duration<double, std::milli>(Clock::now() - start).count());
                    const auto &stats = engine_.render().stats();
                    skipped += stats.editor_skipped_main;
                    draws += stats.draw_calls;
                    passes += stats.passes;
                    if (samples.size() < options.benchmark_frames) continue;
                    std::sort(samples.begin(), samples.end());
                    const double avg = std::accumulate(samples.begin(), samples.end(), 0.0) / samples.size();
                    const auto percentile = [&](size_t percent) {
                        return samples[(samples.size() * percent - 1) / 100]; // nearest rank
                    };
                    std::printf("[Benchmark] backend=%s frames=%zu warmup=%u fixed_hz=60 gpu_sync=per_frame "
                                "avg=%.3f ms p95=%.3f ms p99=%.3f ms avg_draws=%.1f avg_passes=%.1f "
                                "legacy_main=%d skip_main_scene=%s skipped_frames=%llu viewport=%ux%u\n",
                                RHI::backendTypeName(engine_.device()->backend()), samples.size(), warmup,
                                avg, percentile(95), percentile(99), double(draws) / samples.size(),
                                double(passes) / samples.size(), int(benchmark_legacy_main_),
                                skipped == samples.size() ? "1" : skipped ? "mixed" : "0",
                                (unsigned long long)skipped, viewport_3d_.lastWidth(), viewport_3d_.lastHeight());
                }
                if (options.benchmark_frames || (options.max_frames > 0 && frames_run >= options.max_frames))
                {
                    if (!options.screenshot_path.empty())
                        engine_.saveScreenshot(options.screenshot_path);
                    break;
                }
            }

            if (!options.profile_report.empty())
            {
                std::error_code ec;
                const auto &path = options.profile_report;
                if (history_.recent.empty() || frames_run < options.max_frames ||
                    (!current_scene_path_.empty() && fs::equivalent(current_scene_path_, path, ec)) ||
                    (!options.rhi_report.empty() && (path == options.rhi_report || fs::equivalent(options.rhi_report, path, ec))))
                {
                    std::fprintf(stderr, "[Editor] Incomplete profile or conflicting output path.\n");
                    shutdown();
                    return 7;
                }
                // Offline export only. Interactive capture never drains the queue.
                engine_.device()->waitIdle();
                Profile::flushTraceResults();
                auto doc = history_.report();
                doc["backend"] = RHI::backendTypeName(engine_.device()->backend());
                doc["device"] = engine_.device()->info().device_name;
                auto diagnostics = rhiReport(engine_, rhi_features_);
                doc["capabilities"] = std::move(diagnostics["features"]);
                if (diagnostics.contains("vulkan_runtime"))
                {
                    doc["vulkan_runtime"] = std::move(diagnostics["vulkan_runtime"]);
                    doc["vulkan_rt"] = std::move(diagnostics["vulkan_rt"]);
                }
                std::ofstream out(path);
                if (!(out << doc.dump(2) << std::endl))
                {
                    std::fprintf(stderr, "[Editor] Cannot write profile to %s\n", path.c_str());
                    shutdown();
                    return 7;
                }
            }
            if (export_rhi_)
            {
                std::error_code ec;
                const bool same_scene = !current_scene_path_.empty() &&
                    fs::equivalent(current_scene_path_, options.rhi_report, ec);
                if (frames_run < options.max_frames || !engine_.render().stats().frame_index || same_scene)
                {
                    std::fprintf(stderr, "[Editor] Incomplete run or RHI output conflicts with the scene: %s\n",
                                 options.rhi_report.c_str());
                    shutdown();
                    return 7;
                }
                const auto report = rhiReport(engine_, rhi_features_).dump(2);
                std::ofstream output(options.rhi_report);
                if (!(output << report << std::endl))
                {
                    std::fprintf(stderr, "[Editor] Cannot write RHI report: %s\n", options.rhi_report.c_str());
                    shutdown();
                    return 7;
                }
            }
            if (!options.resource_report.empty())
            {
                nlohmann::json rep;
                rep["scene"] = current_scene_path_;
                rep["closure"] = Assets::computeLiveSceneClosure(engine_, current_scene_path_.empty() ? "live_scene" : current_scene_path_).toJson();
                rep["memory_budget"] = Assets::collectEngineMemoryBudget(engine_, 32).toJson();
                if (engine_.hasAssets())
                    rep["unused_assets"] = engine_.assets().findUnusedAssets().toJson();
                std::ofstream output(options.resource_report);
                if (!(output << rep.dump(2) << std::endl))
                {
                    std::fprintf(stderr, "[Editor] Cannot write resource report: %s\n", options.resource_report.c_str());
                    shutdown();
                    return 7;
                }
            }
            if (samples.size() != options.benchmark_frames)
            {
                std::fprintf(stderr, "[Benchmark] Incomplete run: %zu/%u measured frames.\n",
                             samples.size(), options.benchmark_frames);
                shutdown();
                return 5;
            }
            shutdown();
            return 0;
        }

        void EditorApp::drawEditorUI()
        {
            if (!theme_applied_)
            {
                Theme::applyGodotModernTheme();
                theme_applied_ = true;
            }

            handleGlobalShortcuts();
            drawTopMenuBar();
            drawMainToolbar();

            ImGuiViewport *vp = ImGui::GetMainViewport();
            const float menu_h = ImGui::GetFrameHeight();
            const float toolbar_h = 38.0f;
            const float status_h = 24.0f;

            ImGui::SetNextWindowPos(ImVec2(vp->Pos.x, vp->Pos.y + menu_h + toolbar_h));
            ImGui::SetNextWindowSize(ImVec2(vp->Size.x, std::max(120.0f, vp->Size.y - menu_h - toolbar_h - status_h)));
            ImGui::SetNextWindowViewport(vp->ID);

            const ImGuiWindowFlags host_flags =
                ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse |
                ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus |
                ImGuiWindowFlags_NoBackground;

            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
            ImGui::Begin("##GenesisEditorDockHost", nullptr, host_flags);
            ImGui::PopStyleVar(3);

            const ImGuiID dockspace_id = ImGui::GetID("GenesisGodot4DockSpace");
            bool just_built_layout = false;
            if (!layout_initialized_ || request_reset_layout_)
            {
                buildDefaultDockLayout(dockspace_id);
                layout_initialized_ = true;
                request_reset_layout_ = false;
                just_built_layout = true;
            }
            ImGui::DockSpace(dockspace_id, ImVec2(0.0f, 0.0f), ImGuiDockNodeFlags_PassthruCentralNode);
            ImGui::End();

            // Render all dockable panels!
            fs_dock_.drawImportDock();
            scene_tree_.draw();
            fs_dock_.drawFileSystemDock();
            inspector_.draw(bottom_panels_.audioMixer());
            material_graph_.draw(engine_, selection_, undo_redo_);
            bottom_panels_.draw(preview_playback_.vfx_playing, [this]() {
                engine_.world().each<ECS::ParticleEmitterComponent>([&](ECS::Entity e, ECS::ParticleEmitterComponent &) {
                    engine_.particles().restart(engine_.world(), e);
                });
                engine_.world().each<ECS::TrailRendererComponent>([&](ECS::Entity e, ECS::TrailRendererComponent &) {
                    engine_.particles().clearTrail(engine_.world(), e);
                });
            });
            drawCentralWorkspaceWindow();

            if (just_built_layout)
            {
                bool has_anim_tree = false;
                bool has_bt = false;
                bool has_reverb_zone = false;
                engine_.world().each<ECS::AnimationTreeComponent>([&](ECS::Entity, ECS::AnimationTreeComponent &) {
                    has_anim_tree = true;
                });
                engine_.world().each<ECS::BehaviorTreeComponent>([&](ECS::Entity, ECS::BehaviorTreeComponent &) {
                    has_bt = true;
                });
                engine_.world().each<ECS::AudioReverbZoneComponent>([&](ECS::Entity, ECS::AudioReverbZoneComponent &) {
                    has_reverb_zone = true;
                });
                ImGui::SetWindowFocus("Scene");
                if (has_reverb_zone && selection_.empty() && selection_.inspectedAudioBus().empty())
                    bottom_panels_.audioMixer().inspectBus("Master");
                const auto selected = selection_.primaryEntity(engine_.world());
                const auto material = selected.valid() ? activeEntityMaterial(engine_, selected) : nullptr;
                ImGui::SetWindowFocus(material && material->graph() ? "Material Graph" : has_reverb_zone ? "Audio Mixer"
                                      : (has_bt ? "AI & Nav Editor"
                                         : (has_anim_tree ? "Animation Editor" : "VFX Timeline")));
                ImGui::SetWindowFocus("Viewport");
            }

            drawStatusBar();
            drawDialogs();
            if (!ImGui::IsAnyItemActive()) undo_redo_.endGesture();
            remote_busy_ = ImGui::IsAnyItemActive() || ImGui::IsMouseDown(ImGuiMouseButton_Left) ||
                ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup);
            // Include workspace changes and scene replacements from dialogs
            // and drag/drop before this frame's world update (also in captures).
            preview_playback_.sync(engine_, game_scene_, workspace_);
        }

        void EditorApp::buildDefaultDockLayout(unsigned int dockspace_id)
        {
            ImGuiViewport *vp = ImGui::GetMainViewport();
            ImGui::DockBuilderRemoveNode(dockspace_id);
            ImGui::DockBuilderAddNode(dockspace_id, ImGuiDockNodeFlags_DockSpace);
            ImGui::DockBuilderSetNodeSize(dockspace_id, vp->Size);

            ImGuiID dock_main = dockspace_id;
            ImGuiID dock_left = ImGui::DockBuilderSplitNode(dock_main, ImGuiDir_Left, 0.20f, nullptr, &dock_main);
            ImGuiID dock_right = ImGui::DockBuilderSplitNode(dock_main, ImGuiDir_Right, 0.27f, nullptr, &dock_main);
            bool graph_scene = false;
            engine_.world().each<ECS::MeshComponent>([&](ECS::Entity entity, ECS::MeshComponent &) {
                if (graph_scene) return;
                const auto mat = activeEntityMaterial(engine_, entity);
                if (!mat || !mat->graph()) return;
                graph_scene = true;
                if (selection_.empty() && selection_.inspectedAudioBus().empty()) selection_.selectEntity(engine_.world(), entity);
            });
            ImGuiID dock_bottom = ImGui::DockBuilderSplitNode(dock_main, ImGuiDir_Down, graph_scene ? 0.36f : 0.25f, nullptr, &dock_main);
            ImGuiID dock_left_bottom = ImGui::DockBuilderSplitNode(dock_left, ImGuiDir_Down, 0.46f, nullptr, &dock_left);

            ImGui::DockBuilderDockWindow("Scene", dock_left);
            ImGui::DockBuilderDockWindow("Import", dock_left);
            ImGui::DockBuilderDockWindow("FileSystem", dock_left_bottom);
            ImGui::DockBuilderDockWindow("Inspector", dock_right);
            ImGui::DockBuilderDockWindow("Viewport", dock_main);
            ImGui::DockBuilderDockWindow("VFX Timeline", dock_bottom);
            ImGui::DockBuilderDockWindow("Material Graph", dock_bottom);
            ImGui::DockBuilderDockWindow("Animation Editor", dock_bottom);
            ImGui::DockBuilderDockWindow("AI & Nav Editor", dock_bottom);
            ImGui::DockBuilderDockWindow("Audio Mixer", dock_bottom);
            ImGui::DockBuilderDockWindow("Output", dock_bottom);
            ImGui::DockBuilderDockWindow("History", dock_bottom);
            ImGui::DockBuilderDockWindow("AI Copilot", dock_bottom);
            ImGui::DockBuilderDockWindow("Debugger", dock_bottom);
            ImGui::DockBuilderDockWindow("Resources", dock_bottom);

            ImGui::DockBuilderFinish(dockspace_id);
        }

        void EditorApp::drawTopMenuBar()
        {
            if (!ImGui::BeginMainMenuBar())
                return;

            if (ImGui::BeginMenu("Scene"))
            {
                if (ImGui::MenuItem("AI Game Studio...")) workspace_ = WorkspaceTab::GameStudio;
                if (ImGui::MenuItem("Game Center")) workspace_ = WorkspaceTab::GameLibrary;
                if (ImGui::MenuItem("New Starter Scene", "Cmd+N"))
                {
                    const auto st = SceneTemplates::buildEmptyStarterScene(engine_, uids_);
                    current_scene_name_ = "Untitled Scene";
                    current_scene_path_.clear();
                    bindStudioProject();
                    selection_.clear();
                    undo_redo_.clear();
                    applyCameraPersistState(st);
                }
                if (ImGui::MenuItem("Load Template: Aurora Ember Studio (3D + 2D)"))
                {
                    const auto st = SceneTemplates::buildAuroraShowcase(engine_, uids_);
                    current_scene_name_ = "Aurora Ember Studio";
                    current_scene_path_.clear();
                    bindStudioProject();
                    selection_.clear();
                    undo_redo_.clear();
                    applyCameraPersistState(st);
                }
                if (ImGui::MenuItem("Load Template: Original '3d particles' Replica (1:1)"))
                {
                    const auto st = SceneTemplates::buildOriginalParticlesReplica(engine_, uids_, asset_root_);
                    current_scene_name_ = "3D Particles Replica";
                    current_scene_path_.clear();
                    bindStudioProject();
                    selection_.clear();
                    undo_redo_.clear();
                    applyCameraPersistState(st);
                    bottom_panels_.addLog(LogSeverity::Success, "Loaded 1:1 '3d particles' replica scene");
                }
                if (ImGui::MenuItem("Load Template: VFX Studio Showcase (P4-1)"))
                {
                    const auto st = SceneTemplates::buildVfxShowcase(engine_, uids_, asset_root_);
                    current_scene_name_ = "VFX Studio Showcase";
                    current_scene_path_.clear();
                    bindStudioProject();
                    selection_.clear();
                    undo_redo_.clear();
                    bottom_panels_.resetTimeline();
                    applyCameraPersistState(st);
                    bottom_panels_.addLog(LogSeverity::Success, "Loaded P4-1 VFX Studio Showcase scene");
                }
                if (ImGui::MenuItem("Load Template: Animation State Machine Showcase (P4-2)"))
                {
                    const auto st = SceneTemplates::buildAnimationShowcase(engine_, uids_, asset_root_);
                    current_scene_name_ = "Animation State Machine Showcase";
                    current_scene_path_.clear();
                    bindStudioProject();
                    selection_.clear();
                    if (ECS::Entity hero = engine_.world().findEntity("Hero_StateMachine"); hero.valid())
                        selection_.selectEntity(engine_.world(), hero, false);
                    undo_redo_.clear();
                    bottom_panels_.resetTimeline();
                    applyCameraPersistState(st);
                    ImGui::SetWindowFocus("Animation Editor");
                    bottom_panels_.addLog(LogSeverity::Success, "Loaded P4-2 Animation State Machine Showcase scene");
                }
                if (ImGui::MenuItem("Load Template: Navigation & Behavior Tree Showcase (P4-3)"))
                {
                    const auto st = SceneTemplates::buildNavBtShowcase(engine_, uids_, asset_root_);
                    current_scene_name_ = "Navigation & Behavior Tree Showcase";
                    current_scene_path_.clear();
                    bindStudioProject();
                    selection_.clear();
                    if (ECS::Entity g1 = engine_.world().findEntity("Guard_Alpha"); g1.valid())
                        selection_.selectEntity(engine_.world(), g1, false);
                    undo_redo_.clear();
                    bottom_panels_.resetTimeline();
                    applyCameraPersistState(st);
                    ImGui::SetWindowFocus("AI & Nav Editor");
                    bottom_panels_.addLog(LogSeverity::Success, "Loaded P4-3 Navigation & Behavior Tree Showcase scene");
                }
                if (ImGui::MenuItem("Load Template: Spatial Audio & Mixer Showcase (P4-4)"))
                {
                    const auto st = SceneTemplates::buildAudioShowcase(engine_, uids_, asset_root_);
                    current_scene_name_ = "Spatial Audio & Mixer Showcase";
                    current_scene_path_.clear();
                    bindStudioProject();
                    selection_.clear();
                    bottom_panels_.audioMixer().inspectBus("Music");
                    undo_redo_.clear();
                    bottom_panels_.resetTimeline();
                    applyCameraPersistState(st);
                    ImGui::SetWindowFocus("Audio Mixer");
                    bottom_panels_.addLog(LogSeverity::Success, "Loaded P4-4 Spatial Audio & Mixer Showcase scene");
                }
                if (ImGui::MenuItem("Load Template: Relay Arena Multiplayer (P4-5)"))
                {
                    const auto path = ResourceIO::joinPath(asset_root_, "scenes/relay_arena.scene.json");
                    if (openSceneFrom(path))
                    {
                        current_scene_path_.clear();
                        bindStudioProject();
                        workspace_ = WorkspaceTab::GamePreview;
                        if (const auto cyan = engine_.world().findEntity("Cyan"); cyan.valid())
                            selection_.selectEntity(engine_.world(), cyan, false);
                    }
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Open Scene (.scene.json)...", "Cmd+O"))
                {
                    const std::string def = ResourceIO::joinPath(asset_root_, "scenes/aurora_studio.scene.json");
                    std::snprintf(dialog_path_buf_, sizeof(dialog_path_buf_), "%s",
                                  current_scene_path_.empty() ? def.c_str() : current_scene_path_.c_str());
                    open_load_dialog_ = true;
                }
                if (ImGui::MenuItem("Save Scene", "Cmd+S"))
                {
                    if (!current_scene_path_.empty())
                        saveCurrentSceneTo(current_scene_path_);
                    else
                    {
                        const std::string def = ResourceIO::joinPath(asset_root_, "scenes/custom_scene.scene.json");
                        std::snprintf(dialog_path_buf_, sizeof(dialog_path_buf_), "%s", def.c_str());
                        open_save_dialog_ = true;
                    }
                }
                if (ImGui::MenuItem("Save Scene As...", "Cmd+Shift+S"))
                {
                    const std::string def = ResourceIO::joinPath(asset_root_, "scenes/custom_scene.scene.json");
                    std::snprintf(dialog_path_buf_, sizeof(dialog_path_buf_), "%s",
                                  current_scene_path_.empty() ? def.c_str() : current_scene_path_.c_str());
                    open_save_dialog_ = true;
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Import Runtime Package (.gpkg)...", "Cmd+I"))
                {
                    const std::string def = ResourceIO::joinPath(asset_root_, "packages/particles_replica.gpkg");
                    std::snprintf(dialog_path_buf_, sizeof(dialog_path_buf_), "%s", def.c_str());
                    open_import_gpkg_dialog_ = true;
                }
                if (ImGui::MenuItem("Export Runtime Package (.gpkg)...", "Cmd+E"))
                    requestPackageExport();
                ImGui::Separator();
                if (ImGui::MenuItem("Quit Editor", "Cmd+Q"))
                    engine_.requestQuit();
                ImGui::EndMenu();
            }

            if (ImGui::BeginMenu("Edit"))
            {
                if (ImGui::MenuItem("Undo", "Cmd+Z", false, undo_redo_.canUndo()))
                    undo_redo_.undo();
                if (ImGui::MenuItem("Redo", "Cmd+Shift+Z", false, undo_redo_.canRedo()))
                    undo_redo_.redo();
                ImGui::Separator();
                if (ImGui::MenuItem("Add Node...", "Cmd+A"))
                    scene_tree_.openAddNodePopup(selection_.primaryEntity(engine_.world()));
                if (ImGui::MenuItem("Duplicate Selected", "Cmd+D", false, !selection_.empty()))
                    scene_tree_.duplicateSelection();
                if (ImGui::MenuItem("Delete Selected", "Del", false, !selection_.empty()))
                    scene_tree_.deleteSelection();
                ImGui::EndMenu();
            }

            if (ImGui::BeginMenu("View"))
            {
                ImGui::MenuItem("3D Grid", nullptr, &viewport_3d_.showGrid);
                ImGui::MenuItem("3D Transform Gizmos", nullptr, &viewport_3d_.showGizmos);
                ImGui::MenuItem("3D Spatial Wireframe Helpers", nullptr, &viewport_3d_.showHelpers);
                ImGui::MenuItem("Viewport Performance Overlay", nullptr, &viewport_3d_.showStatsOverlay);
                ImGui::MenuItem("Transparent Overdraw Heatmap", nullptr,
                                &engine_.render().settings().transparent_overdraw_view);
                ImGui::Separator();
                ImGui::MenuItem("2D Canvas Rulers", nullptr, &viewport_2d_.showRulers);
                ImGui::MenuItem("2D Canvas Grid", nullptr, &viewport_2d_.showGrid);
                ImGui::Separator();
                if (ImGui::MenuItem("Focus Selection", "F"))
                    viewport_3d_.focusSelection();
                if (ImGui::MenuItem("Reset Godot 4 Dock Layout"))
                    request_reset_layout_ = true;
                ImGui::EndMenu();
            }

            if (ImGui::BeginMenu("Help"))
            {
                if (ImGui::MenuItem("About Genesis Editor & Shortcuts"))
                    open_about_dialog_ = true;
                ImGui::EndMenu();
            }

            // Right-aligned scene title + dirty badge in menu bar
            const std::string title_badge = current_scene_name_ + (undo_redo_.isDirty() ? " *" : "") +
                                            "  [" + RHI::backendTypeName(engine_.device()->backend()) + "]";
            const float tw = ImGui::CalcTextSize(title_badge.c_str()).x;
            ImGui::SameLine(std::max(360.0f, ImGui::GetWindowWidth() - tw - 18.0f));
            ImGui::TextColored(Theme::vec4(Theme::kAccentBright), "%s", title_badge.c_str());

            ImGui::EndMainMenuBar();
        }

        void EditorApp::drawMainToolbar()
        {
            ImGuiViewport *vp = ImGui::GetMainViewport();
            const float menu_h = ImGui::GetFrameHeight();
            ImGui::SetNextWindowPos(ImVec2(vp->Pos.x, vp->Pos.y + menu_h));
            ImGui::SetNextWindowSize(ImVec2(vp->Size.x, 38.0f));
            ImGui::SetNextWindowViewport(vp->ID);

            const ImGuiWindowFlags flags =
                ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                ImGuiWindowFlags_NoSavedSettings;

            ImGui::PushStyleColor(ImGuiCol_WindowBg, Theme::kBgDarkest);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 5.0f));
            ImGui::Begin("##MainToolbar", nullptr, flags);

            // Left: Undo/Redo + Q/W/E/R Gizmo Tools + World/Local + Snap + Grid
            if (Theme::iconToolbarButton("##tb_undo", EditorIcon::Undo, false, "Undo (Cmd+Z)", 26.0f))
                undo_redo_.undo();
            ImGui::SameLine(0.0f, 3.0f);
            if (Theme::iconToolbarButton("##tb_redo", EditorIcon::Redo, false, "Redo (Cmd+Shift+Z)", 26.0f))
                undo_redo_.redo();

            ImGui::SameLine(0.0f, 12.0f);
            auto &gs = viewport_3d_.gizmoSettings();
            if (Theme::iconToolbarButton("##tb_sel", EditorIcon::ToolSelect, gs.mode == GizmoMode::Select, "Select Mode (Q)", 26.0f))
                gs.mode = GizmoMode::Select;
            ImGui::SameLine(0.0f, 3.0f);
            if (Theme::iconToolbarButton("##tb_mov", EditorIcon::ToolMove, gs.mode == GizmoMode::Translate, "Move Mode (W)", 26.0f))
                gs.mode = GizmoMode::Translate;
            ImGui::SameLine(0.0f, 3.0f);
            if (Theme::iconToolbarButton("##tb_rot", EditorIcon::ToolRotate, gs.mode == GizmoMode::Rotate, "Rotate Mode (E)", 26.0f))
                gs.mode = GizmoMode::Rotate;
            ImGui::SameLine(0.0f, 3.0f);
            if (Theme::iconToolbarButton("##tb_scl", EditorIcon::ToolScale, gs.mode == GizmoMode::Scale, "Scale Mode (R)", 26.0f))
                gs.mode = GizmoMode::Scale;

            ImGui::SameLine(0.0f, 10.0f);
            if (ImGui::Button(gs.space == GizmoSpace::World ? "World [X]" : "Local [X]", ImVec2(72.0f, 26.0f)))
                gs.space = (gs.space == GizmoSpace::World) ? GizmoSpace::Local : GizmoSpace::World;
            ImGui::SameLine(0.0f, 4.0f);
            if (Theme::iconToolbarButton("##tb_snap", EditorIcon::Snap, gs.snap_enabled, "Toggle Increment Snap (or hold Ctrl)", 26.0f))
                gs.snap_enabled = !gs.snap_enabled;
            ImGui::SameLine(0.0f, 4.0f);
            if (Theme::iconToolbarButton("##tb_grid", EditorIcon::Grid, viewport_3d_.showGrid, "Toggle Reference Grid", 26.0f))
                viewport_3d_.showGrid = !viewport_3d_.showGrid;
            ImGui::SameLine(0.0f, 4.0f);
            if (Theme::iconToolbarButton("##tb_hlp", EditorIcon::Gizmo, viewport_3d_.showHelpers, "Toggle Spatial Helpers", 26.0f))
                viewport_3d_.showHelpers = !viewport_3d_.showHelpers;

            // Compact windows can still reach both game workspaces through the Scene menu.
            const float center_x = std::max(354.0f, vp->Size.x * 0.5f - 252.0f);
            const bool wide = vp->Size.x >= 1000.f;
            const bool compact = vp->Size.x < 1140.f;
            ImGui::SameLine(center_x);
            auto wsTabBtn = [&](const char *label, WorkspaceTab tab, float width = 68.f) {
                const bool active = (workspace_ == tab);
                if (active) ImGui::PushStyleColor(ImGuiCol_Button, Theme::kAccent);
                if (ImGui::Button(label, ImVec2(width, 26.0f))) workspace_ = tab;
                if (active) ImGui::PopStyleColor();
            };
            wsTabBtn("3D", WorkspaceTab::Space3D, compact ? 40.f : 68.f);
            ImGui::SameLine(0.0f, 3.0f);
            wsTabBtn("2D", WorkspaceTab::Space2D, compact ? 40.f : 68.f);
            ImGui::SameLine(0.0f, 3.0f);
            wsTabBtn("Pipeline", WorkspaceTab::Pipeline);
            ImGui::SameLine(0.0f, 3.0f);
            wsTabBtn("Game", WorkspaceTab::GamePreview, compact ? 48.f : 68.f);
            if (wide)
            {
                ImGui::SameLine(0.0f, 3.0f);
                wsTabBtn("AI Game Studio", WorkspaceTab::GameStudio, compact ? 115.f : 128.f);
                ImGui::SameLine(0.0f, 3.0f);
                wsTabBtn("Game Center", WorkspaceTab::GameLibrary, compact ? 98.f : 110.f);
            }

            // Right: Simulation Play/Pause/Restart + One-click Export .gpkg
            const float right_x = std::max(center_x + (wide ? (compact ? 432.f : 537.f) : 222.f), vp->Size.x - 230.f);
            ImGui::SameLine(right_x);
            auto &vfx_playing = preview_playback_.vfx_playing;
            if (Theme::iconToolbarButton("##tb_play", vfx_playing ? EditorIcon::Pause : EditorIcon::Play,
                                         vfx_playing, "Play / Pause VFX & Motion Simulation (Space)", 26.0f))
            {
                vfx_playing = !vfx_playing;
            }
            ImGui::SameLine(0.0f, 3.0f);
            if (Theme::iconToolbarButton("##tb_rst", EditorIcon::Restart, false, "Restart Simulation (t = 0)", 26.0f))
            {
                bottom_panels_.scrubTimelineTo(0.0f);
                vfx_playing = true;
            }
            ImGui::SameLine(0.0f, 10.0f);
            ImGui::PushStyleColor(ImGuiCol_Button, Theme::kAccent);
            if (ImGui::Button("Export .gpkg", ImVec2(118.0f, 26.0f)))
                requestPackageExport();
            ImGui::PopStyleColor();

            ImGui::End();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
        }

        void EditorApp::drawCentralWorkspaceWindow()
        {
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(2.0f, 2.0f));
            const bool open = ImGui::Begin("Viewport", nullptr, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            ImGui::PopStyleVar();
            const bool inspect = open && workspace_ == WorkspaceTab::Pipeline;
            if (!inspect || !pg_regression_) regression_.releaseImages(engine_);
            engine_.render().inspectRoutes(export_rhi_ || (inspect && pg_show_rhi_));
            engine_.render().inspectPasses(inspect && !pg_show_rhi_ && !pg_profiler_ && !pg_regression_ &&
                (pg_thumbnails_ || pg_show_passes_ || !engine_.render().settings().use_pipeline_graph), pg_selected_preview_);
            engine_.render().setGameViewTarget({});
            engine_.render().setEditorViewportOutput({}, false);
            engine_.render().setSuppressPresentOverlays(!open || (workspace_ != WorkspaceTab::GamePreview && !inspect));
            if (!inspect) pg_before_edit_.reset();
            if (!open || workspace_ != WorkspaceTab::Space3D) viewport_3d_.clearPreviewCommands();
            if (!open)
            {
                if (engine_.multiplayer().active()) engine_.multiplayer().close();
                if (engine_.vision().cameraAllowed()) engine_.vision().stop(engine_.world());
                ImGui::End();
                return;
            }

            const ImVec2 avail = ImGui::GetContentRegionAvail();
            if (workspace_ != WorkspaceTab::GamePreview)
            {
                engine_.render().setLogicalViewportSize(0, 0);
                engine_.input().clearViewportMouseMap();
                if (engine_.hasGameUI()) engine_.gameUI().clearViewportInputOverride();
            }
            if (workspace_ == WorkspaceTab::Space3D)
            {
                viewport_3d_.draw(avail, /*game_preview_mode=*/false);
                engine_.render().setEditorViewportOutput(viewport_3d_.ldrTarget(),
                                                         !benchmark_legacy_main_ && ImGui::IsWindowDocked());
            }
            else if (workspace_ == WorkspaceTab::GamePreview)
            {
                drawMultiplayerControls();
                auto &vision = engine_.vision();
                auto &world = engine_.world();
                if (auto *camera = Vision::VisionSystem::requested(world))
                {
                    if (vision.cameraAllowed())
                    {
                        if (ImGui::Button("Stop camera")) vision.stop(world);
                        ImGui::SameLine();
                        ImGui::Text("Camera: %s", camera->status.c_str());
                    }
                    else
                    {
                        if (ImGui::Button("Enable camera"))
                            vision.allowCamera(world, ResourceIO::joinPath(GENESIS_ASSET_DIR, "vision"));
                        ImGui::SameLine();
                        ImGui::TextDisabled("Local face / hand tracking for this preview only");
                    }
                }
                viewport_3d_.draw(ImGui::GetContentRegionAvail(), /*game_preview_mode=*/true);
            }
            else if (workspace_ == WorkspaceTab::Space2D || workspace_ >= WorkspaceTab::GameStudio)
            {
                if (workspace_ == WorkspaceTab::GameStudio) drawGameStudio();
                else if (workspace_ == WorkspaceTab::GameLibrary)
                    game_action_ = game_center_.draw(engine_, current_scene_path_, !undo_redo_.isDirty() &&
                                                     !studio_.running.valid() && !studio_.review);
                else viewport_2d_.draw(avail, viewport_3d_.gizmoSettings());
                if (!benchmark_legacy_main_ && ImGui::IsWindowDocked()) engine_.render().setEditorCanvasOnly();
            }
            else
                drawPipelineGraphCanvas(avail);

            ImGui::End();
        }

        void EditorApp::drawMultiplayerControls()
        {
            const ECS::World &world = engine_.world();
            const auto *pool = world.pool<ECS::MultiplayerSyncComponent>();
            if (!pool || pool->entities().empty()) return;

            auto &net = engine_.multiplayer();
            const auto &s = net.status();
            if (ImGui::Button("Multiplayer")) ImGui::OpenPopup("Network setup");
            ImGui::SameLine();
            if (net.active())
            {
                if (ImGui::Button("Disconnect")) net.close();
                ImGui::SameLine();
            }
            if (!s.message.empty())
                ImGui::TextColored({1.f, .7f, .35f, 1.f}, "%s", s.message.c_str());
            else if (net.active())
                ImGui::Text("%s / %s   TX %u   RX %u   %.0f ms since RX", Net::roleName(s.role),
                            !s.connected ? "waiting" : s.age_ms > 250 ? "stalled" : "connected",
                            s.sent, s.received, s.age_ms);
            else
                ImGui::TextDisabled("Offline   /   %zu sync nodes", pool->entities().size());

            if (!ImGui::BeginPopup("Network setup")) return;
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 360.f);
            const bool zh = ImGui::GetFont()->FindGlyphNoFallback(0x8054) != nullptr;
            ImGui::TextUnformatted(zh ? "双人联机  /  仅限可信网络" : "Two players  /  Trusted networks only");
            ImGui::Separator();
            ImGui::TextUnformatted(zh ? "两端打开同一场景。第一端点 Host。\n第二端填主机地址和相同端口，点 Join。"
                                      : "Open the same scene on both ends. Host on one, then Join using its address and port.");
            ImGui::TextUnformatted(zh ? "同机测试保留 127.0.0.1。\n局域网测试请在两端填主机的局域网 IPv4。"
                                      : "Use 127.0.0.1 on one machine, or the host's LAN IPv4 address on both.");
            ImGui::BeginDisabled(net.active());
            ImGui::SetNextItemWidth(180.f);
            ImGui::InputText("Host IPv4", multiplayer_address_, sizeof(multiplayer_address_));
            ImGui::SetNextItemWidth(180.f);
            ImGui::InputInt("UDP port", &multiplayer_port_, 0, 0);
            const bool host = ImGui::Button("Host", {88, 0});
            ImGui::SameLine();
            const bool join = ImGui::Button("Join", {88, 0});
            ImGui::EndDisabled();
            if ((host || join) && net.open(engine_.world(), host ? Net::Role::Host : Net::Role::Client,
                                           multiplayer_address_, multiplayer_port_))
                ImGui::CloseCurrentPopup();
            if (!s.message.empty()) ImGui::TextColored({1.f, .7f, .35f, 1.f}, "%s", s.message.c_str());
            if (net.active())
            {
                ImGui::Text("Local port %u   /   %u nodes   /   %u rejected", unsigned(s.local_port), s.objects, s.rejected);
                ImGui::TextUnformatted(zh ? "TX / RX 为收发包数，ms 为距上次收包的时间。\n掉线后会自动重连。"
                                          : "TX / RX count sent and received packets. Age is time since last receive. Reconnects automatically.");
            }
            ImGui::TextDisabled("%s", zh ? "Disconnect 或离开 Game 可结束联机。" : "Disconnect or leave Game to go offline.");
            ImGui::PopTextWrapPos();
            ImGui::EndPopup();
        }

        void EditorApp::drawDialogs()
        {
            if (open_save_dialog_) { ImGui::OpenPopup("Save Scene (.scene.json)"); open_save_dialog_ = false; }
            if (open_load_dialog_) { ImGui::OpenPopup("Open Scene (.scene.json)"); open_load_dialog_ = false; }
            if (open_import_gpkg_dialog_) { ImGui::OpenPopup("Import Runtime Asset Package (.gpkg)"); open_import_gpkg_dialog_ = false; }
            if (open_export_dialog_) { ImGui::OpenPopup("Export Runtime Asset Package (.gpkg)"); open_export_dialog_ = false; }
            if (open_about_dialog_) { ImGui::OpenPopup("About Genesis Editor"); open_about_dialog_ = false; }
            if (open_import_error_dialog_) { ImGui::OpenPopup("Cannot Import Package into Editor"); open_import_error_dialog_ = false; }

            if (ImGui::BeginPopupModal("Save Scene (.scene.json)", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
            {
                ImGui::InputText("Scene File Path", dialog_path_buf_, sizeof(dialog_path_buf_));
                if (ImGui::Button("Save", ImVec2(120.0f, 0.0f)))
                {
                    saveCurrentSceneTo(dialog_path_buf_);
                    ImGui::CloseCurrentPopup();
                }
                ImGui::SameLine();
                if (ImGui::Button("Cancel", ImVec2(120.0f, 0.0f))) ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }

            if (ImGui::BeginPopupModal("Open Scene (.scene.json)", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
            {
                ImGui::SetNextItemWidth(440.0f);
                ImGui::InputText("Scene or .gpkg Path", dialog_path_buf_, sizeof(dialog_path_buf_));
                if (ImGui::Button("Open", ImVec2(120.0f, 0.0f)))
                {
                    openSceneFrom(dialog_path_buf_);
                    ImGui::CloseCurrentPopup();
                }
                ImGui::SameLine();
                if (ImGui::Button("Cancel", ImVec2(120.0f, 0.0f))) ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }

            if (ImGui::BeginPopupModal("Import Runtime Asset Package (.gpkg)", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
            {
                ImGui::TextColored(Theme::vec4(Theme::kAccentBright),
                                   "Extracts GENPKG01 into cache and opens its entry scene (Game Preview ready):");
                ImGui::SetNextItemWidth(440.0f);
                ImGui::InputText("Package (.gpkg) Path", dialog_path_buf_, sizeof(dialog_path_buf_));
                ImGui::Spacing();
                if (ImGui::Button("Import & Open", ImVec2(150.0f, 0.0f)))
                {
                    importGpkgForEditing(dialog_path_buf_);
                    ImGui::CloseCurrentPopup();
                }
                ImGui::SameLine();
                if (ImGui::Button("Cancel", ImVec2(120.0f, 0.0f))) ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }

            if (ImGui::BeginPopupModal("Export Runtime Asset Package (.gpkg)", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
            {
                ImGui::TextColored(Theme::vec4(Theme::kAccentBright),
                                   "Compiles 3D + 2D nodes, PBR textures, HDR IBL, scripts & audio into GENPKG01:");
                ImGui::SetNextItemWidth(420.0f);
                ImGui::InputText("Output .gpkg", dialog_path_buf_, sizeof(dialog_path_buf_));
                ImGui::SetNextItemWidth(420.0f);
                ImGui::InputTextWithHint("Optional Source Dir", "Leave empty for clean temp staging...",
                                         export_staging_buf_, sizeof(export_staging_buf_));
                ImGui::Spacing();
                if (ImGui::Button("Export & Verify .gpkg", ImVec2(180.0f, 0.0f)))
                {
                    exportCurrentSceneGpkg(dialog_path_buf_, export_staging_buf_);
                    ImGui::CloseCurrentPopup();
                }
                ImGui::SameLine();
                if (ImGui::Button("Cancel", ImVec2(120.0f, 0.0f))) ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }

            if (ImGui::BeginPopupModal("About Genesis Editor", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
            {
                ImGui::TextColored(Theme::vec4(Theme::kAccentBright), "Genesis Render Standalone Editor (Godot 4 Modern Architecture)");
                ImGui::Separator();
                ImGui::BulletText("Workspaces: 3D | 2D | Pipeline DAG | Game Camera | AI Game Studio | Game Center");
                ImGui::BulletText("Navigation: RMB + WASD/QE Fly | MMB / Alt+LMB Orbit | Shift+MMB Pan | Wheel Zoom | F Focus");
                ImGui::BulletText("Gizmo Tools: Q Select | W Move | E Rotate | R Scale | X World/Local | Ctrl Snap | Esc Cancel");
                ImGui::BulletText("Scene & History: Cmd+Z Undo | Cmd+Shift+Z Redo | Cmd+D Duplicate | Del Delete | Cmd+E Export .gpkg");
                if (ImGui::Button("Close", ImVec2(120.0f, 0.0f))) ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }

            if (ImGui::BeginPopupModal("Cannot Import Package into Editor", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
            {
                ImGui::TextColored(Theme::vec4(Theme::kWarning), "Package is not an editable ECS scene (.scene.json):");
                ImGui::Spacing();
                ImGui::PushTextWrapPos(480.0f);
                ImGui::TextUnformatted(import_error_msg_.c_str());
                ImGui::PopTextWrapPos();
                ImGui::Spacing();
                ImGui::TextDisabled("Tip: Run built-in mini-games with `genesis_player --package <file.gpkg>` or WebGPU Player.");
                ImGui::Spacing();
                if (ImGui::Button("OK", ImVec2(120.0f, 0.0f))) ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }
        }

        void EditorApp::drawStatusBar()
        {
            ImGuiViewport *vp = ImGui::GetMainViewport();
            ImGui::SetNextWindowPos(ImVec2(vp->Pos.x, vp->Pos.y + vp->Size.y - 24.0f));
            ImGui::SetNextWindowSize(ImVec2(vp->Size.x, 24.0f));
            ImGui::SetNextWindowViewport(vp->ID);

            ImGui::PushStyleColor(ImGuiCol_WindowBg, Theme::kBgDarkest);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 3.0f));
            ImGui::Begin("##StatusBar", nullptr,
                         ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                             ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar);

            ImGui::TextDisabled("res:// = %s   |   Selected: %zu   |   Undo Stack: %zu/%zu   |   Hot-Reimports: %llu",
                                asset_root_.c_str(),
                                selection_.count(),
                                undo_redo_.cursor(),
                                undo_redo_.size(),
                                (unsigned long long)asset_bridge_.reimportCount());
            ImGui::End();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
        }

        void EditorApp::handleGlobalShortcuts()
        {
            ImGuiIO &io = ImGui::GetIO();
            if (io.WantTextInput) return;

            const bool mod = io.KeySuper || io.KeyCtrl;
            auto &inp = engine_.input();
            if (mod && ImGui::IsKeyPressed(ImGuiKey_Z))
            {
                if (io.KeyShift) undo_redo_.redo();
                else undo_redo_.undo();
            }
            else if (mod && ImGui::IsKeyPressed(ImGuiKey_Y))
            {
                undo_redo_.redo();
            }
            else if (mod && inp.keyPressed(SDL_SCANCODE_D))
            {
                scene_tree_.duplicateSelection();
            }
            else if (mod && ImGui::IsKeyPressed(ImGuiKey_A))
            {
                scene_tree_.openAddNodePopup(selection_.primaryEntity(engine_.world()));
            }
            else if (mod && inp.keyPressed(SDL_SCANCODE_S))
            {
                if (!current_scene_path_.empty() && !io.KeyShift)
                    saveCurrentSceneTo(current_scene_path_);
                else
                {
                    const std::string def = ResourceIO::joinPath(asset_root_, "scenes/custom_scene.scene.json");
                    std::snprintf(dialog_path_buf_, sizeof(dialog_path_buf_), "%s", def.c_str());
                    open_save_dialog_ = true;
                }
            }
            else if (mod && inp.keyPressed(SDL_SCANCODE_I))
            {
                const std::string def = ResourceIO::joinPath(asset_root_, "packages/particles_replica.gpkg");
                std::snprintf(dialog_path_buf_, sizeof(dialog_path_buf_), "%s", def.c_str());
                open_import_gpkg_dialog_ = true;
            }
            else if (mod && inp.keyPressed(SDL_SCANCODE_E))
                requestPackageExport();
            else if (workspace_ != WorkspaceTab::GamePreview &&
                     (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace)))
            {
                if (!ImGui::GetCurrentContext()->NavWindow ||
                    std::string(ImGui::GetCurrentContext()->NavWindow->Name) != "Material Graph")
                    scene_tree_.deleteSelection();
            }
            else if (workspace_ != WorkspaceTab::GamePreview && ImGui::IsKeyPressed(ImGuiKey_Space))
            {
                preview_playback_.vfx_playing = !preview_playback_.vfx_playing;
            }
        }

        int EditorApp::executeAutomatedSelfTest(const EditorLaunchOptions &options)
        {
            std::printf("[SelfTest] Running Genesis Editor automated verification on backend '%s'...\n",
                        RHI::backendTypeName(engine_.device()->backend()));

            // 1. Build 1:1 `3d particles` replica + add a 2D HUD label + Cylinder/Capsule meshes to verify mixed export!
            const auto st = SceneTemplates::buildOriginalParticlesReplica(engine_, uids_, asset_root_);
            applyCameraPersistState(st);

            // Step 30 frames of simulation & rendering (validates HDR->LDR viewport + particles + 3D labels)
            for (int f = 0; f < 24; ++f)
            {
                bottom_panels_.tick(1.0f / 60.0f, true);
                if (!engine_.tick()) break;
            }

            if (!options.screenshot_path.empty())
                engine_.saveScreenshot(options.screenshot_path);

            // 2. Test dynamic component add + [X] remove + Undo/Redo
            ECS::Entity fount = engine_.world().findEntity("Particle Fountain");
            if (!fount.valid())
            {
                std::fprintf(stderr, "[SelfTest] FAIL: Particle Fountain missing\n");
                return 10;
            }
            const auto *tag_desc = findComponentDescriptor("tag");
            tag_desc->add_default(engine_, fount);
            if (!tag_desc->has(engine_, fount)) return 11;
            const auto snap = tag_desc->capture_json(engine_, fount);
            tag_desc->remove(engine_, fount);
            if (tag_desc->has(engine_, fount)) return 12;
            tag_desc->restore_json(engine_, fount, snap);
            if (!tag_desc->has(engine_, fount)) return 13;
            tag_desc->remove(engine_, fount);

            // 3. Export `.gpkg` and verify `engine.loadAssetPackage` + `Scene::loadFromFile` roundtrip!
            const fs::path tmp_gpkg = fs::temp_directory_path() /
                                      ("genesis_editor_selftest_" +
                                       std::string(RHI::backendTypeName(engine_.device()->backend())) + ".gpkg");
            if (!exportCurrentSceneGpkg(tmp_gpkg.string()))
            {
                std::fprintf(stderr, "[SelfTest] FAIL: exportCurrentSceneGpkg failed\n");
                return 14;
            }
            if (!importGpkgForEditing(tmp_gpkg.string()))
            {
                std::fprintf(stderr, "[SelfTest] FAIL: importGpkgForEditing roundtrip failed\n");
                return 15;
            }
            std::error_code ec;
            fs::remove(tmp_gpkg, ec);

            std::printf("[SelfTest] PASS on backend '%s'!\n", RHI::backendTypeName(engine_.device()->backend()));
            return 0;
        }

        void EditorApp::saveEntityAsPrefab(ECS::Entity root)
        {
            ECS::World &world = engine_.world();
            if (!root.valid() || !world.isAlive(root)) return;
            std::string slug = world.entityName(root);
            for (char &c : slug)
                c = std::isalnum((unsigned char)c) ? (char)std::tolower((unsigned char)c) : '_';
            if (slug.empty()) slug = "prefab";
            const fs::path dst = fs::path(asset_root_) / "prefabs" / (slug + ".prefab.json");
            std::string err;
            if (!Scene::savePrefabToFile(engine_, root, dst.string(), asset_root_, world.entityName(root), &err))
            {
                bottom_panels_.addLog(LogSeverity::Error, "Save Prefab failed: " + err);
                return;
            }
            const std::string rel = "prefabs/" + slug + ".prefab.json";
            auto &pi = world.addComponent<ECS::PrefabInstanceComponent>(root);
            pi.source = rel;
            pi.overrides = nlohmann::json::object();
            // Reload in place to establish deterministic PrefabMemberComponent paths.
            if (Scene::revertInstanceFromPrefab(engine_, root, asset_root_, &err))
            {
                ensureWorldEditorMeta(world, uids_);
                selection_.selectSingle(uidOf(world, root));
            }
            undo_redo_.markExplicitDirty();
            if (engine_.hasAssets()) engine_.assets().scan();
            bottom_panels_.addLog(LogSeverity::Success, "Saved Prefab -> " + rel);
        }

        void EditorApp::instantiatePrefabFromPath(const std::string &path, ECS::Entity parent)
        {
            ECS::World &world = engine_.world();
            const auto pr = Scene::instantiatePrefabFromFile(engine_, path, asset_root_, parent);
            if (!pr.ok || !pr.root.valid())
            {
                bottom_panels_.addLog(LogSeverity::Error, "Instantiate Prefab failed: " + pr.error);
                return;
            }
            ensureWorldEditorMeta(world, uids_);
            const uint64_t spawned_uid = uidOf(world, pr.root);
            const uint64_t parent_uid = parent.valid() ? uidOf(world, parent) : 0;
            const std::string spawned_name = world.entityName(pr.root);
            const std::string src_path = path;
            selection_.selectSingle(spawned_uid);
            Engine *eng = &engine_;
            UidGenerator *uids = &uids_;
            SelectionManager *sel = &selection_;
            const std::string aroot = asset_root_;
            undo_redo_.push(
                "Instantiate Prefab " + spawned_name,
                [eng, sel, spawned_uid]() {
                    ECS::Entity cur = findEntityByUid(eng->world(), spawned_uid);
                    if (cur.valid())
                    {
                        eng->world().destroyEntity(cur);
                        sel->clear();
                    }
                },
                [eng, uids, sel, src_path, spawned_name, spawned_uid, parent_uid, aroot]() {
                    ECS::Entity p = parent_uid ? findEntityByUid(eng->world(), parent_uid) : ECS::nullEntity();
                    const auto r = Scene::instantiatePrefabFromFile(*eng, src_path, aroot, p, spawned_name);
                    if (r.ok && r.root.valid())
                    {
                        ensureWorldEditorMeta(eng->world(), *uids);
                        if (auto *m = metaOf(eng->world(), r.root)) m->uid = spawned_uid;
                        sel->selectSingle(spawned_uid);
                    }
                });
            bottom_panels_.addLog(LogSeverity::Success, "Instantiated Prefab: " + world.entityName(pr.root));
        }

        void EditorApp::saveEntityAsVfx(ECS::Entity root)
        {
            ECS::World &world = engine_.world();
            if (!root.valid() || !world.isAlive(root)) return;
            std::string slug = world.entityName(root);
            for (char &c : slug)
                c = std::isalnum((unsigned char)c) ? (char)std::tolower((unsigned char)c) : '_';
            if (slug.empty()) slug = "vfx_effect";
            const fs::path dst = fs::path(asset_root_) / "vfx" / (slug + ".vfx.json");
            std::string err;
            if (!Particles::saveVfxToFile(world, root, dst.string(), asset_root_, world.entityName(root), &err))
            {
                bottom_panels_.addLog(LogSeverity::Error, "Save VFX Asset failed: " + err);
                return;
            }
            const std::string rel = "vfx/" + slug + ".vfx.json";
            if (auto *pe = world.getComponent<ECS::ParticleEmitterComponent>(root)) pe->vfx_asset = rel;
            if (engine_.hasAssets()) engine_.assets().scan();
            bottom_panels_.addLog(LogSeverity::Success, "Saved VFX Asset -> " + rel);
        }

        void EditorApp::instantiateVfxFromPath(const std::string &path, ECS::Entity parent,
                                               const Math::Vec3 *override_pos)
        {
            ECS::World &world = engine_.world();
            const auto res = Particles::instantiateVfxFromFile(world, path, asset_root_, parent, "", override_pos);
            if (!res.ok || !res.root.valid())
            {
                bottom_panels_.addLog(LogSeverity::Error, "Instantiate VFX failed: " + res.error);
                return;
            }
            ensureWorldEditorMeta(world, uids_);
            engine_.particles().restartHierarchy(world, res.root);
            const uint64_t spawned_uid = uidOf(world, res.root);
            const uint64_t parent_uid = parent.valid() ? uidOf(world, parent) : 0;
            const std::string spawned_name = world.entityName(res.root);
            const std::string src_path = path;
            const std::string aroot = asset_root_;
            const bool has_pos = override_pos != nullptr;
            const Math::Vec3 pos = has_pos ? *override_pos : Math::Vec3(0.0f);
            selection_.selectSingle(spawned_uid);
            Engine *eng = &engine_;
            UidGenerator *uids = &uids_;
            SelectionManager *sel = &selection_;
            undo_redo_.push("Instantiate VFX " + spawned_name,
                [eng, sel, spawned_uid]() {
                    ECS::Entity cur = findEntityByUid(eng->world(), spawned_uid);
                    if (cur.valid()) { eng->world().destroyEntity(cur); sel->clear(); }
                },
                [eng, uids, sel, src_path, spawned_name, spawned_uid, parent_uid, aroot, has_pos, pos]() {
                    ECS::Entity p = parent_uid ? findEntityByUid(eng->world(), parent_uid) : ECS::nullEntity();
                    const auto r = Particles::instantiateVfxFromFile(eng->world(), src_path, aroot, p, spawned_name,
                                                                     has_pos ? &pos : nullptr);
                    if (r.ok && r.root.valid())
                    {
                        ensureWorldEditorMeta(eng->world(), *uids);
                        if (auto *m = metaOf(eng->world(), r.root)) m->uid = spawned_uid;
                        eng->particles().restartHierarchy(eng->world(), r.root);
                        sel->selectSingle(spawned_uid);
                    }
                });
            bottom_panels_.addLog(LogSeverity::Success, "Instantiated VFX Asset: " + spawned_name);
        }

        void EditorApp::spawnVfxTemplateInteractive(int template_id)
        {
            if (template_id < 0 || template_id >= (int)Particles::kVfxTemplateCount) return;
            const auto tpl = (Particles::VfxTemplate)template_id;
            ECS::World &world = engine_.world();
            const Math::Vec3 pos(0.0f, 0.5f, 0.0f);
            const auto res = Particles::instantiateVfxTemplate(world, tpl, ECS::nullEntity(), "", pos);
            if (!res.ok || !res.root.valid()) return;
            ensureWorldEditorMeta(world, uids_);
            engine_.particles().restartHierarchy(world, res.root);
            const uint64_t spawned_uid = uidOf(world, res.root);
            const std::string spawned_name = world.entityName(res.root);
            selection_.selectSingle(spawned_uid);
            Engine *eng = &engine_;
            UidGenerator *uids = &uids_;
            SelectionManager *sel = &selection_;
            undo_redo_.push("Create VFX " + spawned_name,
                [eng, sel, spawned_uid]() {
                    ECS::Entity cur = findEntityByUid(eng->world(), spawned_uid);
                    if (cur.valid()) { eng->world().destroyEntity(cur); sel->clear(); }
                },
                [eng, uids, sel, tpl, spawned_name, spawned_uid, pos]() {
                    const auto r = Particles::instantiateVfxTemplate(eng->world(), tpl, ECS::nullEntity(), spawned_name, pos);
                    if (r.ok && r.root.valid())
                    {
                        ensureWorldEditorMeta(eng->world(), *uids);
                        if (auto *m = metaOf(eng->world(), r.root)) m->uid = spawned_uid;
                        eng->particles().restartHierarchy(eng->world(), r.root);
                        sel->selectSingle(spawned_uid);
                    }
                });
            bottom_panels_.addLog(LogSeverity::Success, "Spawned VFX Combo: " + spawned_name);
        }

        void EditorApp::saveEntityAnimGraph(ECS::Entity entity)
        {
            ECS::World &world = engine_.world();
            if (!entity.valid() || !world.isAlive(entity)) return;
            auto *at = world.getComponent<ECS::AnimationTreeComponent>(entity);
            if (!at || !at->tree.root)
            {
                bottom_panels_.addLog(LogSeverity::Warning, "Selected entity has no AnimationTree root to save");
                return;
            }
            std::string slug = world.entityName(entity);
            for (char &c : slug)
                c = std::isalnum((unsigned char)c) ? (char)std::tolower((unsigned char)c) : '_';
            if (slug.empty()) slug = "character";
            const fs::path dst = fs::path(asset_root_) / "animations" / (slug + ".animgraph.json");
            std::string err;
            if (!Animation::saveTree(dst.string(), at->tree, &err))
            {
                bottom_panels_.addLog(LogSeverity::Error, "Save Animation Graph failed: " + err);
                return;
            }
            const std::string rel = "animations/" + slug + ".animgraph.json";
            at->tree.graph_asset = rel;
            if (engine_.hasAssets()) engine_.assets().scan();
            bottom_panels_.addLog(LogSeverity::Success, "Saved Animation Graph -> " + rel);
        }

        void EditorApp::applyAnimGraphFromPath(const std::string &path, ECS::Entity target)
        {
            ECS::World &world = engine_.world();
            if (!target.valid() || !world.isAlive(target))
            {
                world.each<ECS::AnimationPlayerComponent>([&](ECS::Entity e, ECS::AnimationPlayerComponent &) {
                    if (!target.valid()) target = e;
                });
            }
            if (!target.valid())
            {
                bottom_panels_.addLog(LogSeverity::Warning, "Select an animated character before applying .animgraph.json");
                return;
            }
            if (engine_.hasAnimation() && !world.hasComponent<ECS::AnimationPlayerComponent>(target))
                engine_.animation().setupModel(world, target);
            auto *at = world.getComponent<ECS::AnimationTreeComponent>(target);
            if (!at) at = &world.addComponent<ECS::AnimationTreeComponent>(target);
            const auto *adesc = findComponentDescriptor("animation_tree");
            const std::string before = adesc ? adesc->capture_json(engine_, target).dump() : std::string();
            std::string err;
            if (!Animation::loadTreeFromResource(path, asset_root_, at->tree, &err))
            {
                bottom_panels_.addLog(LogSeverity::Error, "Load Animation Graph failed: " + err);
                return;
            }
            std::error_code ec;
            const fs::path rel = fs::relative(fs::path(path), fs::path(asset_root_), ec);
            at->tree.graph_asset = (!ec && !rel.empty() && rel.native().rfind("..", 0) != 0)
                ? rel.generic_string() : path;
            at->enabled = true;
            at->tree.active = true;
            if (auto *ap = world.getComponent<ECS::AnimationPlayerComponent>(target); ap && ap->library)
            {
                at->tree.setLibrary(ap->library.get());
                ap->synced_clip_events_revision = 0;
                if (auto *sm = Animation::findStateMachine(at->tree.root))
                {
                    if (!at->tree.initial_state.empty()) sm->start(at->tree.initial_state, *ap->library);
                    else if (!sm->states.empty()) sm->start(sm->states.front().name, *ap->library);
                }
            }
            if (adesc && !before.empty())
            {
                const std::string after = adesc->capture_json(engine_, target).dump();
                const uint64_t uid = uidOf(world, target);
                Engine *eng = &engine_;
                undo_redo_.push("Apply Animation Graph",
                    [eng, uid, before]() { findComponentDescriptor("animation_tree")->restore_json(*eng, findEntityByUid(eng->world(), uid), nlohmann::json::parse(before, nullptr, false)); },
                    [eng, uid, after]()  { findComponentDescriptor("animation_tree")->restore_json(*eng, findEntityByUid(eng->world(), uid), nlohmann::json::parse(after, nullptr, false)); });
            }
            ImGui::SetWindowFocus("Animation Editor");
            bottom_panels_.addLog(LogSeverity::Success, "Applied Animation Graph -> " + world.entityName(target));
        }

        void EditorApp::saveEntityBehaviorTree(ECS::Entity entity)
        {
            ECS::World &world = engine_.world();
            if (!entity.valid() || !world.isAlive(entity)) return;
            auto *bt = world.getComponent<ECS::BehaviorTreeComponent>(entity);
            if (!bt || !bt->tree.root)
            {
                bottom_panels_.addLog(LogSeverity::Warning, "Selected entity has no BehaviorTree root to save");
                return;
            }
            std::string slug = world.entityName(entity);
            for (char &c : slug)
                c = std::isalnum((unsigned char)c) ? (char)std::tolower((unsigned char)c) : '_';
            if (slug.empty()) slug = "agent";
            const fs::path dst = fs::path(asset_root_) / "ai" / (slug + ".bt.json");
            std::string err;
            if (!Navigation::saveBehaviorTree(dst.string(), bt->tree, &err))
            {
                bottom_panels_.addLog(LogSeverity::Error, "Save BehaviorTree failed: " + err);
                return;
            }
            const std::string rel = "ai/" + slug + ".bt.json";
            bt->tree_asset = rel;
            if (engine_.hasAssets()) engine_.assets().scan();
            bottom_panels_.addLog(LogSeverity::Success, "Saved BehaviorTree -> " + rel);
        }

        void EditorApp::applyBehaviorTreeFromPath(const std::string &path, ECS::Entity target)
        {
            ECS::World &world = engine_.world();
            if (!target.valid() || !world.isAlive(target))
            {
                world.each<ECS::NavAgentComponent>([&](ECS::Entity e, ECS::NavAgentComponent &) {
                    if (!target.valid()) target = e;
                });
            }
            if (!target.valid())
            {
                bottom_panels_.addLog(LogSeverity::Warning, "Select an agent entity before applying .bt.json");
                return;
            }
            auto *bt = world.getComponent<ECS::BehaviorTreeComponent>(target);
            if (!bt) bt = &world.addComponent<ECS::BehaviorTreeComponent>(target);
            const auto *bdesc = findComponentDescriptor("behavior_tree");
            const std::string before = bdesc ? bdesc->capture_json(engine_, target).dump() : std::string();
            std::string err;
            if (!Navigation::loadBehaviorTreeFromResource(path, asset_root_, bt->tree, &err))
            {
                bottom_panels_.addLog(LogSeverity::Error, "Load BehaviorTree failed: " + err);
                return;
            }
            std::error_code ec;
            const fs::path rel = fs::relative(fs::path(path), fs::path(asset_root_), ec);
            bt->tree_asset = (!ec && !rel.empty() && rel.native().rfind("..", 0) != 0) ? rel.generic_string() : path;
            bt->enabled = true;
            bt->active = true;
            if (bdesc && !before.empty())
            {
                const std::string after = bdesc->capture_json(engine_, target).dump();
                const uint64_t uid = uidOf(world, target);
                Engine *eng = &engine_;
                undo_redo_.push("Apply BehaviorTree",
                    [eng, uid, before]() { findComponentDescriptor("behavior_tree")->restore_json(*eng, findEntityByUid(eng->world(), uid), nlohmann::json::parse(before, nullptr, false)); },
                    [eng, uid, after]()  { findComponentDescriptor("behavior_tree")->restore_json(*eng, findEntityByUid(eng->world(), uid), nlohmann::json::parse(after, nullptr, false)); });
            }
            ImGui::SetWindowFocus("AI & Nav Editor");
            bottom_panels_.addLog(LogSeverity::Success, "Applied BehaviorTree -> " + world.entityName(target));
        }

        void EditorApp::applyPrefabInstance(ECS::Entity root)
        {
            std::string err;
            if (!Scene::applyInstanceToPrefab(engine_, root, asset_root_, &err))
            {
                bottom_panels_.addLog(LogSeverity::Error, "Apply Prefab failed: " + err);
                return;
            }
            ensureWorldEditorMeta(engine_.world(), uids_);
            if (engine_.hasAssets()) engine_.assets().scan();
            undo_redo_.markExplicitDirty();
            bottom_panels_.addLog(LogSeverity::Success, "Applied overrides to Prefab and synced instances");
        }

        void EditorApp::revertPrefabInstance(ECS::Entity root)
        {
            std::string err;
            if (!Scene::revertInstanceFromPrefab(engine_, root, asset_root_, &err))
            {
                bottom_panels_.addLog(LogSeverity::Error, "Revert Prefab failed: " + err);
                return;
            }
            ensureWorldEditorMeta(engine_.world(), uids_);
            selection_.selectSingle(uidOf(engine_.world(), root));
            undo_redo_.markExplicitDirty();
            bottom_panels_.addLog(LogSeverity::Info, "Reverted Prefab instance to source defaults");
        }

        void EditorApp::unpackPrefabInstance(ECS::Entity root)
        {
            if (Scene::unpackPrefab(engine_.world(), root))
            {
                undo_redo_.markExplicitDirty();
                bottom_panels_.addLog(LogSeverity::Info, "Unpacked Prefab into ordinary scene nodes");
            }
        }

    } // namespace Editor
} // namespace Genesis
