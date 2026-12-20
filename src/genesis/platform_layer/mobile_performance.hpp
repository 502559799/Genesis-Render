#pragma once

#include <cstdint>

namespace Genesis::Platform
{
    enum class ThermalState { Unknown, Normal, Warm, Serious, Critical };

    inline ThermalState androidThermalState(int status)
    {
        // PowerManager.THERMAL_STATUS_*; some older HALs report INT_MIN.
        if (status < 0 || status > 6) return ThermalState::Unknown;
        if (status >= 4) return ThermalState::Critical;
        if (status == 3) return ThermalState::Serious;
        return status ? ThermalState::Warm : ThermalState::Normal;
    }

    ThermalState readThermalState();

    class ThermalPolicy
    {
    public:
        bool due(uint64_t now_ms) const { return now_ms >= next_ms_; }
        void update(uint64_t now_ms, ThermalState state)
        {
            state_ = state;
            next_ms_ = now_ms + 5000;
            // Tighten immediately. Relax only after six consecutive cooler
            // samples. Missing data cannot trigger a new cap or count as cool.
            if (state == ThermalState::Unknown)
            {
                cooler_ = 0;
                if (now_ms - last_valid_ms_ >= 30000) ceiling_ = 1.f;
                return;
            }
            last_valid_ms_ = now_ms;
            const float requested = state == ThermalState::Critical ? .5f :
                                    state == ThermalState::Serious ? .75f : 1.f;
            if (requested <= ceiling_ || ++cooler_ >= 6)
            {
                ceiling_ = requested;
                cooler_ = 0;
            }
        }
        ThermalState state() const { return state_; }
        float ceiling() const { return ceiling_; }

    private:
        uint64_t next_ms_ = 0, last_valid_ms_ = 0;
        unsigned cooler_ = 0;
        ThermalState state_ = ThermalState::Unknown;
        float ceiling_ = 1.f;
    };
}
