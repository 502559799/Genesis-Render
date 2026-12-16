#pragma once

#include "debug/frame_profile.hpp"
#include "renderer/render_system.hpp"
#include "json.hpp"
#include <deque>

namespace Genesis::Editor
{
    struct FrameSample : Profile::Frame
    {
        double simulation_ms = 0;
        float threshold = 0;
        Render::RenderStats render;
        std::vector<Render::PassRoute> routes;
        std::string source_error;

        bool slow() const { return wall_ms >= threshold; }
        Profile::Metric largest(Profile::Metric first, Profile::Metric last) const;
        const char *waitSite() const;
        nlohmann::json json() const;
    };

    struct FrameHistory
    {
        using Sample = std::shared_ptr<FrameSample>;
        static constexpr size_t capacity = 300, slow_capacity = 32;
        bool enabled = true;
        float threshold = 33.3f;
        std::deque<Sample> recent, slow;
        Sample pinned, worst, last_3d_slow;
        void append(Sample sample);
        void clear();
        Sample selected() const;
        nlohmann::json report() const;
    };
}
