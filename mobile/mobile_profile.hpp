#pragma once

#include "assets/asset_pipeline.hpp"
#include "debug/frame_profile.hpp"
#include "engine/engine.hpp"
#include "frame_window.hpp"
#include <SDL2/SDL.h>
#if defined(__APPLE__)
#include <mach/mach.h>
#endif

namespace Genesis::Mobile
{
    // Share the engine's normal resolution sample when available. Hold one
    // submitted frame until its timestamps arrive, never wait for the GPU.
    class PlayerProfile
    {
    public:
        // session.open() has submitted its boot tick. This excludes platform
        // startup before SDL main and does not wait for display presentation.
        static void startup(Engine &engine, Profile::Clock::time_point start,
                            double stage_ms, double package_ms, double first_tick_ms)
        {
            const auto elapsed = std::chrono::duration<double, std::milli>(Profile::Clock::now() - start);
            const auto &caps = engine.render().device()->info();
            const auto &cache = engine.render().scene().textures();
            const auto &w = engine.render().pipelineWarmup();
            const auto &d = engine.render().qualityDevice();
            const auto &frame = engine.render().stats();
            const auto &q = frame.quality;
            SDL_Log("Genesis startup boot_ms=%.3f astc=%d etc2=%d gpu_texture_bytes=%llu "
                    "prewarm=%d warm_ms=%.3f warm_created=%u warm_hits=%u warm_failed=%u warm_limited=%d "
                    "first_ready=%d first_created=%u first_failed=%u first_create_ms=%.3f "
                    "tier_request=%s tier=%s tier_reason=%s ram_mib=%u max_texture=%u compute=%d "
                    "shadow_atlas=%u cascades=%u reflection_steps=%u volume_steps=%u probes_updated=%u "
                    "stage_ms=%.3f package_ms=%.3f first_tick_ms=%.3f cache_hit=%d",
                    elapsed.count(), int(caps.supports_astc_ldr), int(caps.supports_etc2),
                    (unsigned long long)cache.gpuBytes(), int(w.requested), w.elapsed_ms,
                    unsigned(w.warm.created), unsigned(w.warm.hits), unsigned(w.warm.failed), int(w.limited),
                    int(w.first_ready), unsigned(w.first.created), unsigned(w.first.failed), w.first.create_ms,
                    Render::tierName(q.requested), Render::tierName(q.effective), q.reason,
                    d.ram_mib, d.max_texture, int(d.compute), frame.shadow_atlas, frame.shadow_cascades,
                    frame.reflection_steps, frame.volume_steps, frame.atmosphere.updated,
                    stage_ms, package_ms, first_tick_ms, int(engine.packageCacheHit()));
            for (const auto &item : cache.list())
            {
                if (!item.texture || item.pages) continue;
                const auto format = item.texture->format();
                const auto levels = item.texture->mipLevels();
                SDL_Log("Genesis texture codec=%s format=%s width=%u height=%u levels=%u bytes=%llu",
                        item.ktx_codec ? item.ktx_codec : "Image", RHI::pixelFormatName(format),
                        item.width, item.height, levels,
                        (unsigned long long)RHI::textureMipBytes(format, item.width, item.height, levels));
            }
        }

        template<class Tick>
        bool tick(Engine &engine, Tick advance)
        {
            const auto before = engine.frameCount();
            const auto resumes = engine.resumeCount();
            const bool alive = engine.inBackground() ? advance() : sampledTick(engine, advance);
            if (engine.inBackground() || engine.resumeCount() != resumes)
            {
                sample_.reset();
                next_ms_ = 0;
                window_.reset();
            }
            if (engine.frameCount() != before)
            {
                FrameSummary summary;
                const auto now = Profile::Clock::now().time_since_epoch();
                if (window_.submit(std::chrono::duration<double, std::milli>(now).count(), summary))
                    report(engine, summary);
            }
            return alive;
        }

