/*
 * Genesis Render Editor - Godot 4 Style Standalone IDE Application
 */
#ifndef __GENESIS_EDITOR_UI_EDITOR_APP_HPP__
#define __GENESIS_EDITOR_UI_EDITOR_APP_HPP__

#include "editor/bridge/asset_pipeline_bridge.hpp"
#include "editor/bridge/package_exporter.hpp"
#include "editor/bridge/scene_io_bridge.hpp"
#include "editor/core/editor_meta.hpp"
#include "editor/core/selection_manager.hpp"
#include "editor/core/undo_redo_manager.hpp"
#include "editor/ui/bottom_panels.hpp"
#include "editor/ui/filesystem_import_dock.hpp"
#include "editor/ui/inspector_dock.hpp"
#include "editor/ui/scene_tree_dock.hpp"
#include "editor/ui/viewport_2d.hpp"
#include "editor/ui/viewport_3d.hpp"
#include "engine/engine.hpp"

#include <cstdint>
#include <optional>
#include <string>

namespace Genesis
{
    namespace Editor
    {
        enum class WorkspaceTab : int
        {
            Space3D = 0,
            Space2D = 1,
            Pipeline = 2,
            GamePreview = 3
        };

        struct EditorLaunchOptions
        {
            RHI::BackendType backend = RHI::BackendType::Metal;
            uint32_t width = 1600;
            uint32_t height = 960;
            int initial_workspace = -1; // -1 = use scene default, 0=3D, 1=2D, 2=Pipeline, 3=Game
            bool select_first_emitter = false;
            bool headless = false;
            bool validation = false;
            uint32_t max_frames = 0;
            uint32_t benchmark_frames = 0;
            bool benchmark_legacy_main = false;

            std::string asset_root;           // Auto-detected `assets/` if empty
            std::string initial_scene_path;   // `--scene <path.scene.json>`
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
            void drawPipelineGraphCanvas(ImVec2 avail_size);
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

            std::string asset_root_ = "assets";
            std::string current_scene_name_ = "Aurora Ember Studio";
            std::string current_scene_path_;

            WorkspaceTab workspace_ = WorkspaceTab::Space3D;
            bool benchmark_legacy_main_ = false;
            bool simulation_playing_ = true;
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
            ImVec2 pg_pan_{30.0f, 30.0f};
            uint32_t pg_selected_node_ = 0;
            int pg_selected_preview_ = -1;
            uint32_t pg_output_node_ = 0;
            bool pg_output_depth_ = false;
            bool pg_show_passes_ = false;
            bool pg_thumbnails_ = true;
            std::string pg_error_;
            char pg_asset_path_[512] = "pipeline.graph.json";
            std::optional<Render::PipelineGraph> pg_before_edit_;
            int pg_drag_node_id_ = -1;
            int pg_link_from_node_ = -1;
            int pg_link_from_slot_ = -1;
        };

    } // namespace Editor
} // namespace Genesis

#endif /* __GENESIS_EDITOR_UI_EDITOR_APP_HPP__ */
