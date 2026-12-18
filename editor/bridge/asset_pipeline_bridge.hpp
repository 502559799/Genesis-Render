/*
 * Genesis Render Editor - Single-Source AssetPipeline Bridge
 *
 * Delegates 100% of virtual path resolution (`res://` / `ext://`), directory
 * listing, `.gdignore` filtering, sidecar `.import` editing, external OS file
 * drop mounting, and live GPU texture/model/audio hot-reimport to the engine's
 * native `Genesis::Assets::AssetPipeline` (`engine.assets()`).
 * Zero duplicate filesystem scanners or standalone asset importers live here.
 */
#ifndef __GENESIS_EDITOR_BRIDGE_ASSET_PIPELINE_HPP__
#define __GENESIS_EDITOR_BRIDGE_ASSET_PIPELINE_HPP__

#include "assets/asset_pipeline.hpp"
#include "engine/engine.hpp"

#include <string>
#include <vector>

namespace Genesis
{
    namespace Editor
    {
        struct VfsBrowserEntry
        {
            std::string name;
            std::string virtual_path;  // e.g. "res://textures/brick.png"
            std::string physical_path; // canonical OS path
            bool is_directory = false;
            Assets::ImportResourceType resource_type = Assets::ImportResourceType::Keep;
            Assets::ImportState status = Assets::ImportState::Unimported;
            uint64_t file_size = 0;
        };

        class AssetPipelineBridge
        {
        public:
            explicit AssetPipelineBridge(Engine *engine = nullptr) : engine_(engine) {}
            void bind(Engine *engine);
            void unbind();

            Assets::AssetPipeline *pipeline();
            const Assets::AssetPipeline *pipeline() const;

            // Lists immediate child folders and indexed files under `virtual_dir`
            // (e.g. "res://" or "res://textures"), honoring `.gdignore` rules.
            std::vector<VfsBrowserEntry> listDirectory(const std::string &virtual_dir,
                                                       const std::string &search_filter = "") const;

            // Queries all indexed project assets matching a broad category for
            // Inspector quick-picker combos (textures, 3D models, scripts, audio, scenes).
            std::vector<Assets::AssetRecord> queryTextures(bool include_hdr = true, bool include_virtual = false) const;
            std::vector<Assets::AssetRecord> queryModels() const;
            std::vector<Assets::AssetRecord> queryScripts() const;
            std::vector<Assets::AssetRecord> queryAudioStreams() const;
            std::vector<Assets::AssetRecord> querySceneFiles() const;

            // Resolves `res://...`, `ext://...` or relative path to physical path via AssetPipeline.
            std::string toPhysical(const std::string &path) const;
            std::string toVirtual(const std::string &path) const;

            // Imports an external file dropped from macOS Finder into `res://<dest_subdir>/`
            // (or mounts as `ext://` when `copy_into_project == false`) via AssetPipeline.
            std::string importExternalFile(const std::string &os_path,
                                           bool copy_into_project = true,
                                           const std::string &dest_subdir = "",
                                           std::string *error = nullptr);

            uint64_t reimportCount() const { return reimport_events_; }
            const std::string &lastReimportedAsset() const { return last_reimported_vpath_; }

        private:
            Engine *engine_ = nullptr;
            uint32_t listener_id_ = 0;
            uint64_t reimport_events_ = 0;
            std::string last_reimported_vpath_;
        };

    } // namespace Editor
} // namespace Genesis

#endif /* __GENESIS_EDITOR_BRIDGE_ASSET_PIPELINE_HPP__ */
