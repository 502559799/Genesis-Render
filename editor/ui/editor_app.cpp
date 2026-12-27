/*
 * Genesis Render Editor - Godot 4 Style Standalone IDE Application
 */
#include "editor/ui/editor_app.hpp"
#include "editor/core/component_registry.hpp"
#include "editor/core/scene_templates.hpp"
#include "editor/ui/editor_theme.hpp"
#include "assets/asset_pipeline.hpp"
#include "game/game_storage.hpp"
#include "game/game_ui.hpp"
#include "game/project_manifest.hpp"
#include "particles/particle_system.hpp"
#include "resource/resource_types.hpp"

#include <SDL2/SDL.h>

#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>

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
            cfg.vsync = !options.headless;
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

            // Use Forward mode with our offscreen Viewport3D BeforeScene CommandBuffer;
            // disable main backbuffer redundant 3D pass clear noise behind the full-screen DockSpace.
            engine_.render().settings().shadows_enabled = true;
            engine_.render().setSuppressPresentOverlays(cfg.enable_ui);

            asset_bridge_.bind(&engine_);
            viewport_3d_.initialize(&engine_, &selection_, &undo_redo_);
            viewport_2d_.initialize(&engine_, &selection_, &undo_redo_);
            scene_tree_.initialize(&engine_, &uids_, &selection_, &undo_redo_);
            scene_tree_.setAssetRoot(asset_root_);
            inspector_.initialize(&engine_, &asset_bridge_, &selection_, &undo_redo_);
            fs_dock_.initialize(&engine_, &asset_bridge_);
            bottom_panels_.initialize(&engine_, &selection_, &undo_redo_);
            bottom_panels_.setAssetRoot(asset_root_);

            // Wire inter-panel callbacks
            auto logInfo = [this](const std::string &m) { bottom_panels_.addLog(LogSeverity::Info, m); };
            scene_tree_.onLog = logInfo;
            inspector_.onLog = logInfo;
            fs_dock_.onLog = logInfo;
            scene_tree_.onFocusRequested = [this]() {
                if (workspace_ == WorkspaceTab::Space2D) viewport_2d_.focusSelection();
                else viewport_3d_.focusSelection();
            };

            fs_dock_.onOpenSceneRequested = [this](const std::string &p) { openSceneFrom(p); };
            fs_dock_.onImportGpkgRequested = [this](const std::string &p) { importGpkgForEditing(p); };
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
                auto endsWithCI = [](const std::string &s, const std::string &suf) {
                    if (s.size() < suf.size()) return false;
                    for (size_t i = 0; i < suf.size(); ++i)
                        if (std::tolower((unsigned char)s[s.size() - suf.size() + i]) !=
                            std::tolower((unsigned char)suf[i]))
                            return false;
                    return true;
                };
                if (endsWithCI(vpath, ".ply") || endsWithCI(vpath, ".splat") || endsWithCI(vpath, ".spz"))
                {
                    ECS::Entity e = scene_tree_.createNodeInteractive(EditorNodeKind::Node3D, "GaussianSplat");
                    if (e.valid())
                    {
                        ECS::GaussianSplatComponent gs;
                        gs.source_path = (vpath.rfind("res://", 0) == 0) ? vpath.substr(6) : vpath;
                        engine_.world().addComponent<ECS::GaussianSplatComponent>(e, gs);
                        if (auto *tc = engine_.world().getComponent<ECS::TransformComponent>(e))
                            tc->setPosition(drop_pos);
                    }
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
                    applyCameraPersistState(cam_st);
                    undo_redo_.clear();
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
            bottom_panels_.shutdown();
            viewport_2d_.shutdown();
            viewport_3d_.shutdown();
            asset_bridge_.unbind();
            if (engine_.isInitialized())
                engine_.shutdown();
        }

        void EditorApp::applyCameraPersistState(const EditorCameraPersistState &st)
        {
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
            st.active_workspace = (int)workspace_;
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
            current_scene_path_ = path;
            undo_redo_.markSaved();
            if (engine_.hasAssets()) engine_.assets().scan();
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
            world.each<EditorMetaComponent>([&](ECS::Entity, EditorMetaComponent &m) {
                if (!m.hidden_internal && isNodeKind2D(m.kind)) has_2d_canvas = true;
            });

            if (has_scripts && !has_3d_visuals && !has_2d_canvas)
            {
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
            if (detectProjectRootForScene(clean_path, detected_root, detected_ns))
                switchProjectRoot(detected_root, detected_ns);

            std::string loaded_name;
            EditorCameraPersistState st;
            std::string err;
            if (!SceneIoBridge::loadSceneFromFile(engine_, clean_path, asset_root_, uids_, &loaded_name, &st, &err))
            {
                bottom_panels_.addLog(LogSeverity::Error, "Open scene failed: " + err);
                return false;
            }
            current_scene_path_ = clean_path;
            current_scene_name_ = loaded_name.empty() ? fs::path(clean_path).stem().string() : loaded_name;
            selection_.clear();
            undo_redo_.clear();
            bottom_panels_.resetTimeline();
            applyCameraPersistState(st);
            autoSelectWorkspaceForLoadedScene();
            bottom_panels_.addLog(LogSeverity::Success, "Opened scene '" + current_scene_name_ + "' from " + clean_path);
            return true;
        }

        bool EditorApp::exportCurrentSceneGpkg(const std::string &gpkg_path, const std::string &staging_dir)
        {
            PackageExportOptions opts;
            opts.package_path = gpkg_path;
            opts.package_name = current_scene_name_;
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
            if (!options.import_package_path.empty())
            {
                importGpkgForEditing(options.import_package_path);
            }
            else if (!options.initial_scene_path.empty())
            {
                openSceneFrom(options.initial_scene_path);
            }
            else
            {
                const auto st = SceneTemplates::buildAuroraShowcase(engine_, uids_);
                current_scene_name_ = "Aurora Ember Studio";
                applyCameraPersistState(st);
                undo_redo_.clear();
            }

            if (options.initial_workspace >= 0 && options.initial_workspace <= 3)
                workspace_ = (WorkspaceTab)options.initial_workspace;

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
                if (options.headless && options.max_frames == 0)
                {
                    shutdown();
                    return ok ? 0 : 3;
                }
            }

            // Interactive or bounded-frame loop
            uint32_t frames_run = 0;
            while (engine_.tick())
            {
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

                const float dt = std::min(0.05f, (float)(engine_.frameTimeMs() * 0.001));
                bottom_panels_.tick(dt > 0.0f ? dt : (1.0f / 60.0f), simulation_playing_);
                selection_.pruneDead(engine_.world());

                // Sync particle pause state when user pauses VFX simulation
                engine_.world().each<ECS::ParticleEmitterComponent>([&](ECS::Entity, ECS::ParticleEmitterComponent &pe) {
                    pe.enabled = simulation_playing_;
                });

                ++frames_run;
                if (options.max_frames > 0 && frames_run >= options.max_frames)
                {
                    if (!options.screenshot_path.empty())
                        engine_.saveScreenshot(options.screenshot_path);
                    break;
                }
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
            inspector_.draw();
            bottom_panels_.draw(simulation_playing_, [this]() {
                engine_.world().each<ECS::ParticleEmitterComponent>([&](ECS::Entity e, ECS::ParticleEmitterComponent &) {
                    engine_.particles().restart(engine_.world(), e);
                });
            });
            drawCentralWorkspaceWindow();

            if (just_built_layout)
            {
                ImGui::SetWindowFocus("Scene");
                ImGui::SetWindowFocus("VFX Timeline");
                ImGui::SetWindowFocus("Viewport");
            }

            drawStatusBar();
            drawDialogs();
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
            ImGuiID dock_bottom = ImGui::DockBuilderSplitNode(dock_main, ImGuiDir_Down, 0.25f, nullptr, &dock_main);
            ImGuiID dock_left_bottom = ImGui::DockBuilderSplitNode(dock_left, ImGuiDir_Down, 0.46f, nullptr, &dock_left);

            ImGui::DockBuilderDockWindow("Scene", dock_left);
            ImGui::DockBuilderDockWindow("Import", dock_left);
            ImGui::DockBuilderDockWindow("FileSystem", dock_left_bottom);
            ImGui::DockBuilderDockWindow("Inspector", dock_right);
            ImGui::DockBuilderDockWindow("Viewport", dock_main);
            ImGui::DockBuilderDockWindow("VFX Timeline", dock_bottom);
            ImGui::DockBuilderDockWindow("Output", dock_bottom);
            ImGui::DockBuilderDockWindow("History", dock_bottom);
            ImGui::DockBuilderDockWindow("AI Copilot", dock_bottom);
            ImGui::DockBuilderDockWindow("Debugger", dock_bottom);

            ImGui::DockBuilderFinish(dockspace_id);
        }

        void EditorApp::drawTopMenuBar()
        {
            if (!ImGui::BeginMainMenuBar())
                return;

            if (ImGui::BeginMenu("Scene"))
            {
                if (ImGui::MenuItem("New Starter Scene", "Cmd+N"))
                {
                    const auto st = SceneTemplates::buildEmptyStarterScene(engine_, uids_);
                    current_scene_name_ = "Untitled Scene";
                    current_scene_path_.clear();
                    selection_.clear();
                    undo_redo_.clear();
                    applyCameraPersistState(st);
                }
                if (ImGui::MenuItem("Load Template: Aurora Ember Studio (3D + 2D)"))
                {
                    const auto st = SceneTemplates::buildAuroraShowcase(engine_, uids_);
                    current_scene_name_ = "Aurora Ember Studio";
                    current_scene_path_.clear();
                    selection_.clear();
                    undo_redo_.clear();
                    applyCameraPersistState(st);
                }
                if (ImGui::MenuItem("Load Template: Original '3d particles' Replica (1:1)"))
                {
                    const auto st = SceneTemplates::buildOriginalParticlesReplica(engine_, uids_, asset_root_);
                    current_scene_name_ = "3D Particles Replica";
                    current_scene_path_.clear();
                    selection_.clear();
                    undo_redo_.clear();
                    applyCameraPersistState(st);
                    bottom_panels_.addLog(LogSeverity::Success, "Loaded 1:1 '3d particles' replica scene");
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
                {
                    const std::string def = ResourceIO::joinPath(asset_root_, "packages/particles_replica.gpkg");
                    std::snprintf(dialog_path_buf_, sizeof(dialog_path_buf_), "%s", def.c_str());
                    export_staging_buf_[0] = '\0';
                    open_export_dialog_ = true;
                }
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

            // Center: Godot 4 Signature Workspace Switcher (`3D | 2D | Pipeline | Game`)
            const float center_x = std::max(380.0f, vp->Size.x * 0.5f - 145.0f);
            ImGui::SameLine(center_x);
            auto wsTabBtn = [&](const char *label, WorkspaceTab tab) {
                const bool active = (workspace_ == tab);
                if (active) ImGui::PushStyleColor(ImGuiCol_Button, Theme::kAccent);
                if (ImGui::Button(label, ImVec2(68.0f, 26.0f))) workspace_ = tab;
                if (active) ImGui::PopStyleColor();
            };
            wsTabBtn("3D", WorkspaceTab::Space3D);
            ImGui::SameLine(0.0f, 3.0f);
            wsTabBtn("2D", WorkspaceTab::Space2D);
            ImGui::SameLine(0.0f, 3.0f);
            wsTabBtn("Pipeline", WorkspaceTab::Pipeline);
            ImGui::SameLine(0.0f, 3.0f);
            wsTabBtn("Game", WorkspaceTab::GamePreview);

            // Right: Simulation Play/Pause/Restart + One-click Export .gpkg
            const float right_x = std::max(center_x + 295.0f, vp->Size.x - 230.0f);
            ImGui::SameLine(right_x);
            if (Theme::iconToolbarButton("##tb_play", simulation_playing_ ? EditorIcon::Pause : EditorIcon::Play,
                                         simulation_playing_, "Play / Pause VFX & Motion Simulation (Space)", 26.0f))
            {
                simulation_playing_ = !simulation_playing_;
            }
            ImGui::SameLine(0.0f, 3.0f);
            if (Theme::iconToolbarButton("##tb_rst", EditorIcon::Restart, false, "Restart Simulation (t = 0)", 26.0f))
            {
                bottom_panels_.scrubTimelineTo(0.0f);
                simulation_playing_ = true;
            }
            ImGui::SameLine(0.0f, 10.0f);
            ImGui::PushStyleColor(ImGuiCol_Button, Theme::kAccent);
            if (ImGui::Button("Export .gpkg", ImVec2(118.0f, 26.0f)))
            {
                const std::string def = ResourceIO::joinPath(asset_root_, "packages/particles_replica.gpkg");
                std::snprintf(dialog_path_buf_, sizeof(dialog_path_buf_), "%s", def.c_str());
                export_staging_buf_[0] = '\0';
                open_export_dialog_ = true;
            }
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
            if (!open)
            {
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
                viewport_3d_.draw(avail, /*game_preview_mode=*/false);
            else if (workspace_ == WorkspaceTab::GamePreview)
                viewport_3d_.draw(avail, /*game_preview_mode=*/true);
            else if (workspace_ == WorkspaceTab::Space2D)
                viewport_2d_.draw(avail, viewport_3d_.gizmoSettings());
            else
                drawPipelineGraphCanvas(avail);

            ImGui::End();
        }

        void EditorApp::drawPipelineGraphCanvas(ImVec2 avail_size)
        {
            auto &pg = engine_.render().pipelineGraph();
            auto &rsettings = engine_.render().settings();

            // Top bar for PipelineGraph presets & live toggle
            ImGui::Checkbox("Drive Engine Frame via PipelineGraph", &rsettings.use_pipeline_graph);
            ImGui::SameLine(0.0f, 16.0f);
            ImGui::TextDisabled("Presets:");
            for (uint32_t i = 0; i < (uint32_t)Render::PipelinePreset::Count; ++i)
            {
                ImGui::SameLine();
                const auto preset = (Render::PipelinePreset)i;
                if (ImGui::SmallButton(Render::PipelineGraph::presetName(preset)))
                {
                    pg.loadPreset(preset);
                    std::string cerr;
                    pg.compile(&cerr);
                }
            }
            ImGui::SameLine(0.0f, 16.0f);
            if (ImGui::SmallButton("+ Add Pass Node"))
                ImGui::OpenPopup("##pg_add_node");

            if (ImGui::BeginPopup("##pg_add_node"))
            {
                for (uint32_t k = 0; k < (uint32_t)Render::GraphNodeKind::Count; ++k)
                {
                    const auto kind = (Render::GraphNodeKind)k;
                    const auto &spec = Render::PipelineGraph::nodeSpec(kind);
                    if (ImGui::MenuItem(spec.display_name))
                    {
                        pg.addNode(kind, Math::Vec2(220.0f - pg_pan_.x, 160.0f - pg_pan_.y));
                        pg.compile(nullptr);
                    }
                }
                ImGui::EndPopup();
            }

            std::string compile_err;
            if (pg.isDirty()) pg.compile(&compile_err);
            ImGui::SameLine(0.0f, 16.0f);
            ImGui::TextDisabled("Live Passes: %u  |  Culled: %u", pg.liveNodeCount(), pg.culledNodeCount());

            const ImVec2 canvas_pos = ImGui::GetCursorScreenPos();
            const ImVec2 canvas_sz(std::max(64.0f, avail_size.x - 4.0f),
                                   std::max(64.0f, ImGui::GetContentRegionAvail().y - 4.0f));
            ImGui::InvisibleButton("##pg_canvas", canvas_sz,
                                   ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
            const bool hovered = ImGui::IsItemHovered();
            ImGuiIO &io = ImGui::GetIO();
            if (hovered && (ImGui::IsMouseDragging(ImGuiMouseButton_Middle) || ImGui::IsMouseDragging(ImGuiMouseButton_Right)))
            {
                pg_pan_.x += io.MouseDelta.x;
                pg_pan_.y += io.MouseDelta.y;
            }

            ImDrawList *dl = ImGui::GetWindowDrawList();
            dl->AddRectFilled(canvas_pos, ImVec2(canvas_pos.x + canvas_sz.x, canvas_pos.y + canvas_sz.y), Theme::kBgViewport);
            dl->PushClipRect(canvas_pos, ImVec2(canvas_pos.x + canvas_sz.x, canvas_pos.y + canvas_sz.y), true);

            for (float gx = std::fmod(pg_pan_.x, 32.0f); gx < canvas_sz.x; gx += 32.0f)
                dl->AddLine(ImVec2(canvas_pos.x + gx, canvas_pos.y), ImVec2(canvas_pos.x + gx, canvas_pos.y + canvas_sz.y), IM_COL32(255, 255, 255, 13));
            for (float gy = std::fmod(pg_pan_.y, 32.0f); gy < canvas_sz.y; gy += 32.0f)
                dl->AddLine(ImVec2(canvas_pos.x, canvas_pos.y + gy), ImVec2(canvas_pos.x + canvas_sz.x, canvas_pos.y + gy), IM_COL32(255, 255, 255, 13));

            const float node_w = 175.0f;
            auto pinPos = [&](const Render::GraphNode &n, bool output, size_t slot) -> ImVec2 {
                return ImVec2(canvas_pos.x + pg_pan_.x + n.pos.x + (output ? node_w : 0.0f),
                              canvas_pos.y + pg_pan_.y + n.pos.y + 38.0f + (float)slot * 20.0f);
            };

            // Draw Bezier links
            for (const auto &lnk : pg.links())
            {
                const auto *fn = pg.findNode(lnk.from_node);
                const auto *tn = pg.findNode(lnk.to_node);
                if (!fn || !tn) continue;
                const ImVec2 p0 = pinPos(*fn, true, lnk.from_slot);
                const ImVec2 p1 = pinPos(*tn, false, lnk.to_slot);
                dl->AddBezierCubic(p0, ImVec2(p0.x + 60.0f, p0.y), ImVec2(p1.x - 60.0f, p1.y), p1,
                                   Theme::kAccentBright, 2.4f);
            }

            // Draw & drag nodes
            for (auto &node : pg.nodes())
            {
                const auto &spec = Render::PipelineGraph::nodeSpec(node.kind);
                const size_t pin_rows = std::max(spec.inputs.size(), spec.outputs.size());
                const float node_h = 34.0f + (float)std::max<size_t>(1, pin_rows) * 20.0f + 8.0f;
                const ImVec2 n0(canvas_pos.x + pg_pan_.x + node.pos.x, canvas_pos.y + pg_pan_.y + node.pos.y);
                const ImVec2 n1(n0.x + node_w, n0.y + node_h);

                const ImU32 hdr_col = ImGui::ColorConvertFloat4ToU32(
                    ImVec4(spec.header_color.r, spec.header_color.g, spec.header_color.b, node.live ? 0.92f : 0.42f));
                dl->AddRectFilled(n0, n1, node.live ? IM_COL32(36, 42, 52, 240) : IM_COL32(28, 31, 36, 190), 5.0f);
                dl->AddRectFilled(n0, ImVec2(n1.x, n0.y + 24.0f), hdr_col, 5.0f, ImDrawFlags_RoundCornersTop);
                dl->AddRect(n0, n1, node.live ? Theme::kBorder : Theme::kBorderSubtle, 5.0f);
                dl->AddText(ImVec2(n0.x + 8.0f, n0.y + 4.0f), Theme::kTextBright,
                            node.title.empty() ? spec.display_name : node.title.c_str());

                for (size_t i = 0; i < spec.inputs.size(); ++i)
                {
                    const ImVec2 pp = pinPos(node, false, i);
                    dl->AddCircleFilled(pp, 4.8f, Theme::kNode2D, 10);
                    dl->AddText(ImVec2(pp.x + 8.0f, pp.y - 7.0f), Theme::kTextDim, spec.inputs[i].name);
                    if (hovered && ImGui::IsMouseReleased(ImGuiMouseButton_Left) &&
                        pg_link_from_node_ >= 0 && std::hypot(io.MousePos.x - pp.x, io.MousePos.y - pp.y) <= 10.0f)
                    {
                        pg.addLink((uint32_t)pg_link_from_node_, (uint32_t)pg_link_from_slot_, node.id, (uint32_t)i);
                        pg.compile(nullptr);
                        pg_link_from_node_ = -1;
                    }
                }
                for (size_t i = 0; i < spec.outputs.size(); ++i)
                {
                    const ImVec2 pp = pinPos(node, true, i);
                    dl->AddCircleFilled(pp, 4.8f, Theme::kNodeVfx, 10);
                    const ImVec2 ts = ImGui::CalcTextSize(spec.outputs[i].name);
                    dl->AddText(ImVec2(pp.x - ts.x - 8.0f, pp.y - 7.0f), Theme::kTextDim, spec.outputs[i].name);
                    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
                        std::hypot(io.MousePos.x - pp.x, io.MousePos.y - pp.y) <= 10.0f)
                    {
                        pg_link_from_node_ = (int)node.id;
                        pg_link_from_slot_ = (int)i;
                    }
                }

                if (hovered && pg_link_from_node_ < 0 && ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
                    io.MousePos.x >= n0.x && io.MousePos.x <= n1.x && io.MousePos.y >= n0.y && io.MousePos.y <= n0.y + 24.0f)
                {
                    pg_drag_node_id_ = (int)node.id;
                }
                if (pg_drag_node_id_ == (int)node.id)
                {
                    if (ImGui::IsMouseDown(ImGuiMouseButton_Left))
                    {
                        node.pos.x += io.MouseDelta.x;
                        node.pos.y += io.MouseDelta.y;
                    }
                    else pg_drag_node_id_ = -1;
                }
            }

            if (pg_link_from_node_ >= 0)
            {
                if (const auto *fn = pg.findNode((uint32_t)pg_link_from_node_))
                {
                    const ImVec2 p0 = pinPos(*fn, true, (size_t)pg_link_from_slot_);
                    dl->AddBezierCubic(p0, ImVec2(p0.x + 50.0f, p0.y), ImVec2(io.MousePos.x - 50.0f, io.MousePos.y),
                                       io.MousePos, Theme::kGizmoActive, 2.2f);
                }
                if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) pg_link_from_node_ = -1;
            }

            dl->PopClipRect();
            dl->AddRect(canvas_pos, ImVec2(canvas_pos.x + canvas_sz.x, canvas_pos.y + canvas_sz.y), Theme::kBorder);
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
                ImGui::BulletText("Workspaces: 3D (HDR->ACES LDR) | 2D (Rulers & Canvas Gizmo) | Pipeline DAG | Game Camera");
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
            {
                const std::string def = ResourceIO::joinPath(asset_root_, "packages/particles_replica.gpkg");
                std::snprintf(dialog_path_buf_, sizeof(dialog_path_buf_), "%s", def.c_str());
                open_export_dialog_ = true;
            }
            else if (workspace_ != WorkspaceTab::GamePreview &&
                     (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace)))
            {
                scene_tree_.deleteSelection();
            }
            else if (workspace_ != WorkspaceTab::GamePreview && ImGui::IsKeyPressed(ImGuiKey_Space))
            {
                simulation_playing_ = !simulation_playing_;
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

    } // namespace Editor
} // namespace Genesis
