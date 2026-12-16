/*
 * Genesis Render - Unified Resource Dependency Closure & Impact Analysis (P1-4)
 *
 * Extracts direct asset references across scenes, prefabs, materials, glTF/OBJ
 * models, sprite sequences, video descriptors, and Lua/JS scripts (literal
 * requires & asset strings without executing untrusted project code), then
 * computes complete transitive closures with missing-reference reporting,
 * cycle detection, reverse-impact lookup, unused-asset auditing, and disk /
 * estimated CPU & GPU memory footprint summaries.
 */
#ifndef __GENESIS_ASSET_RESOURCE_CLOSURE_HPP__
#define __GENESIS_ASSET_RESOURCE_CLOSURE_HPP__

#include "assets/asset_types.hpp"
#include "external/json.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace Genesis
{
    class Engine;

    namespace Assets
    {
        class AssetPipeline;

        struct DirectAssetRef
        {
            std::string raw_ref;
            std::string resolved_path;
            std::string canonical_path;
            std::string role; // "Texture", "Model", "Buffer", "Prefab", "Script", "Audio", "Video", "Material", "Scene", "Splat", "Sequence", "Font"
            bool exists = false;
        };

        struct MissingReference
        {
            std::string from_path;     // virtual or relative path of referencing asset
            std::string raw_ref;       // literal string found in source file
            std::string resolved_path; // attempted physical path
            std::string role;
        };

        struct ClosureEdge
        {
            std::string from_path;
            std::string to_path;
            std::string role;
        };

        struct ClosureNode
        {
            std::string virtual_path;
            std::string canonical_path;
            std::string physical_path;
            ImportResourceType import_type = ImportResourceType::Keep;
            uint32_t depth = 0;
            uint64_t disk_bytes = 0;
            uint64_t estimated_cpu_bytes = 0;
            uint64_t estimated_gpu_bytes = 0;
            std::vector<std::string> direct_deps;
            std::vector<std::string> referenced_by;
        };

        struct CategoryFootprint
        {
            std::string category;
            size_t count = 0;
            uint64_t disk_bytes = 0;
            uint64_t estimated_cpu_bytes = 0;
            uint64_t estimated_gpu_bytes = 0;
        };

        struct DependencyClosureReport
        {
            std::vector<std::string> roots;
            std::vector<ClosureNode> nodes;
            std::vector<ClosureEdge> edges;
            std::vector<MissingReference> missing;
            std::vector<std::vector<std::string>> cycles;
            std::vector<CategoryFootprint> categories;
            uint64_t total_disk_bytes = 0;
            uint64_t total_estimated_cpu_bytes = 0;
            uint64_t total_estimated_gpu_bytes = 0;
            bool complete = true; // true when all roots exist and missing is empty

            nlohmann::json toJson() const;
        };

        struct UnusedAssetReport
        {
            std::vector<std::string> root_scenes;
            std::vector<std::string> unused_virtual_paths;
            size_t total_indexed_assets = 0;
            size_t referenced_assets = 0;
            uint64_t reclaimable_disk_bytes = 0;

            nlohmann::json toJson() const;
        };

        // Scans direct asset references from a single file on disk, retaining both
        // existing targets and missing/broken references.
        std::vector<DirectAssetRef> scanAssetDirectRefs(const std::string &source_path,
                                                        const std::string &asset_root);

        // Scans direct asset references from an in-memory JSON document (e.g. a live
        // serialized scene not yet saved to disk).
        std::vector<DirectAssetRef> scanJsonDocumentRefs(const nlohmann::json &doc,
                                                         const std::string &base_dir,
                                                         const std::string &asset_root);

        // Computes transitive dependency closure starting from `root_paths` (virtual or physical).
        DependencyClosureReport computeDependencyClosure(const AssetPipeline *pipeline,
                                                         const std::vector<std::string> &root_paths,
                                                         const std::string &asset_root_override = "");

        // Computes transitive dependency closure for the currently active live scene in `engine`.
        DependencyClosureReport computeLiveSceneClosure(Engine &engine,
                                                        const std::string &scene_label = "live_scene");

        // Returns all indexed assets (virtual paths) that transitively depend on `target_path`.
        std::vector<std::string> computeReverseDependents(const AssetPipeline &pipeline,
                                                          const std::string &target_path);

        // Audits all indexed assets in `pipeline` against `root_scenes` (if empty, uses every
        // indexed `.scene.json`) and lists unreferenced assets + reclaimable disk size.
        UnusedAssetReport findUnusedAssets(const AssetPipeline &pipeline,
                                           const std::vector<std::string> &root_scenes = {});

        // Estimates CPU & GPU resident footprint for an asset file from its type and metadata.
        void estimateAssetFootprint(const std::string &physical_path,
                                    ImportResourceType type,
                                    uint64_t disk_bytes,
                                    const nlohmann::json &metadata,
                                    uint64_t &out_cpu_bytes,
                                    uint64_t &out_gpu_bytes);

        const char *closureCategoryForType(ImportResourceType type);

    } // namespace Assets
} // namespace Genesis

#endif /* __GENESIS_ASSET_RESOURCE_CLOSURE_HPP__ */
