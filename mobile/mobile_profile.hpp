#pragma once

#include "assets/asset_pipeline.hpp"
#include "debug/frame_profile.hpp"
#include "engine/engine.hpp"
#include "frame_window.hpp"
#include <SDL2/SDL.h>

namespace Genesis::Mobile
{
    // Share the engine's normal resolution sample when available. Hold one
    // submitted frame until its timestamps arrive, never wait for the GPU.
    class PlayerProfile
    {
    public:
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
            SDL_Log("Genesis pacing frame=%llu resumes=%llu intervals=%u duration_ms=%.2f submit_fps=%.2f "
                    "p50_ms=%.2f p95_ms=%.2f p99_ms=%.2f max_ms=%.2f over33=%u over50=%u "
                    "thermal=%s ceiling=%.4f scale=%.4f cpu_asset_bytes=%llu gpu_texture_bytes=%llu",
                    (unsigned long long)engine.frameCount(), (unsigned long long)engine.resumeCount(),
                    s.intervals, s.duration_ms, s.intervals * 1000. / s.duration_ms,
                    s.p50_ms, s.p95_ms, s.p99_ms, s.max_ms, s.over33, s.over50,
                    state, render.resolutionCeiling(cap), engine.render().stats().render_scale,
                    (unsigned long long)bytes, (unsigned long long)engine.render().scene().textures().gpuBytes());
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
                        "frame_ms=%.2f render_cpu_ms=%.2f upload_ms=%.3f gpu_ms=%.2f draws=%u",
                        engine.fps(), width_, height_, output_width_, output_height_, source_,
                        sample_->wall_ms, cpu[Profile::Render].ms, cpu[Profile::Upload].ms,
                        gpu ? gpu->ms : -1., draws_);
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
    };
}
