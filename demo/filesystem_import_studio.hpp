/*
 * Genesis Render - Interactive FileSystem & Import Dock Studio (ImGui)
 *
 * Companion editor UI for the Engine Asset Pipeline:
 *  - Directory tree with one-click `.gdignore` folder ignore / unignore
 *  - Multi-select asset browser (Cmd/Ctrl toggle, Shift range, search & type filter)
 *  - Godot-inspired `Import` dock: `Import As` resource-type switcher, schema-driven
 *    parameter inspector, per-type default preset save/reset, single & batch reimport
 *  - Live multi-resource preview (multi-slice `.gtex` viewer + native RHI GPU
 *    Tex2DArray/Tex3D verification, audio waveform & AudioServer preview playback,
 *    video poster, hex/text inspector, one-click scene spawn & font hot-apply)
 *  - `.genesis/imported/` generated artifacts browser & per-scene coverage auditor
 */
#ifndef __GENESIS_DEMO_FILESYSTEM_IMPORT_STUDIO_HPP__
#define __GENESIS_DEMO_FILESYSTEM_IMPORT_STUDIO_HPP__

#include "assets/assets.hpp"
#include "audio/audio.hpp"
#include "engine/engine.hpp"

#include <cstdint>
#include <string>
#include <unordered_set>
#include <vector>

namespace Demo
{
    class FileSystemImportStudio
    {
    public:
        FileSystemImportStudio() = default;
        ~FileSystemImportStudio();

        void shutdown(Genesis::Engine &engine);
        void drawPanel(Genesis::Engine &engine, const std::string &current_scene_name, bool *p_open = nullptr);

        // Programmatic selection & path-switching helpers
        void selectAsset(Genesis::Engine &engine, const std::string &virtual_or_rel_path);
        bool switchRootFolder(Genesis::Engine &engine, const std::string &new_root);
        bool openExternalResourceFile(Genesis::Engine &engine, const std::string &file_path, bool copy_into_root = false);

    private:
        struct DiskEntry
        {
            std::string name;
            std::string full_path;
            bool is_dir = false;
            uint64_t size_bytes = 0;
            Genesis::Assets::ImportResourceType guessed_type = Genesis::Assets::ImportResourceType::Keep;
        };

        void syncSelectionToInspector(Genesis::Engine &engine);
        void releasePreviewTexture(Genesis::Engine &engine);
        void refreshPreviewForSelection(Genesis::Engine &engine);
        void stopAudioPreview(Genesis::Engine &engine);

        void openDiskBrowser(Genesis::Engine &engine, bool pick_folder_mode);
        void navigateDiskBrowserTo(const std::string &dir_path);
        void refreshDiskBrowserEntries();
        void drawDiskBrowserModal(Genesis::Engine &engine);

        void drawTopToolbar(Genesis::Engine &engine);
        void drawFolderTreePane(Genesis::Engine &engine, float pane_height);
        void drawFileListPane(Genesis::Engine &engine, float pane_height);
        void drawImportTab(Genesis::Engine &engine);
        void drawPreviewAndActionsTab(Genesis::Engine &engine);
        void drawGeneratedTab(Genesis::Engine &engine);
        void drawSceneAuditTab(Genesis::Engine &engine, const std::string &current_scene_name);

        std::string selected_folder_; // "" = all under res://
        std::string primary_vpath_;   // Active inspector target virtual path
        std::unordered_set<std::string> selected_vpaths_;
        int last_clicked_row_ = -1;

        char search_filter_[128] = "";
        int category_filter_ = 0; // 0 All, 1 Images, 2 3D, 3 Audio/Video, 4 Fonts, 5 Code/JSON, 6 AnyFile
        bool show_ignored_folders_ = true;

        // Inspector editing working copy
        std::string editing_vpath_;
        Genesis::Assets::ImportResourceType editing_type_ = Genesis::Assets::ImportResourceType::Keep;
        nlohmann::json editing_params_ = nlohmann::json::object();
        bool params_dirty_ = false;
        bool keep_compatible_on_switch_ = true;
        int batch_target_type_idx_ = 0;

        // Status banner
        std::string status_message_;
        bool status_is_error_ = false;

        // Live preview state
        std::string preview_loaded_vpath_;
        uint64_t preview_loaded_gen_ = 0;
        int preview_slice_ = 0;
        int preview_loaded_slice_ = -1;
        Genesis::RHI::RHITexture *preview_gpu_tex_ = nullptr;
        uint32_t preview_w_ = 0;
        uint32_t preview_h_ = 0;
        uint32_t preview_total_slices_ = 1;
        std::string preview_text_snippet_;
        std::string gpu_verify_report_;
        bool gpu_verify_passed_ = false;

        // Audio preview voice
        Genesis::Audio::VoiceId preview_voice_ = Genesis::Audio::kInvalidVoiceId;
        std::string preview_audio_vpath_;

        // Cached scene audit reports
        Genesis::Assets::SceneCoverageReport active_scene_report_;
        bool has_active_scene_report_ = false;
        std::vector<Genesis::Assets::SceneCoverageReport> all_scenes_reports_;

        // Root / External Path Bar & Built-in Disk Browser state
        char root_path_input_[512] = "";
        std::string synced_root_path_;
        bool open_disk_browser_popup_ = false;
        bool browser_pick_folder_mode_ = true; // true = Mount Root Folder, false = Select Resource File
        bool browser_copy_into_root_ = false;
        bool browser_show_hidden_ = false;
        std::string browser_current_dir_;
        std::string browser_selected_file_;
        char browser_dir_input_[512] = "";
        char browser_name_filter_[128] = "";
        std::string browser_error_;
        std::vector<DiskEntry> browser_entries_;
        uint32_t spawned_preview_counter_ = 0;
    };

} // namespace Demo

#endif /* __GENESIS_DEMO_FILESYSTEM_IMPORT_STUDIO_HPP__ */
