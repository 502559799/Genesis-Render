/*
 * Genesis Render - Real-time stereo power FFT spectrum & onset beat detector
 *
 * Uses an exact dual-real packed 1024-point radix-2 FFT so left and right
 * channels are transformed independently without phase cancellation:
 *   |X_stereo[k]| = sqrt(0.5 * (|X_L[k]|^2 + |X_R[k]|^2))
 * Out-of-phase stereo signals (R = -L) retain full spectral energy and drive
 * audio-reactive particles identically to in-phase signals.
 */
#ifndef __GENESIS_AUDIO_ANALYSIS_HPP__
#define __GENESIS_AUDIO_ANALYSIS_HPP__

#include "audio/audio_types.hpp"

#include <array>
#include <cstdint>
#include <utility>
#include <vector>

namespace Genesis
{
    namespace Audio
    {
        class SpectrumAnalyzerProcessor
        {
        public:
            SpectrumAnalyzerProcessor();

            void reset(uint32_t sample_rate = kDefaultSampleRate);

            void setFloorDb(float floor_db) { floor_db_ = Math::clampf(floor_db, -96.0f, -24.0f); }
            float floorDb() const { return floor_db_; }

            void setSmoothing(float smoothing) { smoothing_ = Math::clampf(smoothing, 0.0f, 0.97f); }
            float smoothing() const { return smoothing_; }

            void setBeatSensitivity(float sensitivity) { beat_sensitivity_ = Math::clampf(sensitivity, 0.4f, 3.0f); }
            float beatSensitivity() const { return beat_sensitivity_; }

            // Push stereo PCM frames from a bus; runs a new FFT window whenever
            // `hop_size_` new samples have arrived (512 samples = ~10.6ms @ 48kHz).
            void pushFrames(const StereoFrame *frames, uint32_t count, uint32_t sample_rate);

            const SpectrumSnapshot &snapshot() const { return snapshot_; }

            // Godot AudioEffectSpectrumAnalyzerInstance::get_magnitude_for_frequency_range
            // `mode == 0`: average linear magnitude; `mode == 1`: maximum bin magnitude.
            float magnitudeForFrequencyRange(float hz_begin, float hz_end, int mode = 1) const;

            // Dominant frequency estimation (parabolic bin interpolation) for DSP unit tests.
            static float estimateDominantFrequencyHz(const std::vector<StereoFrame> &frames,
                                                     uint32_t sample_rate,
                                                     int channel = 0);

        private:
            void analyzeWindow();

            uint32_t sample_rate_ = kDefaultSampleRate;
            uint32_t write_pos_ = 0;
            uint32_t samples_since_fft_ = 0;
            uint32_t total_frames_pushed_ = 0;
            static constexpr uint32_t kHopSize = 512;

            std::array<StereoFrame, kSpectrumFftSize> ring_{};
            std::array<float, kSpectrumFftSize> hann_window_{};
            std::array<float, kSpectrumFftSize / 2 + 1> bin_magnitudes_{};
            std::array<float, kSpectrumFftSize / 2 + 1> prev_bin_magnitudes_{};

            // Adaptive onset / beat detector state
            std::array<float, 43> flux_history_{};
            uint32_t flux_index_ = 0;
            uint32_t flux_count_ = 0;
            double samples_since_last_beat_ = 1e9;
            uint64_t beat_sequence_ = 0;
            float beat_envelope_ = 0.0f;

            float floor_db_ = -62.0f;
            float smoothing_ = 0.62f;
            float beat_sensitivity_ = 1.38f;

            SpectrumSnapshot snapshot_{};
        };

    } // namespace Audio
} // namespace Genesis

#endif /* __GENESIS_AUDIO_ANALYSIS_HPP__ */
