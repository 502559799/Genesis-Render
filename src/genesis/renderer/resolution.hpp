#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace Genesis::Render
{
    // Player defaults only. Scene-authored and runtime settings take priority.
    enum class ResolutionPreset { Scene, Adaptive, Quality, Performance };

    struct ResolutionDefaults
    {
        bool automatic = false;
        float ceiling = 1.f, floor = .5f, target_ms = 16.67f;

        static ResolutionDefaults forScene(ResolutionPreset preset, bool authored)
        {
            if (authored) return {};
            switch (preset)
            {
            case ResolutionPreset::Adaptive: return {true, 1.f, .5f, 16.67f};
            case ResolutionPreset::Quality: return {true, 1.f, .75f, 33.33f};
            case ResolutionPreset::Performance: return {true, .75f, .5f, 16.67f};
            default: return {};
            }
        }
    };

    // Normally sampled every fourth submitted frame. A larger recovery window and
    // asymmetric thresholds keep adjacent scale levels from chasing vsync.
    class ResolutionController
    {
    public:
        static float clampScale(float value)
        {
            return std::isfinite(value) ? std::clamp(value, 0.5f, 1.f) : 1.f;
        }
        static uint32_t extent(uint32_t size, float scale)
        {
            return std::max(1u, uint32_t(std::round(size * clampScale(scale))));
        }
        bool configure(bool automatic, float ceiling, float floor, float target)
        {
            ceiling = clampScale(ceiling);
            floor = std::min(ceiling, clampScale(floor));
            target = std::isfinite(target) ? std::clamp(target, 0.25f, 100.f) : 16.67f;
            if (auto_ == automatic && max_ == ceiling && min_ == floor && target_ == target) return false;
            scale_ = !automatic || !auto_ ? ceiling : std::clamp(scale_, floor, ceiling);
            auto_ = automatic;
            max_ = ceiling;
            min_ = floor;
            target_ = target;
            resetSamples();
            return true;
        }
        void resetSamples()
        {
            average_ = 0;
            over_ = under_ = cooldown_ = severe_ = 0;
        }
        // Reject missing/disjoint queries, but allow sustained sub-4 FPS GPU
        // workloads through. A single long shader compile cannot trigger a cut.
        static bool validTiming(double ms) { return std::isfinite(ms) && ms > 0 && ms <= 4000; }
        bool sample(double ms)
        {
            if (!auto_ || !validTiming(ms)) { severe_ = 0; return false; }
            if (cooldown_) { --cooldown_; return false; }
            if (ms > 250)
            {
                // Preserve the old outlier filter unless three consecutive
                // timestamps confirm overload. Don't feed these into the EMA.
                if (scale_ <= min_ || ++severe_ < 3) return false;
                scale_ = min_;
                resetSamples();
                cooldown_ = 5;
                return true;
            }
            severe_ = 0;
            // Limit the influence of individual shader compilations / uploads.
            ms = std::min(ms, 2.0 * target_);
            average_ = average_ ? average_ * 0.75 + ms * 0.25 : ms;
            over_ = ms > target_ && average_ > target_ * 1.10 ? over_ + 1 : 0;
            under_ = ms < target_ && average_ < target_ * 0.72 ? under_ + 1 : 0;
            const float next = std::clamp(scale_ + (over_ >= 5 ? -0.0625f : under_ >= 10 ? 0.0625f : 0.f),
                                          min_, max_);
            if (scale_ == next) return false;
            scale_ = next;
            resetSamples();
            cooldown_ = 5;
            return true;
        }
        float scale() const { return scale_; }
    private:
        bool auto_ = false;
        float min_ = 0.5f, max_ = 1, target_ = 16.67f, scale_ = 1;
        double average_ = 0;
        unsigned over_ = 0, under_ = 0, cooldown_ = 0, severe_ = 0;
    };
}
