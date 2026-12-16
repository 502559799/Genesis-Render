/*
 * Genesis Render - Runtime CPU/GPU Memory Budget & LRU Eviction Telemetry (P1-4)
 */
#include "assets/memory_budget.hpp"
#include "assets/asset_pipeline.hpp"
#include "audio/audio_server.hpp"
#include "engine/engine.hpp"
#include "renderer/render_system.hpp"

#include <algorithm>
#include <cstdio>

namespace Genesis
{
    namespace Assets
    {
        const char *budgetStatusName(BudgetStatus status)
        {
            switch (status)
            {
            case BudgetStatus::Ok: return "ok";
            case BudgetStatus::Warning: return "warning";
            case BudgetStatus::Exceeded: return "exceeded";
            }
            return "ok";
        }

        BudgetStatus evaluateBudgetStatus(uint64_t used, uint64_t budget, float warning_threshold)
        {
            if (budget == 0) return BudgetStatus::Ok;
            if (used > budget) return BudgetStatus::Exceeded;
            const double ratio = double(used) / double(budget);
            if (ratio >= (double)std::clamp(warning_threshold, 0.1f, 0.99f))
                return BudgetStatus::Warning;
            return BudgetStatus::Ok;
        }

        std::string formatBytes(uint64_t bytes)
        {
            char buf[64];
            if (bytes >= 1024ull * 1024 * 1024)
                std::snprintf(buf, sizeof(buf), "%.2f GiB", double(bytes) / (1024.0 * 1024.0 * 1024.0));
            else if (bytes >= 1024ull * 1024)
                std::snprintf(buf, sizeof(buf), "%.2f MiB", double(bytes) / (1024.0 * 1024.0));
            else if (bytes >= 1024ull)
                std::snprintf(buf, sizeof(buf), "%.1f KiB", double(bytes) / 1024.0);
            else
                std::snprintf(buf, sizeof(buf), "%llu B", (unsigned long long)bytes);
            return buf;
        }

