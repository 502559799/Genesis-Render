#pragma once

#include <algorithm>
#include <cstdint>
#include <string_view>

namespace Genesis::Render
{
    // Inherit is scene-only. Scene explicitly preserves the author's budgets.
    enum class EffectTier { Inherit, Scene, Auto, Low, Medium, High };

    inline const char *tierName(EffectTier tier)
    {
        switch (tier)
        {
        case EffectTier::Scene: return "scene";
        case EffectTier::Auto: return "auto";
        case EffectTier::Low: return "low";
        case EffectTier::Medium: return "medium";
        case EffectTier::High: return "high";
        default: return "inherit";
        }
    }

    inline EffectTier parseTier(std::string_view name)
    {
        for (auto t : {EffectTier::Scene, EffectTier::Auto, EffectTier::Low, EffectTier::Medium, EffectTier::High})
            if (name == tierName(t)) return t;
        return EffectTier::Inherit;
    }

    struct QualityDevice
    {
        uint32_t ram_mib = 0; // System memory, not free RAM or a VRAM budget. 0 = unknown.
        uint32_t max_texture = 0;
        bool compute = false;
        bool mobile = false;
    };

    // Calibrate on the scene's own GPU work, without a synthetic benchmark.
    // A bounded observation period and a one-way cap keep the atlas stable.
    class QualityCalibration
    {
    public:
        bool active() const { return cap_ == EffectTier::High && attempts_ < 24 && samples_ < 8; }
        EffectTier cap() const { return cap_; }
        void submitted() { if (active()) ++attempts_; }
        void interrupt() { slow_ = severe_ = 0; }
        bool observe(double ms, EffectTier initial)
        {
            if (!active()) return false;
            ++samples_;
            // Leave ordinary frame-time fluctuations to dynamic resolution.
            // Severe load means three samples each over four 30 Hz budgets.
            severe_ = ms > 4.0 * (1000.0 / 30.0) ? severe_ + 1 : 0;
            slow_ = ms > 2.0 * (1000.0 / 30.0) ? slow_ + 1 : 0;
            if (severe_ >= 3) cap_ = EffectTier::Low;
            else if (initial == EffectTier::High && slow_ >= 4) cap_ = EffectTier::Medium;
            return cap_ != EffectTier::High;
        }
    private:
        unsigned samples_ = 0, attempts_ = 0, slow_ = 0, severe_ = 0;
        EffectTier cap_ = EffectTier::High;
    };

    struct EffectLimits
    {
        uint32_t atlas, cascades, reflection_steps, volume_steps, probes_per_frame;
    };

    struct EffectQuality
    {
        EffectTier requested = EffectTier::Scene;
        EffectTier effective = EffectTier::Scene;
        const char *reason = "authored";
        EffectLimits limits{UINT32_MAX, 4, 96, 40, 36};
        bool compact = false;

        static EffectQuality resolve(EffectTier request, QualityDevice device, EffectTier cap = EffectTier::High)
        {
            EffectQuality q;
            q.requested = q.effective = request == EffectTier::Inherit ? EffectTier::Scene : request;
            if (request == EffectTier::Auto)
            {
                q.effective = EffectTier::Medium;
                if (device.max_texture && device.max_texture <= 4096)
                {
                    q.effective = EffectTier::Low;
                    q.reason = "texture_limit";
                }
                else if (device.ram_mib && device.ram_mib <= 4096)
                {
                    q.effective = EffectTier::Low;
                    q.reason = "low_memory";
                }
                else if (!device.ram_mib || !device.max_texture) q.reason = "unknown_capacity";
                else if (device.ram_mib < 7680) q.reason = "moderate_memory";
                else if (device.max_texture < 16384) q.reason = "moderate_texture_limit";
                else if (!device.compute) q.reason = "no_compute";
                else
                {
                    q.effective = EffectTier::High;
                    q.reason = "high_capacity";
                }
                if (device.mobile && q.effective != EffectTier::Low &&
                    (cap == EffectTier::Low || (cap == EffectTier::Medium && q.effective == EffectTier::High)))
                {
                    q.effective = cap;
                    q.reason = "sustained_gpu_load";
                }
            }
            else if (q.effective != EffectTier::Scene) q.reason = "manual";
            switch (q.effective)
            {
            case EffectTier::Low:    q.limits = {512, 1, 32, 8, 4}; break;
            case EffectTier::Medium: q.limits = {1024, 2, 64, 16, 12}; break;
            case EffectTier::High:   q.limits = {2048, 4, 96, 32, 24}; break;
            default: break;
            }
            if (device.max_texture) q.limits.atlas = std::min(q.limits.atlas, device.max_texture);
            q.compact = device.mobile && q.effective == EffectTier::Low;
            return q;
        }

        const char *atmosphereShader() const
        {
            return compact ? "post/atmosphere_low.frag" : "post/atmosphere.frag";
        }

        const char *depthOfFieldShader() const
        {
            return compact ? "post/depth_of_field_low.frag" : "post/depth_of_field.frag";
        }

        uint32_t atlasSize(uint32_t requested_size) const
        {
            return std::min(std::max(256u, requested_size), limits.atlas);
        }
    };
}
