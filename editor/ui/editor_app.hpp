/*
 * Genesis Render Editor - Godot 4 Style Standalone IDE Application
 */
#ifndef __GENESIS_EDITOR_UI_EDITOR_APP_HPP__
#define __GENESIS_EDITOR_UI_EDITOR_APP_HPP__

#include "editor/bridge/asset_pipeline_bridge.hpp"
#include "editor/bridge/package_exporter.hpp"
#include "editor/bridge/scene_io_bridge.hpp"
#include "editor/core/editor_meta.hpp"
#include "editor/core/frame_history.hpp"
#include "editor/core/game_studio.hpp"
#include "editor/core/selection_manager.hpp"
#include "editor/core/studio_agent.hpp"
#include "editor/core/undo_redo_manager.hpp"
#include "editor/ui/bottom_panels.hpp"
#include "editor/ui/material_graph_panel.hpp"
#include "editor/ui/pipeline_canvas.hpp"
#include "editor/ui/filesystem_import_dock.hpp"
#include "editor/ui/game_center.hpp"
#include "editor/ui/regression_panel.hpp"
#include "editor/ui/inspector_dock.hpp"
#include "editor/ui/scene_tree_dock.hpp"
#include "editor/ui/viewport_2d.hpp"
#include "editor/ui/viewport_3d.hpp"
#include "engine/engine.hpp"

#include <cstdint>
#include <filesystem>
#include <future>
#include <optional>
#include <string>
#include <vector>

namespace Genesis
{
    namespace Editor
    {
        enum class WorkspaceTab : int
        {
            Space3D = 0,
            Space2D = 1,
            Pipeline = 2,
            GamePreview = 3,
            GameStudio = 4,
            GameLibrary = 5
        };

        // Only game previews own the workspace pause. Normal scene editing,
        // per-player pause settings and the VFX timeline remain independent.
        struct GamePreviewPlayback
        {
            bool vfx_playing = true;
            void sync(Engine &engine, bool game_scene, WorkspaceTab workspace) const;
            void onGameReplaced(Engine &engine) const;
        };

        struct EditorLaunchOptions
        {
            RHI::BackendType backend = RHI::BackendType::Metal;
            uint32_t width = 1600;
            uint32_t height = 960;
            int initial_workspace = -1; // -1 = scene default, otherwise WorkspaceTab
            bool game_agent = false; // Select the panel only; never send a prompt on startup.
            bool select_first_emitter = false;
            bool headless = false;
            bool validation = false;
            uint32_t max_frames = 0;
            uint32_t benchmark_frames = 0;
            bool benchmark_legacy_main = false;
            bool benchmark_profile = false;
            bool no_profile = false;

            std::string asset_root;           // Auto-detected `assets/` if empty
            std::string initial_scene_path;   // `--scene <path.scene.json>`
            std::string editor_socket;
            std::string rhi_report;
            bool show_rhi = false;
            bool show_profiler = false;
            bool show_regression = false;
            std::string regression_dir;
            std::string profile_report;
            float slow_ms = 33.3f;
            std::string resource_report;      // `--resource-report <out.json>` (closure + memory budget)
            std::string new_game_dir, game_template, game_prompt;
            std::string import_package_path;  // `--import-package <path.gpkg>`
            std::string export_package_path;  // `--export-package <out.gpkg>`
            std::string make_particles_gpkg;  // `--make-particles-replica <out.gpkg>`
            std::string screenshot_path;      // `--screenshot <out.png>`
            bool run_selftest = false;        // `--selftest`
        };

        class EditorApp
        {
        public:
            int run(const EditorLaunchOptions &options);

        private:
            bool initializeEngine(const EditorLaunchOptions &options);
            void shutdown();

            void drawEditorUI();
            void buildDefaultDockLayout(unsigned int dockspace_id);
            void drawTopMenuBar();
            void drawMainToolbar();
            void drawCentralWorkspaceWindow();
            void drawGameStudio();
            void drawAgentPanel();
            void startAgent(Studio::AgentTask::Op op);
            void pollAgent();
            void handleGameCenterAction();
            void applyStudioProject();
            void bindStudioProject(bool keep_game_scene = false);
            void requestPackageExport();
            void drawPipelineGraphCanvas(ImVec2 avail_size);
            void drawPipelineSettings();
            void drawRhiDiagnostics();
            void drawFrameProfiler();
            void drawDialogs();
            void drawStatusBar();
            void handleGlobalShortcuts();

            void applyCameraPersistState(const EditorCameraPersistState &st);
            EditorCameraPersistState captureCameraPersistState() const;