        MemoryBudgetSnapshot collectEngineMemoryBudget(Engine &engine, size_t max_top_consumers)
        {
            MemoryBudgetSnapshot snap;
            if (engine.hasAssets())
                snap.config = engine.assets().memoryBudget();

            std::vector<ResidentResourceInfo> items;
            if (engine.hasAssets())
                engine.assets().collectCpuCacheStats(snap.cpu_textures, snap.cpu_models, &items);
            else
            {
                snap.cpu_textures.name = "CPU Decoded Textures";
                snap.cpu_models.name = "CPU Decoded Models";
            }

            if (engine.hasAudio())
                engine.audio().collectStreamMemoryStats(snap.cpu_audio, &items);
            else
                snap.cpu_audio.name = "CPU Audio Streams";

            snap.cpu_total.name = "CPU Asset Cache Total";
            snap.cpu_total.used_bytes = snap.cpu_textures.used_bytes + snap.cpu_models.used_bytes + snap.cpu_audio.used_bytes;
            snap.cpu_total.budget_bytes = snap.config.cpu_asset_cache_bytes;
            snap.cpu_total.peak_bytes = snap.cpu_textures.peak_bytes + snap.cpu_models.peak_bytes + snap.cpu_audio.peak_bytes;
            snap.cpu_total.item_count = snap.cpu_textures.item_count + snap.cpu_models.item_count + snap.cpu_audio.item_count;
            snap.cpu_total.evicted_items = snap.cpu_textures.evicted_items + snap.cpu_models.evicted_items + snap.cpu_audio.evicted_items;
            snap.cpu_total.evicted_bytes = snap.cpu_textures.evicted_bytes + snap.cpu_models.evicted_bytes + snap.cpu_audio.evicted_bytes;
            snap.cpu_total.status = evaluateBudgetStatus(snap.cpu_total.used_bytes, snap.cpu_total.budget_bytes,
                                                         snap.config.warning_threshold);
            snap.cpu_textures.budget_bytes = snap.config.cpu_asset_cache_bytes;
            snap.cpu_models.budget_bytes = snap.config.cpu_asset_cache_bytes;
            snap.cpu_audio.budget_bytes = snap.config.cpu_asset_cache_bytes;
            snap.cpu_textures.status = evaluateBudgetStatus(snap.cpu_textures.used_bytes, snap.cpu_textures.budget_bytes, snap.config.warning_threshold);
            snap.cpu_models.status = evaluateBudgetStatus(snap.cpu_models.used_bytes, snap.cpu_models.budget_bytes, snap.config.warning_threshold);
            snap.cpu_audio.status = evaluateBudgetStatus(snap.cpu_audio.used_bytes, snap.cpu_audio.budget_bytes, snap.config.warning_threshold);

            engine.render().collectGpuMemoryStats(snap.gpu_textures, snap.gpu_meshes,
                                                  snap.gpu_render_targets, snap.gpu_transient_rings, &items);
            snap.gpu_textures.budget_bytes = snap.config.gpu_texture_bytes;
            snap.gpu_meshes.budget_bytes = snap.config.gpu_mesh_bytes;
            snap.gpu_render_targets.budget_bytes = snap.config.gpu_render_target_bytes;
            snap.gpu_textures.status = evaluateBudgetStatus(snap.gpu_textures.used_bytes, snap.gpu_textures.budget_bytes,
                                                            snap.config.warning_threshold);
            snap.gpu_meshes.status = evaluateBudgetStatus(snap.gpu_meshes.used_bytes, snap.gpu_meshes.budget_bytes,
                                                          snap.config.warning_threshold);
            snap.gpu_render_targets.status = evaluateBudgetStatus(snap.gpu_render_targets.used_bytes, snap.gpu_render_targets.budget_bytes,
                                                                  snap.config.warning_threshold);

            snap.gpu_total.name = "GPU Memory Total";
            snap.gpu_total.used_bytes = snap.gpu_textures.used_bytes + snap.gpu_meshes.used_bytes +
                                        snap.gpu_render_targets.used_bytes + snap.gpu_transient_rings.used_bytes;
            snap.gpu_total.budget_bytes = snap.config.total_gpu_bytes;
            snap.gpu_total.peak_bytes = snap.gpu_textures.peak_bytes + snap.gpu_meshes.peak_bytes +
                                        snap.gpu_render_targets.peak_bytes + snap.gpu_transient_rings.peak_bytes;
            snap.gpu_total.item_count = snap.gpu_textures.item_count + snap.gpu_meshes.item_count +
                                        snap.gpu_render_targets.item_count + snap.gpu_transient_rings.item_count;
            snap.gpu_total.evicted_items = snap.gpu_textures.evicted_items;
            snap.gpu_total.evicted_bytes = snap.gpu_textures.evicted_bytes;
            snap.gpu_total.status = evaluateBudgetStatus(snap.gpu_total.used_bytes, snap.gpu_total.budget_bytes,
                                                         snap.config.warning_threshold);

            snap.overall_status = BudgetStatus::Ok;
            for (BudgetStatus st : {snap.cpu_total.status, snap.gpu_textures.status, snap.gpu_meshes.status,
                                    snap.gpu_render_targets.status, snap.gpu_total.status})
            {
                if ((uint32_t)st > (uint32_t)snap.overall_status) snap.overall_status = st;
            }

            std::sort(items.begin(), items.end(), [](const ResidentResourceInfo &a, const ResidentResourceInfo &b) {
                return a.bytes > b.bytes;
            });
            if (max_top_consumers > 0 && items.size() > max_top_consumers)
                items.resize(max_top_consumers);
            snap.top_consumers = std::move(items);
            return snap;
        }

