/*
 * Genesis Render - Engine Asset Pipeline & Virtual FileSystem
 *
 * Central runtime & editor asset management subsystem modeled on Godot 4 master:
 *  - Dual-class support: Class 1 (`AnyFile` passthrough/raw/text) and
 *    Class 2 (`EngineImportable` textures, 3D scenes, audio, video, fonts, etc.)
 *  - Sidecar `<asset>.import` metadata + clean `.genesis/imported/` artifact store
 *  - Per-type project default presets (`.genesis/import_defaults.json`)
 *  - Folder ignore rules (`.gdignore` / `.genesisignore` + non-destructive unignore)
 *  - Single & multi-asset batch reimport, resource-type switching, and
 *    mtime/size + external sub-file dependency cascading auto-reimport
 *  - Symlink/inode-safe canonical path matching (macOS `/tmp` <-> `/private/tmp`)
 *  - Per-scene asset coverage & integrity verification across all engine scenes
 */
#ifndef __GENESIS_ASSET_PIPELINE_HPP__
#define __GENESIS_ASSET_PIPELINE_HPP__

#include "assets/asset_formats.hpp"
#include "assets/asset_importers.hpp"
#include "assets/asset_types.hpp"
#include "assets/memory_budget.hpp"
#include "assets/resource_closure.hpp"
#include "audio/audio_stream.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Genesis
{
    class Engine;

    namespace Assets
    {
        struct AssetPipelineConfig
        {
            std::string asset_root = "assets";
            bool auto_reimport = true;
            float poll_interval_seconds = 0.75f;
            bool install_io_hooks = true;
        };

        struct PollSummary
        {
            size_t added = 0;
            size_t modified = 0;
            size_t removed = 0;
            size_t cascaded = 0;
            size_t reimported = 0;
            std::vector<std::string> reimported_paths;
        };

        class AssetPipeline
        {
        public:
            using ReimportCallback = std::function<void(const AssetRecord &record)>;

            AssetPipeline();
            ~AssetPipeline();

            AssetPipeline(const AssetPipeline &) = delete;
            AssetPipeline &operator=(const AssetPipeline &) = delete;

            static AssetPipeline *active();
            static void setActive(AssetPipeline *pipeline);

            bool initialize(const AssetPipelineConfig &config);
            bool initialize(const std::string &asset_root, bool install_io_hooks = true);
            // Hot-switches `res://` to another directory on disk while preserving engine
            // IO hooks and live reimport listeners.
            bool mountRoot(const std::string &new_asset_root);
            // Mounts an arbitrary file outside `res://` in-place (`ext://...`) or copies
            // it into `res://<dest_subdir>/`, returning its virtual path on success.
            std::string registerExternalFile(const std::string &file_path,
                                             bool copy_into_root = false,
                                             const std::string &dest_subdir = "",
                                             std::string *error = nullptr);
            void shutdown();
            bool isInitialized() const { return initialized_; }

            const std::string &assetRoot() const { return asset_root_; }
            const std::string &initialAssetRoot() const { return initial_asset_root_; }
            const std::string &importedDir() const { return imported_dir_; }

            //------------------------------------------------------------------
            // Virtual / Physical Path Resolution (`res://...`, relative, symlink)
            //------------------------------------------------------------------
            std::string toVirtualPath(const std::string &path) const;
            std::string resolvePhysicalPath(const std::string &virtual_or_phys) const;
            bool belongsToRoot(const std::string &path) const;

            //------------------------------------------------------------------
            // Scanning, Auto-Reimport & Change Polling
            //------------------------------------------------------------------
            size_t scan();
            void update(float delta_seconds);
            PollSummary pollChanges(bool force_reimport_dirty = true);

            bool autoReimport() const { return auto_reimport_; }
            void setAutoReimport(bool enabled) { auto_reimport_ = enabled; }

            float pollIntervalSeconds() const { return poll_interval_sec_; }
            void setPollIntervalSeconds(float seconds) { poll_interval_sec_ = std::max(0.05f, seconds); }

            //------------------------------------------------------------------
            // Querying Indexed Assets & Directories
            //------------------------------------------------------------------
            std::vector<AssetRecord> listAssets() const;
            std::vector<std::string> listDirectories(bool include_ignored = true) const;
            const AssetRecord *findAsset(const std::string &path) const;
            bool hasAsset(const std::string &path) const { return findAsset(path) != nullptr; }
            size_t assetCount() const;
            // Invalidated by mount, scan, external insert, parameter edit or import.
            uint64_t indexRevision() const
            {
                std::lock_guard<std::recursive_mutex> lock(mutex_);
                return scan_epoch_;
            }

            //------------------------------------------------------------------
            // Editing Import Type, Parameters & Sidecars
            //------------------------------------------------------------------
            nlohmann::json getImportParams(const std::string &path) const;
            bool setImportParams(const std::string &path,
                                 const nlohmann::json &params,
                                 bool immediate_reimport = true);

            ImportResourceType getAssetImportType(const std::string &path) const;
            bool setAssetImportType(const std::string &path,
                                    ImportResourceType new_type,
                                    bool keep_compatible_params = false,
                                    bool immediate_reimport = true);

            // Resets a file's parameters to the current default preset for its type.
            bool revertAssetParamsToDefault(const std::string &path, bool immediate_reimport = true);

            //------------------------------------------------------------------
            // Single & Batch Reimport
            //------------------------------------------------------------------
            bool reimport(const std::string &path, std::string *error = nullptr);
            size_t reimportAssets(const std::vector<std::string> &paths, std::vector<std::string> *errors = nullptr);
            size_t reimportAll(bool persist_sidecars = false);

            //------------------------------------------------------------------
            // Default Import Presets (per ImportResourceType)
            //------------------------------------------------------------------
            nlohmann::json getDefaultImportParams(ImportResourceType type) const;
            bool setDefaultImportParams(ImportResourceType type,
                                        const nlohmann::json &defaults,
                                        bool reimport_unoverridden = true);
            bool resetDefaultImportParams(ImportResourceType type, bool reimport_unoverridden = true);
            size_t applyDefaultsToMatchingAssets(ImportResourceType type, bool overwrite_custom_sidecars = false);

            //------------------------------------------------------------------
            // Folder Ignore Rules (`.gdignore` / `.genesisignore` + JSON list)
            //------------------------------------------------------------------
            bool setFolderIgnored(const std::string &folder_path, bool ignored, bool write_gdignore = true);
            bool isFolderIgnored(const std::string &folder_path) const;
            bool isPathIgnored(const std::string &path) const;
            std::vector<std::string> ignoredFolders() const;

            //------------------------------------------------------------------
            // Generated Artifacts Management (`.genesis/imported/`)
            //------------------------------------------------------------------
            std::vector<GeneratedFileEntry> listGeneratedFiles() const;
            size_t cleanOrphanGeneratedFiles();
            size_t cleanAllGeneratedFiles();

            //------------------------------------------------------------------
            // Typed Runtime Resource Accessors (for Renderer, AudioServer, Tests, UI)
            //------------------------------------------------------------------
            // AnyFile / raw bytes / sanitized text
            bool loadBytes(const std::string &path, std::vector<uint8_t> &out) const;
            bool loadText(const std::string &path, std::string &out) const;

            // Image / Gtex / BitMap / Native multi-layer GPU textures
            std::shared_ptr<ImageData> loadImportedImage(const std::string &path,
                                                         int slice_override = -1);
            bool loadGtexContainer(const std::string &path, GtexContainer &out);
            bool loadBitMap(const std::string &path, BitMapData &out);
            RHI::RHITexture *createGpuTexture(RHI::RHIDevice *device,
                                              const std::string &path,
                                              const std::string &debug_name = "");

            // 3D Models / Scenes
            std::shared_ptr<ModelData> loadImportedModel(const std::string &path);

            // Audio streams (routes through `.gaud.wav` + applies loop_mode)
            Audio::AudioStreamPtr loadImportedAudioStream(const std::string &path, std::string *error = nullptr);

            //------------------------------------------------------------------
            // Reimport Listeners & Scene Coverage Auditing
            //------------------------------------------------------------------
            uint32_t addReimportListener(ReimportCallback callback);
            void removeReimportListener(uint32_t listener_id);

            static std::vector<std::string> builtInSceneIds();
            SceneCoverageReport auditSceneCoverage(const std::string &scene_id,
                                                   bool verify_imports = false,
                                                   Engine *live_engine = nullptr);
            std::vector<SceneCoverageReport> auditAllScenes(bool verify_imports = false);

            //------------------------------------------------------------------
            // P1-4: Resource Dependency Closure & CPU Cache Memory Budget
            //------------------------------------------------------------------
            DependencyClosureReport computeDependencyClosure(const std::vector<std::string> &root_paths) const;
            std::vector<std::string> computeReverseDependents(const std::string &target_path) const;
            UnusedAssetReport findUnusedAssets(const std::vector<std::string> &root_scenes = {}) const;

            const MemoryBudgetConfig &memoryBudget() const { return memory_budget_; }
            void setMemoryBudget(const MemoryBudgetConfig &cfg);
            uint64_t cpuTextureCacheBytes() const;
            uint64_t cpuModelCacheBytes() const;
            void collectCpuCacheStats(MemoryCategoryStats &out_textures,
                                      MemoryCategoryStats &out_models,
                                      std::vector<ResidentResourceInfo> *out_items = nullptr) const;
            EvictionResult trimCpuCaches(uint64_t max_total_bytes);

        private:
            AssetRecord *findRecordMutableLocked(const std::string &path);
            const AssetRecord *findRecordLocked(const std::string &path) const;
            AssetRecord *ensureExternalRecordLocked(const std::string &path);

            bool readSidecarLocked(AssetRecord &rec);
            bool writeSidecarLocked(const AssetRecord &rec) const;
            void loadProjectDefaultsLocked();
            bool saveProjectDefaultsLocked() const;
            void loadIgnoredFoldersLocked();
            bool saveIgnoredFoldersLocked() const;

            bool runImportLocked(AssetRecord &rec, std::string *error = nullptr);
            void rebuildReverseDependenciesLocked();
            void notifyListenersUnlocked(const std::vector<AssetRecord> &updated) const;

            // ResourceIO transparent hooks
            std::shared_ptr<ImageData> onImageLoadHook(const std::string &path, bool force_rgba);
            std::shared_ptr<ModelData> onModelLoadHook(const std::string &path);
            bool onBytesLoadHook(const std::string &path, std::vector<uint8_t> &out);
            bool onTextLoadHook(const std::string &path, std::string &out);

            struct DiskSnapshot;
            struct PendingScan;
            std::unique_ptr<PendingScan> pending_;
            std::shared_ptr<const DiskSnapshot> snapshot_;
            uint64_t scan_epoch_ = 0;
            std::shared_ptr<DiskSnapshot> prepareScanLocked(bool incremental) const;
            size_t applyScanLocked(const DiskSnapshot &disk);
            PollSummary applyPoll(bool force, std::shared_ptr<DiskSnapshot> disk);

            mutable std::recursive_mutex mutex_;
            bool initialized_ = false;
            bool hooks_installed_ = false;
            AssetPipeline *previous_active_ = nullptr;

            std::string initial_asset_root_;
            std::string asset_root_;
            std::string asset_root_canon_;
            std::string genesis_meta_dir_;
            std::string imported_dir_;
            std::string defaults_file_path_;
            std::string ignored_file_path_;

            bool auto_reimport_ = true;
            float poll_interval_sec_ = 0.75f;
            float poll_accum_sec_ = 0.0f;

            // Keyed by UID (deterministic FNV-1a of virtual_path)
            std::unordered_map<std::string, AssetRecord> records_;
            std::unordered_map<std::string, std::string> vpath_to_uid_;
            std::unordered_map<std::string, std::string> canon_to_uid_;

            // Dependency canonical_path -> list of parent asset UIDs
            std::unordered_map<std::string, std::vector<std::string>> reverse_deps_;
            // Last observed (size, mtime_ns) of external / sub-file dependencies
            std::unordered_map<std::string, std::pair<uint64_t, int64_t>> dep_stamps_;

            // Per-type project default overrides
            std::unordered_map<uint32_t, nlohmann::json> type_defaults_;
            // Relative folder paths explicitly ignored (normalized, no leading/trailing '/')
            std::unordered_set<std::string> ignored_folders_;

            // Hot runtime decoded caches (evicted automatically on reimport/dirty)
            std::unordered_map<std::string, std::shared_ptr<GtexContainer>> gtex_cache_;
            std::unordered_map<std::string, std::shared_ptr<ModelData>> model_cache_;
            mutable std::unordered_map<std::string, uint64_t> gtex_lru_;
            mutable std::unordered_map<std::string, uint64_t> model_lru_;
            mutable uint64_t cache_lru_clock_ = 0;
            MemoryBudgetConfig memory_budget_;
            uint64_t cpu_tex_peak_bytes_ = 0;
            uint64_t cpu_model_peak_bytes_ = 0;
            size_t cpu_tex_evicted_items_ = 0;
            uint64_t cpu_tex_evicted_bytes_ = 0;
            size_t cpu_model_evicted_items_ = 0;
            uint64_t cpu_model_evicted_bytes_ = 0;
            void touchGtexCacheLocked(const std::string &uid);
            void touchModelCacheLocked(const std::string &uid);
            void autoTrimCpuCachesLocked();

            struct ListenerEntry
            {
                uint32_t id = 0;
                ReimportCallback cb;
            };
            std::vector<ListenerEntry> listeners_;
            uint32_t next_listener_id_ = 1;
        };

    } // namespace Assets
} // namespace Genesis

#endif /* __GENESIS_ASSET_PIPELINE_HPP__ */