            bool saveCurrentSceneTo(const std::string &path);
            bool openSceneFrom(const std::string &path);
            void switchProjectRoot(const std::string &new_root, const std::string &storage_ns = "");
            void autoSelectWorkspaceForLoadedScene();
            bool exportCurrentSceneGpkg(const std::string &gpkg_path,
                                        const std::string &staging_dir = "");
            bool importGpkgForEditing(const std::string &gpkg_path);
            void saveEntityAsPrefab(ECS::Entity root);
            void instantiatePrefabFromPath(const std::string &path, ECS::Entity parent = ECS::nullEntity());
            void applyPrefabInstance(ECS::Entity root);
            void revertPrefabInstance(ECS::Entity root);
            void unpackPrefabInstance(ECS::Entity root);
            void saveEntityAsVfx(ECS::Entity root);
            void instantiateVfxFromPath(const std::string &path, ECS::Entity parent = ECS::nullEntity(),
                                        const Math::Vec3 *override_pos = nullptr);
            void spawnVfxTemplateInteractive(int template_id);
            void saveEntityAnimGraph(ECS::Entity entity);
            void applyAnimGraphFromPath(const std::string &path, ECS::Entity target = ECS::nullEntity());
            void saveEntityBehaviorTree(ECS::Entity entity);
            void applyBehaviorTreeFromPath(const std::string &path, ECS::Entity target = ECS::nullEntity());

            int executeAutomatedSelfTest(const EditorLaunchOptions &options);

            Engine engine_;
            UidGenerator uids_;
            SelectionManager selection_;
            UndoRedoManager undo_redo_;
            AssetPipelineBridge asset_bridge_;

            Viewport3D viewport_3d_;
            Viewport2D viewport_2d_;
            SceneTreeDock scene_tree_;
            InspectorDock inspector_;
            FileSystemImportDock fs_dock_;
            BottomPanels bottom_panels_;
            MaterialGraphPanel material_graph_;

            std::string asset_root_ = "assets";
            std::string current_scene_name_ = "Aurora Ember Studio";
            std::string current_scene_path_;
            std::filesystem::file_time_type scene_write_time_{};
            bool remote_busy_ = false;

            WorkspaceTab workspace_ = WorkspaceTab::Space3D;
            bool game_scene_ = false;
            GamePreviewPlayback preview_playback_;
            char multiplayer_address_[16] = "127.0.0.1";
            int multiplayer_port_ = 27845;
            void drawMultiplayerControls();
            GameCenter game_center_;
            GameCenter::Action game_action_;
            struct StudioState
            {
                Studio::Project project;
                Studio::Design draft;
                char name[128] = "My Game";
                char parent[768] = {};
                char prompt[8192] = {};
                bool editing = false, tunable = false, use_agent = false, pending_play = false;
                std::string message, applied_prompt;
                bool error = false;
                Studio::Conversation chat;
                std::shared_ptr<Studio::AgentTask> task, provider_query;
                Studio::AgentTask::Op op = Studio::AgentTask::Op::Generate;
                std::future<Studio::AgentTask::Result> running;
                std::optional<Studio::AgentTask::Result> review, provider_status;
                bool benchmark = false;
                bool keep_checks = true;
                bool external_art = false, visual_review = false, external_3d = false, auto_rig = false;
                bool assembly_review = false, edit_component_ui = false;

                void resetConsent()
                {
                    keep_checks = true;
                    edit_component_ui = false;
                    external_art = visual_review = assembly_review = external_3d = auto_rig = false;
                }

                bool pendingPrompt() const { return prompt[0] && applied_prompt != prompt; }
                bool hasDraft() const
                {
                    const auto &saved = project.design;
                    return pendingPrompt() || running.valid() || review || draft.theme != saved.theme || draft.speed != saved.speed ||
                           draft.difficulty != saved.difficulty || draft.points != saved.points;
                }
            } studio_;
            bool benchmark_legacy_main_ = false;
            bool layout_initialized_ = false;
            bool request_reset_layout_ = false;
            bool theme_applied_ = false;

            // Modal dialog state
            bool open_save_dialog_ = false;
            bool open_load_dialog_ = false;
            bool open_import_gpkg_dialog_ = false;
            bool open_export_dialog_ = false;
            bool open_about_dialog_ = false;
            bool open_import_error_dialog_ = false;
            std::string import_error_msg_;
            char dialog_path_buf_[512] = {};
            char export_staging_buf_[512] = {};

            // PipelineGraph canvas state
            PipelineCanvas pg_canvas_;
            int pg_selected_preview_ = -1;
            uint32_t pg_output_node_ = 0;
            bool pg_output_depth_ = false;
            bool pg_show_passes_ = false;
            bool pg_show_rhi_ = false;
            bool pg_profiler_ = false;
            bool pg_regression_ = false;
            RegressionPanel regression_;
            FrameHistory history_;
            bool export_rhi_ = false;
            bool rhi_issues_only_ = false;
            std::vector<RHI::Feature> rhi_features_;
            bool pg_thumbnails_ = true;
            std::string pg_error_;
            char pg_asset_path_[512] = "pipeline.graph.json";
            std::optional<Render::PipelineGraph> pg_before_edit_;
        };

    } // namespace Editor
} // namespace Genesis

#endif /* __GENESIS_EDITOR_UI_EDITOR_APP_HPP__ */