        EvictionResult enforceEngineMemoryBudget(Engine &engine)
        {
            EvictionResult total;
            if (!engine.hasAssets()) return total;
            const MemoryBudgetConfig cfg = engine.assets().memoryBudget();

            if (cfg.cpu_asset_cache_bytes > 0)
            {
                const uint64_t audio_bytes = engine.hasAudio() ? engine.audio().streamCacheBytes() : 0;
                const uint64_t asset_budget = (audio_bytes < cfg.cpu_asset_cache_bytes)
                                                  ? (cfg.cpu_asset_cache_bytes - audio_bytes) : 0;
                const EvictionResult a = engine.assets().trimCpuCaches(asset_budget);
                total.evicted_items += a.evicted_items;
                total.evicted_bytes += a.evicted_bytes;

                if (engine.hasAudio())
                {
                    const uint64_t remaining_cpu = engine.assets().cpuTextureCacheBytes() + engine.assets().cpuModelCacheBytes();
                    const uint64_t audio_target = (remaining_cpu < cfg.cpu_asset_cache_bytes)
                                                      ? (cfg.cpu_asset_cache_bytes - remaining_cpu) : 0;
                    const EvictionResult au = engine.audio().trimStreamCache(audio_target);
                    total.evicted_items += au.evicted_items;
                    total.evicted_bytes += au.evicted_bytes;
                }
            }

            if (cfg.gpu_texture_bytes > 0)
            {
                const EvictionResult g = engine.render().enforceGpuTextureBudget(cfg.gpu_texture_bytes, 0);
                total.evicted_items += g.evicted_items;
                total.evicted_bytes += g.evicted_bytes;
            }
            return total;
        }

        EvictionResult purgeEngineColdCaches(Engine &engine)
        {
            EvictionResult total;
            if (engine.hasAssets())
            {
                const EvictionResult a = engine.assets().trimCpuCaches(0);
                total.evicted_items += a.evicted_items;
                total.evicted_bytes += a.evicted_bytes;
            }
            if (engine.hasAudio())
            {
                const EvictionResult au = engine.audio().trimStreamCache(0);
                total.evicted_items += au.evicted_items;
                total.evicted_bytes += au.evicted_bytes;
            }
            const EvictionResult g = engine.render().enforceGpuTextureBudget(0, 0);
            total.evicted_items += g.evicted_items;
            total.evicted_bytes += g.evicted_bytes;
            return total;
        }

        namespace
        {
            nlohmann::json categoryToJson(const MemoryCategoryStats &c)
            {
                return nlohmann::json{
                    {"name", c.name},
                    {"used_bytes", c.used_bytes},
                    {"budget_bytes", c.budget_bytes},
                    {"peak_bytes", c.peak_bytes},
                    {"usage_ratio", c.usageRatio()},
                    {"item_count", c.item_count},
                    {"evicted_items", c.evicted_items},
                    {"evicted_bytes", c.evicted_bytes},
                    {"status", budgetStatusName(c.status)},
                };
            }
        } // namespace

        nlohmann::json MemoryBudgetSnapshot::toJson() const
        {
            nlohmann::json j;
            j["overall_status"] = budgetStatusName(overall_status);
            j["config"] = {
                {"cpu_asset_cache_bytes", config.cpu_asset_cache_bytes},
                {"gpu_texture_bytes", config.gpu_texture_bytes},
                {"gpu_mesh_bytes", config.gpu_mesh_bytes},
                {"gpu_render_target_bytes", config.gpu_render_target_bytes},
                {"total_gpu_bytes", config.total_gpu_bytes},
                {"warning_threshold", config.warning_threshold},
                {"auto_evict", config.auto_evict},
            };
            j["cpu"] = {
                {"textures", categoryToJson(cpu_textures)},
                {"models", categoryToJson(cpu_models)},
                {"audio", categoryToJson(cpu_audio)},
                {"total", categoryToJson(cpu_total)},
            };
            j["gpu"] = {
                {"textures", categoryToJson(gpu_textures)},
                {"meshes", categoryToJson(gpu_meshes)},
                {"render_targets", categoryToJson(gpu_render_targets)},
                {"transient_rings", categoryToJson(gpu_transient_rings)},
                {"total", categoryToJson(gpu_total)},
            };
            nlohmann::json top = nlohmann::json::array();
            for (const auto &it : top_consumers)
            {
                top.push_back({
                    {"key", it.key},
                    {"category", it.category},
                    {"bytes", it.bytes},
                    {"last_used", it.last_used},
                    {"pinned", it.pinned},
                });
            }
            j["top_consumers"] = std::move(top);
            return j;
        }
    } // namespace Assets
} // namespace Genesis
