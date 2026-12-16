/*
 * Genesis Render - Runtime CPU/GPU Memory Budget & LRU Eviction Telemetry (P1-4)
 *
 * Unifies live memory accounting and soft/hard budget enforcement across:
 *   - CPU Asset Caches : AssetPipeline decoded textures (Gtex), models, AudioServer streams
 *   - GPU Textures     : Render::TextureCache (with safe deferred LRU eviction of unpinned textures),
 *                        IBL cubemaps & BRDF LUT, SDF font atlas
 *   - GPU Meshes       : RenderScene vertex/index/animated buffers & hybrid BLAS
 *   - GPU RenderTargets: HDR scene, CSM shadow atlas, TAA ping-pong history, SSAO/Bloom chain,
 *                        PipelineGraph transient pool, Editor/Capture targets & pass previews
 *   - GPU Transient    : FrameAllocator uniform + vertex streaming rings
 */
#ifndef __GENESIS_ASSET_MEMORY_BUDGET_HPP__
#define __GENESIS_ASSET_MEMORY_BUDGET_HPP__

#include "external/json.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace Genesis
{
    class Engine;

    namespace Assets
    {
        enum class BudgetStatus : uint32_t
        {
            Ok = 0,
            Warning = 1,
            Exceeded = 2,
        };

        const char *budgetStatusName(BudgetStatus status);

        struct MemoryBudgetConfig
        {
            uint64_t cpu_asset_cache_bytes = 256ull * 1024 * 1024;    // 256 MiB
            uint64_t gpu_texture_bytes = 512ull * 1024 * 1024;        // 512 MiB
            uint64_t gpu_mesh_bytes = 256ull * 1024 * 1024;           // 256 MiB
            uint64_t gpu_render_target_bytes = 256ull * 1024 * 1024;  // 256 MiB
            uint64_t total_gpu_bytes = 1024ull * 1024 * 1024;         // 1024 MiB
            float warning_threshold = 0.80f;
            bool auto_evict = true;
        };

        struct EvictionResult
        {
            size_t evicted_items = 0;
            uint64_t evicted_bytes = 0;
        };

        struct MemoryCategoryStats
        {
            std::string name;
            uint64_t used_bytes = 0;
            uint64_t budget_bytes = 0;
            uint64_t peak_bytes = 0;
            size_t item_count = 0;
            size_t evicted_items = 0;
            uint64_t evicted_bytes = 0;
            BudgetStatus status = BudgetStatus::Ok;

            float usageRatio() const
            {
                return budget_bytes > 0 ? float(double(used_bytes) / double(budget_bytes)) : 0.0f;
            }
        };

        struct ResidentResourceInfo
        {
            std::string key;
            std::string category; // "CPU Texture", "CPU Model", "Audio Stream", "GPU Texture", "GPU Mesh", "Render Target"
            uint64_t bytes = 0;
            uint64_t last_used = 0;
            bool pinned = false;
        };

        struct MemoryBudgetSnapshot
        {
            MemoryBudgetConfig config;
            MemoryCategoryStats cpu_textures;
            MemoryCategoryStats cpu_models;
            MemoryCategoryStats cpu_audio;
            MemoryCategoryStats cpu_total;
            MemoryCategoryStats gpu_textures;
            MemoryCategoryStats gpu_meshes;
            MemoryCategoryStats gpu_render_targets;
            MemoryCategoryStats gpu_transient_rings;
            MemoryCategoryStats gpu_total;
            BudgetStatus overall_status = BudgetStatus::Ok;
            std::vector<ResidentResourceInfo> top_consumers;

            nlohmann::json toJson() const;
        };

        BudgetStatus evaluateBudgetStatus(uint64_t used, uint64_t budget, float warning_threshold = 0.80f);
        std::string formatBytes(uint64_t bytes);

        // Collects a unified live CPU + GPU memory snapshot across all subsystems of `engine`.
        MemoryBudgetSnapshot collectEngineMemoryBudget(Engine &engine, size_t max_top_consumers = 24);

        // Enforces the configured CPU & GPU budgets on `engine` by evicting cold LRU items
        // from AssetPipeline caches, AudioServer stream cache, and unpinned Render::TextureCache.
        EvictionResult enforceEngineMemoryBudget(Engine &engine);

        // Evicts all currently unpinned/cold entries from CPU caches, AudioServer stream cache,
        // and Render::TextureCache regardless of current budget thresholds.
        EvictionResult purgeEngineColdCaches(Engine &engine);

    } // namespace Assets
} // namespace Genesis

#endif /* __GENESIS_ASSET_MEMORY_BUDGET_HPP__ */
