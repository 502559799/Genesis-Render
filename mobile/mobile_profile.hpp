#pragma once

#include "debug/frame_profile.hpp"
#include "engine/engine.hpp"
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

    private:
        std::shared_ptr<Profile::Frame> sample_;
        uint64_t next_ms_ = 0, sampled_at_ = 0;
        uint32_t width_ = 0, height_ = 0, output_width_ = 0, output_height_ = 0, draws_ = 0;
        const char *source_ = "fixed";
    };
}
