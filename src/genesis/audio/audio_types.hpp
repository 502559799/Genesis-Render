/*
 * Genesis Render - Audio subsystem core types and acoustic utilities
 *
 * Inspired by Godot Engine (master branch) AudioServer / AudioStream /
 * AudioEffect architecture, adapted to Genesis ECS & multi-backend runtime.
 */
#ifndef __GENESIS_AUDIO_TYPES_HPP__
#define __GENESIS_AUDIO_TYPES_HPP__

#include "foundation_layer/math/math.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>

namespace Genesis
{
    namespace Audio
    {
        using VoiceId = uint64_t;
        constexpr VoiceId kInvalidVoiceId = 0;

        constexpr uint32_t kDefaultSampleRate = 48000;
        constexpr uint32_t kDefaultMixBlockFrames = 512;
        constexpr uint32_t kSpectrumFftSize = 1024;
        constexpr uint32_t kSpectrumBandCount = 32;
        constexpr float kSilenceFloorDb = -80.0f;
        constexpr float kSpeedOfSoundMetersPerSec = 343.0f;

        struct StereoFrame
        {
            float left = 0.0f;
            float right = 0.0f;

            constexpr StereoFrame() = default;
            constexpr StereoFrame(float l, float r) : left(l), right(r) {}

            StereoFrame operator+(const StereoFrame &o) const { return {left + o.left, right + o.right}; }
            StereoFrame operator*(float s) const { return {left * s, right * s}; }
            StereoFrame &operator+=(const StereoFrame &o)
            {
                left += o.left;
                right += o.right;
                return *this;
            }
        };

        inline float sanitizeSample(float v)
        {
            if (!std::isfinite(v)) return 0.0f;
            return v;
        }

        inline float dbToLinear(float db)
        {
            if (db <= kSilenceFloorDb) return 0.0f;
            return std::pow(10.0f, db * 0.05f);
        }

        inline float linearToDb(float linear)
        {
            if (linear <= 1e-4f) return kSilenceFloorDb;
            return 20.0f * std::log10(linear);
        }

        // Equal-power stereo panning for pan in [-1 (left), +1 (right)].
        // Normalised so pan == -1 yields (1, 0), pan == +1 yields (0, 1),
        // and pan == 0 yields (sqrt(0.5), sqrt(0.5)).
        inline void equalPowerPanGains(float pan, float &out_left, float &out_right)
        {
            const float clamped = Math::clampf(pan, -1.0f, 1.0f);
            const float angle = (clamped + 1.0f) * (Math::PI * 0.25f);
            out_left = std::cos(angle);
            out_right = std::sin(angle);
        }

        // Godot AudioStreamPlayer3D::AttenuationModel
        enum class AttenuationModel : uint32_t
        {
            InverseDistance = 0,
            InverseSquareDistance = 1,
            Logarithmic = 2,
            Disabled = 3,
        };

        inline const char *attenuationModelName(AttenuationModel m)
        {
            switch (m)
            {
            case AttenuationModel::InverseDistance: return "InverseDistance";
            case AttenuationModel::InverseSquareDistance: return "InverseSquareDistance";
            case AttenuationModel::Logarithmic: return "Logarithmic";
            case AttenuationModel::Disabled: return "Disabled";
            }
            return "InverseDistance";
        }

        // Godot AudioStreamPlayer3D::DopplerTracking
        enum class DopplerTracking : uint32_t
        {
            Disabled = 0,
            IdleStep = 1,
            PhysicsStep = 2,
        };

        inline const char *dopplerTrackingName(DopplerTracking d)
        {
            switch (d)
            {
            case DopplerTracking::Disabled: return "Disabled";
            case DopplerTracking::IdleStep: return "IdleStep";
            case DopplerTracking::PhysicsStep: return "PhysicsStep";
            }
            return "Disabled";
        }

        enum class AudioWaveform : uint32_t
        {
            Sine = 0,
            Triangle = 1,
            Saw = 2,
            Square = 3,
            WhiteNoise = 4,
            SynthChord = 5,
        };

        inline const char *audioWaveformName(AudioWaveform w)
        {
            switch (w)
            {
            case AudioWaveform::Sine: return "Sine";
            case AudioWaveform::Triangle: return "Triangle";
            case AudioWaveform::Saw: return "Saw";
            case AudioWaveform::Square: return "Square";
            case AudioWaveform::WhiteNoise: return "WhiteNoise";
            case AudioWaveform::SynthChord: return "SynthChord";
            }
            return "Sine";
        }

        enum class ReactiveBand : uint32_t
        {
            Full = 0,
            SubBass = 1,
            Bass = 2,
            LowMid = 3,
            Mid = 4,
            HighMid = 5,
            Treble = 6,
        };

        inline const char *reactiveBandName(ReactiveBand b)
        {
            switch (b)
            {
            case ReactiveBand::Full: return "Full";
            case ReactiveBand::SubBass: return "SubBass";
            case ReactiveBand::Bass: return "Bass";
            case ReactiveBand::LowMid: return "LowMid";
            case ReactiveBand::Mid: return "Mid";
            case ReactiveBand::HighMid: return "HighMid";
            case ReactiveBand::Treble: return "Treble";
            }
            return "Full";
        }

        struct AudioBandLevels
        {
            float sub_bass = 0.0f;       // 20 - 60 Hz
            float bass = 0.0f;           // 60 - 250 Hz
            float low_mid = 0.0f;        // 250 - 500 Hz
            float mid = 0.0f;            // 500 - 2000 Hz
            float high_mid = 0.0f;       // 2000 - 4000 Hz
            float treble = 0.0f;         // 4000 - 16000 Hz
            float rms = 0.0f;            // Stereo power-preserving RMS
            float peak = 0.0f;           // Max(|L|, |R|)
            float spectral_flux = 0.0f;  // Positive onset energy flux
            float beat_strength = 0.0f;  // Decaying envelope [0..1] triggered on beats
            bool beat_detected = false;  // True when a beat fired in the latest analysis window
            uint64_t beat_sequence = 0;  // Monotonically incremented per distinct beat event

            float levelForBand(ReactiveBand band) const
            {
                switch (band)
                {
                case ReactiveBand::SubBass: return sub_bass;
                case ReactiveBand::Bass: return bass;
                case ReactiveBand::LowMid: return low_mid;
                case ReactiveBand::Mid: return mid;
                case ReactiveBand::HighMid: return high_mid;
                case ReactiveBand::Treble: return treble;
                case ReactiveBand::Full:
                default:
                    return std::max(rms * 2.2f, std::max(bass, std::max(mid, treble)));
                }
            }
        };

        struct SpectrumSnapshot
        {
            std::array<float, kSpectrumBandCount> bands{};      // Normalised [0..1] log-spaced display bars
            std::array<float, kSpectrumBandCount> band_peaks{}; // Peak-hold [0..1] bars
            std::array<float, kSpectrumBandCount> linear_magnitudes{}; // Raw linear magnitudes per band
            AudioBandLevels summary;
            uint32_t sample_rate = kDefaultSampleRate;
        };

        struct BusMeterSnapshot
        {
            std::string name;
            std::string send;
            float volume_db = 0.0f;
            bool mute = false;
            bool solo = false;
            bool bypass_effects = false;
            float peak_left_db = kSilenceFloorDb;
            float peak_right_db = kSilenceFloorDb;
            float rms_left_db = kSilenceFloorDb;
            float rms_right_db = kSilenceFloorDb;
            bool active = false;
        };

    } // namespace Audio
} // namespace Genesis

#endif /* __GENESIS_AUDIO_TYPES_HPP__ */
