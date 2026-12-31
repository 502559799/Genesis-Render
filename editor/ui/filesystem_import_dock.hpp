/*
 * Genesis Render Editor - FileSystem (AssetPipeline VFS) & Schema-Driven Import Sidecar Dock
 */
#ifndef __GENESIS_EDITOR_UI_FILESYSTEM_IMPORT_DOCK_HPP__
#define __GENESIS_EDITOR_UI_FILESYSTEM_IMPORT_DOCK_HPP__

#include "editor/bridge/asset_pipeline_bridge.hpp"
#include "assets/resource_closure.hpp"
#include "audio/audio_types.hpp"
#include "engine/engine.hpp"

#include <functional>
#include <string>

namespace Genesis
{
    namespace Editor
    {
        class FileSystemImportDock
        {
        public:
            void initialize(Engine *engine, AssetPipelineBridge *asset_bridge);

            void drawFileSystemDock();
            void drawImportDock();

            const std::string &selectedAssetVPath() const { return selected_vpath_; }
            void selectAssetVPath(const std::string &vpath);

            std::function<void(const std::string &scene_abs_path)> onOpenSceneRequested;
            std::function<void(const std::string &gpkg_abs_path)> onImportGpkgRequested;
            std::function<void(const std::string &model_vpath)> onInstantiateModelRequested;
            std::function<void(const std::string &path)> onInstantiateSplatRequested;
            std::function<void(const std::string &prefab_abs_path)> onInstantiatePrefabRequested;
            std::function<void(const std::string &vfx_abs_path)> onInstantiateVfxRequested;
            std::function<void(const std::string &animgraph_abs_path)> onApplyAnimGraphRequested;
            std::function<void(const std::string &bt_abs_path)> onApplyBehaviorTreeRequested;
            std::function<void(const std::string &bus_abs_path)> onLoadBusLayoutRequested;
            std::function<void(const std::string &msg)> onLog;

        private:
            Engine *engine_ = nullptr;
            AssetPipelineBridge *bridge_ = nullptr;

            std::string current_dir_ = "res://";
            std::string search_filter_;
            std::string selected_vpath_;
            std::string cached_dir_, cached_filter_;
            uint64_t cached_revision_ = 0;
            std::vector<VfsBrowserEntry> entries_;

            Assets::ImportResourceType import_type_ = Assets::ImportResourceType::Keep;
            nlohmann::json import_params_ = nlohmann::json::object();
            bool import_loaded_ = false;
            std::string closure_cached_vpath_;
            uint64_t closure_cached_rev_ = 0;
            Assets::DependencyClosureReport cached_closure_;
            std::vector<std::string> cached_reverse_deps_;
            Audio::VoiceId preview_audio_voice_ = Audio::kInvalidVoiceId;
            std::string preview_audio_vpath_;
        };

    } // namespace Editor
} // namespace Genesis

#endif /* __GENESIS_EDITOR_UI_FILESYSTEM_IMPORT_DOCK_HPP__ */