    private:
        static void report(Engine &engine, const FrameSummary &s)
        {
            const auto &render = engine.render().settings();
            const auto &thermal = engine.thermalPolicy();
            const float cap = engine.config().resolution_preset == Render::ResolutionPreset::Adaptive
                                  ? thermal.ceiling() : 1.f;
            const char *state = "unknown";
            switch (thermal.state())
            {
            case Platform::ThermalState::Normal: state = "normal"; break;
            case Platform::ThermalState::Warm: state = "warm"; break;
            case Platform::ThermalState::Serious: state = "serious"; break;
            case Platform::ThermalState::Critical: state = "critical"; break;
            default: break;
            }
            const auto bytes = engine.hasAssets() ? engine.assets().cpuTextureCacheBytes() +
                                                    engine.assets().cpuModelCacheBytes() : 0;
            const auto &frame = engine.render().stats();
            SDL_Log("Genesis pacing frame=%llu resumes=%llu intervals=%u duration_ms=%.2f submit_fps=%.2f "
                    "p50_ms=%.2f p95_ms=%.2f p99_ms=%.2f max_ms=%.2f over33=%u over50=%u "
                    "thermal=%s ceiling=%.4f scale=%.4f cpu_asset_bytes=%llu gpu_texture_bytes=%llu "
                    "tier=%s tier_reason=%s compact=%d shadow_atlas=%u cascades=%u reflection_steps=%u volume_steps=%u probes_updated=%u",
                    (unsigned long long)engine.frameCount(), (unsigned long long)engine.resumeCount(),
                    s.intervals, s.duration_ms, s.intervals * 1000. / s.duration_ms,
                    s.p50_ms, s.p95_ms, s.p99_ms, s.max_ms, s.over33, s.over50,
                    state, render.resolutionCeiling(cap), frame.render_scale,
                    (unsigned long long)bytes, (unsigned long long)engine.render().scene().textures().gpuBytes(),
                    Render::tierName(frame.quality.effective), frame.quality.reason, int(frame.quality.compact),
                    frame.shadow_atlas, frame.shadow_cascades,
                    frame.reflection_steps, frame.volume_steps, frame.atmosphere.updated);
#if defined(__APPLE__)
            // iOS charges physical footprint to the task. Sample once per
            // pacing window, without querying the system on every frame.
            task_vm_info_data_t vm{};
            mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
            if (task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&vm), &count) == KERN_SUCCESS &&
                count >= TASK_VM_INFO_REV1_COUNT)
                SDL_Log("Genesis memory footprint_bytes=%llu", (unsigned long long)vm.phys_footprint);
#endif
        }

        template<class Tick>
        bool sampledTick(Engine &engine, Tick &advance)
        {
            const auto frame = engine.frameCount();
            if (sample_ && (sample_->result() || !sample_->gpu || frame >= sampled_at_ + 12))
            {
                const auto *gpu = sample_->result();
                const auto &cpu = sample_->counters;
                SDL_Log("Genesis profile fps=%.1f scene=%ux%u output=%ux%u source=%s "
                        "frame_ms=%.2f render_cpu_ms=%.2f upload_ms=%.3f gpu_ms=%.2f draws=%u "
                        "post_draws=%u post_write_bytes=%llu post_targets=%u post_target_bytes=%llu "
                        "capture_bytes=%llu post_output=%s gpu_particles=%u particle_dispatches=%u "
                        "particle_fallbacks=%u particle_upload_bytes=%llu mesh_particles=%u particle_mesh_draws=%u "
                        "soft_particles=%u particle_depth_passes=%u particle_depth_fallbacks=%u particle_mesh_fallbacks=%u "
                        "surface_layer_draws=%u surface_layer_shadow_draws=%u "
                        "surface_fx_draws=%u surface_fx_depth_passes=%u surface_fx_fallbacks=%u background_captures=%u "
                        "overdraw_raw=%.2f overdraw_eff=%.2f overdraw_max=%u overdraw_half=%u overdraw_half_passes=%u "
                        "overdraw_tight=%u overdraw_culled=%u overdraw_splits=%u",
                        engine.fps(), width_, height_, output_width_, output_height_, source_,
                        sample_->wall_ms, cpu[Profile::Render].ms, cpu[Profile::Upload].ms,
                        gpu ? gpu->ms : -1., draws_, post_.draws, (unsigned long long)post_.write_bytes,
                        post_.targets, (unsigned long long)post_.target_bytes,
                        (unsigned long long)post_.capture_bytes, post_.output, gpu_particles_, particle_dispatches_,
                        particle_fallbacks_, (unsigned long long)particle_upload_bytes_, mesh_particles_, particle_mesh_draws_,
                        soft_particles_, particle_depth_passes_, particle_depth_fallbacks_, particle_mesh_fallbacks_,
                        surface_layer_draws_, surface_layer_shadow_draws_,
                        surface_fx_draws_, surface_fx_depth_passes_, surface_fx_fallbacks_, background_captures_,
                        overdraw_raw_, overdraw_eff_, overdraw_max_, overdraw_half_, overdraw_half_passes_,
                        overdraw_tight_, overdraw_culled_, overdraw_splits_);
                sample_.reset();
            }
            if (sample_ || frame % 4 || SDL_GetTicks64() < next_ms_) return advance();
            auto sample = std::make_shared<Profile::Frame>();
            Profile::Capture scope(sample);
            const bool alive = advance();
            scope.finish();
            if (sample->index)
            {
                const auto &stats = engine.render().stats();
                width_ = stats.scene_width;
                height_ = stats.scene_height;
                output_width_ = stats.output_width;
                output_height_ = stats.output_height;
                source_ = stats.resolution_source;
                draws_ = stats.draw_calls;
                gpu_particles_ = stats.gpu_particles;
                particle_dispatches_ = stats.particle_dispatches;
                particle_fallbacks_ = stats.particle_fallbacks;
                particle_upload_bytes_ = stats.particle_upload_bytes;
                mesh_particles_ = stats.mesh_particles;
                particle_mesh_draws_ = stats.particle_mesh_draws;
                particle_mesh_fallbacks_ = stats.particle_mesh_fallbacks;
                soft_particles_ = stats.soft_particles;
                particle_depth_passes_ = stats.particle_depth_passes;
                particle_depth_fallbacks_ = stats.particle_depth_fallbacks;
                surface_layer_draws_ = stats.surface_layer_draws;
                surface_layer_shadow_draws_ = stats.surface_layer_shadow_draws;
                surface_fx_draws_ = stats.surface_fx_draws;
                surface_fx_depth_passes_ = stats.surface_fx_depth_passes;
                surface_fx_fallbacks_ = stats.surface_fx_fallbacks;
                background_captures_ = stats.background_captures;
                overdraw_raw_ = stats.overdraw.raw_fill_ratio;
                overdraw_eff_ = stats.overdraw.effective_fill_ratio;
                overdraw_max_ = stats.overdraw.max_layers;
                overdraw_half_ = stats.overdraw.half_res_particles;
                overdraw_half_passes_ = stats.overdraw.half_res_passes;
                overdraw_tight_ = stats.overdraw.tight_cutout_particles;
                overdraw_culled_ = stats.overdraw.culled_occluded + stats.overdraw.culled_budget +
                                   stats.overdraw.culled_near_size + stats.overdraw.culled_subpixel;
                overdraw_splits_ = stats.overdraw.depth_pass_splits;
                post_ = stats.post;
                sample_ = std::move(sample);
                sampled_at_ = frame;
            }
            next_ms_ = SDL_GetTicks64() + 2000;
            return alive;
        }

        FrameWindow window_;
        std::shared_ptr<Profile::Frame> sample_;
        uint64_t next_ms_ = 0, sampled_at_ = 0;
        uint32_t width_ = 0, height_ = 0, output_width_ = 0, output_height_ = 0, draws_ = 0;
        const char *source_ = "fixed";
        uint32_t gpu_particles_ = 0, particle_dispatches_ = 0, particle_fallbacks_ = 0;
        uint64_t particle_upload_bytes_ = 0;
        uint32_t mesh_particles_ = 0, particle_mesh_draws_ = 0, particle_mesh_fallbacks_ = 0;
        uint32_t soft_particles_ = 0, particle_depth_passes_ = 0, particle_depth_fallbacks_ = 0;
        uint32_t surface_layer_draws_ = 0, surface_layer_shadow_draws_ = 0;
        uint32_t surface_fx_draws_ = 0, surface_fx_depth_passes_ = 0, surface_fx_fallbacks_ = 0, background_captures_ = 0;
        float overdraw_raw_ = 0.0f, overdraw_eff_ = 0.0f;
        uint32_t overdraw_max_ = 0, overdraw_half_ = 0, overdraw_half_passes_ = 0;
        uint32_t overdraw_tight_ = 0, overdraw_culled_ = 0, overdraw_splits_ = 0;
        Render::PostStats post_;
    };
}
