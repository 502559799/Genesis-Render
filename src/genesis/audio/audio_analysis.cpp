/*
 * Genesis Render - Real-time stereo power FFT & onset beat detector
 */
#include "audio/audio_analysis.hpp"

#include <algorithm>
#include <cmath>
#include <complex>

namespace Genesis
{
    namespace Audio
    {
        namespace
        {
            void fftInPlace(std::array<std::complex<float>, kSpectrumFftSize> &a)
            {
                constexpr uint32_t N = kSpectrumFftSize;
                for (uint32_t i = 1, j = 0; i < N; ++i)
                {
                    uint32_t bit = N >> 1;
                    for (; j & bit; bit >>= 1) j ^= bit;
                    j ^= bit;
                    if (i < j) std::swap(a[i], a[j]);
                }

                for (uint32_t len = 2; len <= N; len <<= 1)
                {
                    const float ang = -2.0f * Math::PI / static_cast<float>(len);
                    const std::complex<float> wlen(std::cos(ang), std::sin(ang));
                    const uint32_t half = len >> 1;
                    for (uint32_t i = 0; i < N; i += len)
                    {
                        std::complex<float> w(1.0f, 0.0f);
                        for (uint32_t j = 0; j < half; ++j)
                        {
                            std::complex<float> u = a[i + j];
                            std::complex<float> v = a[i + j + half] * w;
                            a[i + j] = u + v;
                            a[i + j + half] = u - v;
                            w *= wlen;
                        }
                    }
                }
            }
        } // namespace

        SpectrumAnalyzerProcessor::SpectrumAnalyzerProcessor()
        {
            for (uint32_t n = 0; n < kSpectrumFftSize; ++n)
            {
                hann_window_[n] = 0.5f * (1.0f - std::cos(2.0f * Math::PI * static_cast<float>(n) /
                                                          static_cast<float>(kSpectrumFftSize - 1)));
            }
            reset(kDefaultSampleRate);
        }

        void SpectrumAnalyzerProcessor::reset(uint32_t sample_rate)
        {
            sample_rate_ = std::max<uint32_t>(8000, sample_rate);
            write_pos_ = 0;
            samples_since_fft_ = 0;
            total_frames_pushed_ = 0;
            ring_.fill({});
            bin_magnitudes_.fill(0.0f);
            prev_bin_magnitudes_.fill(0.0f);
            flux_history_.fill(0.0f);
            flux_index_ = 0;
            flux_count_ = 0;
            samples_since_last_beat_ = 1e9;
            beat_sequence_ = 0;
            beat_envelope_ = 0.0f;
            snapshot_ = SpectrumSnapshot{};
            snapshot_.sample_rate = sample_rate_;
        }

        void SpectrumAnalyzerProcessor::pushFrames(const StereoFrame *frames, uint32_t count, uint32_t sample_rate)
        {
            if (sample_rate > 0 && sample_rate != sample_rate_)
            {
                sample_rate_ = sample_rate;
                snapshot_.sample_rate = sample_rate_;
            }
            if (!frames || count == 0) return;

            for (uint32_t i = 0; i < count; ++i)
            {
                ring_[write_pos_] = {sanitizeSample(frames[i].left), sanitizeSample(frames[i].right)};
                write_pos_ = (write_pos_ + 1) & (kSpectrumFftSize - 1);
                ++samples_since_fft_;
                ++total_frames_pushed_;
                samples_since_last_beat_ += 1.0;

                if (samples_since_fft_ >= kHopSize)
                {
                    samples_since_fft_ = 0;
                    analyzeWindow();
                }
            }
        }

        void SpectrumAnalyzerProcessor::analyzeWindow()
        {
            // Pack L(n) + i*R(n) into a single complex FFT so both channels are
            // transformed independently with zero mid/side phase cancellation!
            std::array<std::complex<float>, kSpectrumFftSize> z{};
            double sum_sq = 0.0;
            float peak = 0.0f;

            for (uint32_t i = 0; i < kSpectrumFftSize; ++i)
            {
                const StereoFrame &f = ring_[(write_pos_ + i) & (kSpectrumFftSize - 1)];
                const float w = hann_window_[i];
                z[i] = std::complex<float>(f.left * w, f.right * w);
                sum_sq += 0.5 * (static_cast<double>(f.left) * f.left + static_cast<double>(f.right) * f.right);
                peak = std::max(peak, std::max(std::abs(f.left), std::abs(f.right)));
            }

            fftInPlace(z);

            // Coherent Hann amplitude normalisation: 2.0 / (N * 0.5) = 4.0 / N
            constexpr float kNorm = 4.0f / static_cast<float>(kSpectrumFftSize);
            constexpr uint32_t kHalf = kSpectrumFftSize / 2;

            // DC & Nyquist bins: Z[0] = X_L[0] + i*X_R[0]
            bin_magnitudes_[0] = std::sqrt(0.5f * std::norm(z[0])) * (0.5f * kNorm);
            bin_magnitudes_[kHalf] = std::sqrt(0.5f * std::norm(z[kHalf])) * (0.5f * kNorm);

            // For 1 <= k < N/2:
            //   0.5*(|X_L[k]|^2 + |X_R[k]|^2) == 0.25*(|Z[k]|^2 + |Z[N-k]|^2)
            for (uint32_t k = 1; k < kHalf; ++k)
            {
                const float power_lr = 0.25f * (std::norm(z[k]) + std::norm(z[kSpectrumFftSize - k]));
                bin_magnitudes_[k] = std::sqrt(std::max(0.0f, power_lr)) * kNorm;
            }

            // Compute 32 logarithmically spaced visual bands [20 Hz .. 18000 Hz]
            const float f_min = 20.0f;
            const float f_max = std::min(18000.0f, 0.48f * static_cast<float>(sample_rate_));
            const float log_ratio = std::log(f_max / f_min);
            const float bin_hz = static_cast<float>(sample_rate_) / static_cast<float>(kSpectrumFftSize);
            const float db_span = std::max(12.0f, -floor_db_);

            for (uint32_t b = 0; b < kSpectrumBandCount; ++b)
            {
                const float t0 = static_cast<float>(b) / static_cast<float>(kSpectrumBandCount);
                const float t1 = static_cast<float>(b + 1) / static_cast<float>(kSpectrumBandCount);
                const float hz0 = f_min * std::exp(log_ratio * t0);
                const float hz1 = f_min * std::exp(log_ratio * t1);

                const float mag = magnitudeForFrequencyRange(hz0, hz1, 1);
                snapshot_.linear_magnitudes[b] = mag;

                const float db = linearToDb(mag);
                const float norm_val = Math::clampf((db - floor_db_) / db_span, 0.0f, 1.0f);

                // Asymmetric attack/release for responsive visuals without jitter
                const float prev = snapshot_.bands[b];
                const float coeff = (norm_val > prev) ? (smoothing_ * 0.35f) : smoothing_;
                const float smoothed = prev * coeff + norm_val * (1.0f - coeff);
                snapshot_.bands[b] = smoothed;
                snapshot_.band_peaks[b] = std::max(smoothed, snapshot_.band_peaks[b] * 0.965f);
            }

            // Named acoustic energy bands (normalised [0..1] perceptual scale)
            auto normBand = [&](float h0, float h1, float boost) -> float
            {
                float m = magnitudeForFrequencyRange(h0, h1, 1) * boost;
                float db = linearToDb(m);
                return Math::clampf((db - floor_db_) / db_span, 0.0f, 1.0f);
            };

            AudioBandLevels &sum = snapshot_.summary;
            sum.rms = static_cast<float>(std::sqrt(sum_sq / static_cast<double>(kSpectrumFftSize)));
            sum.peak = peak;

            const float raw_sub = normBand(20.0f, 65.0f, 1.15f);
            const float raw_bass = normBand(65.0f, 250.0f, 1.20f);
            const float raw_low_mid = normBand(250.0f, 500.0f, 1.35f);
            const float raw_mid = normBand(500.0f, 2000.0f, 1.55f);
            const float raw_high_mid = normBand(2000.0f, 4500.0f, 1.80f);
            const float raw_treble = normBand(4500.0f, 16000.0f, 2.20f);

            // Fast response when signal drops to silence so muting immediately decays
            const float env_smooth = (sum.rms < 1e-4f) ? 0.35f : 0.45f;
            sum.sub_bass = sum.sub_bass * env_smooth + raw_sub * (1.0f - env_smooth);
            sum.bass = sum.bass * env_smooth + raw_bass * (1.0f - env_smooth);
            sum.low_mid = sum.low_mid * env_smooth + raw_low_mid * (1.0f - env_smooth);
            sum.mid = sum.mid * env_smooth + raw_mid * (1.0f - env_smooth);
            sum.high_mid = sum.high_mid * env_smooth + raw_high_mid * (1.0f - env_smooth);
            sum.treble = sum.treble * env_smooth + raw_treble * (1.0f - env_smooth);

            // Positive spectral flux (weighted towards percussive kick/snare bands 35..3500 Hz)
            float flux = 0.0f;
            const uint32_t kMaxFluxBin = std::min<uint32_t>(kHalf, static_cast<uint32_t>(4000.0f / bin_hz));
            for (uint32_t k = 1; k <= kMaxFluxBin; ++k)
            {
                const float diff = bin_magnitudes_[k] - prev_bin_magnitudes_[k];
                if (diff > 0.0f)
                {
                    const float hz = k * bin_hz;
                    const float weight = (hz < 220.0f) ? 2.2f : (hz < 1800.0f ? 1.2f : 0.7f);
                    flux += diff * weight;
                }
                prev_bin_magnitudes_[k] = bin_magnitudes_[k];
            }
            for (uint32_t k = kMaxFluxBin + 1; k <= kHalf; ++k)
            {
                prev_bin_magnitudes_[k] = bin_magnitudes_[k];
            }

            sum.spectral_flux = flux;

            // Compute running mean BEFORE inserting current flux so onset stands out cleanly
            float mean_flux = 0.0f;
            if (flux_count_ > 0)
            {
                for (uint32_t i = 0; i < flux_count_; ++i) mean_flux += flux_history_[i];
                mean_flux /= static_cast<float>(flux_count_);
            }

            flux_history_[flux_index_] = flux;
            flux_index_ = (flux_index_ + 1) % static_cast<uint32_t>(flux_history_.size());
            flux_count_ = std::min<uint32_t>(flux_count_ + 1, static_cast<uint32_t>(flux_history_.size()));

            const double min_beat_interval_samples = 0.14 * static_cast<double>(sample_rate_); // ~428 BPM max
            const float threshold = std::max(0.035f, mean_flux * beat_sensitivity_ + 0.018f);

            bool beat_now = false;
            if (total_frames_pushed_ >= kHopSize &&
                sum.rms > 0.012f &&
                flux > threshold &&
                samples_since_last_beat_ >= min_beat_interval_samples)
            {
                beat_now = true;
                samples_since_last_beat_ = 0.0;
                ++beat_sequence_;
                const float excess = Math::clampf((flux - threshold) / std::max(0.05f, threshold), 0.35f, 1.0f);
                beat_envelope_ = std::max(beat_envelope_, excess);
            }
            else
            {
                beat_envelope_ *= 0.84f;
                if (beat_envelope_ < 1e-3f) beat_envelope_ = 0.0f;
            }

            sum.beat_detected = beat_now;
            sum.beat_sequence = beat_sequence_;
            sum.beat_strength = beat_envelope_;
        }

        float SpectrumAnalyzerProcessor::magnitudeForFrequencyRange(float hz_begin, float hz_end, int mode) const
        {
            if (sample_rate_ == 0) return 0.0f;
            if (hz_end < hz_begin) std::swap(hz_begin, hz_end);

            const float bin_hz = static_cast<float>(sample_rate_) / static_cast<float>(kSpectrumFftSize);
            constexpr int kHalf = static_cast<int>(kSpectrumFftSize / 2);

            // Fractional interpolation when range is narrower than 1 bin (low frequencies)
            const float f0 = std::clamp(hz_begin / bin_hz, 0.0f, static_cast<float>(kHalf));
            const float f1 = std::clamp(hz_end / bin_hz, 0.0f, static_cast<float>(kHalf));
            const int b0 = static_cast<int>(std::floor(f0));
            const int b1 = static_cast<int>(std::ceil(f1));

            if (b1 <= b0 + 1)
            {
                const float center = 0.5f * (f0 + f1);
                const int i0 = std::clamp(static_cast<int>(std::floor(center)), 0, kHalf);
                const int i1 = std::min(i0 + 1, kHalf);
                const float frac = center - static_cast<float>(i0);
                return bin_magnitudes_[i0] * (1.0f - frac) + bin_magnitudes_[i1] * frac;
            }

            float accum = 0.0f;
            float max_v = 0.0f;
            int count = 0;
            for (int k = std::max(1, b0); k <= std::min(kHalf, b1); ++k)
            {
                const float v = bin_magnitudes_[static_cast<size_t>(k)];
                accum += v;
                max_v = std::max(max_v, v);
                ++count;
            }
            if (count == 0) return 0.0f;
            return (mode == 0) ? (accum / static_cast<float>(count)) : max_v;
        }

        float SpectrumAnalyzerProcessor::estimateDominantFrequencyHz(const std::vector<StereoFrame> &frames,
                                                                     uint32_t sample_rate,
                                                                     int channel)
        {
            if (frames.size() < kSpectrumFftSize || sample_rate == 0) return 0.0f;

            // Use the steady-state tail window of the buffer (avoids initial transient)
            const size_t start = (frames.size() > kSpectrumFftSize * 2) ? (frames.size() - kSpectrumFftSize) : 0;
            std::array<std::complex<float>, kSpectrumFftSize> z{};
            for (uint32_t i = 0; i < kSpectrumFftSize; ++i)
            {
                const float w = 0.5f * (1.0f - std::cos(2.0f * Math::PI * static_cast<float>(i) /
                                                        static_cast<float>(kSpectrumFftSize - 1)));
                const float s = (channel == 0) ? frames[start + i].left : frames[start + i].right;
                z[i] = std::complex<float>(s * w, 0.0f);
            }
            fftInPlace(z);

            constexpr uint32_t kHalf = kSpectrumFftSize / 2;
            uint32_t best_k = 1;
            float best_mag = 0.0f;
            for (uint32_t k = 1; k < kHalf; ++k)
            {
                const float m = std::abs(z[k]);
                if (m > best_mag)
                {
                    best_mag = m;
                    best_k = k;
                }
            }
            if (best_mag <= 1e-7f) return 0.0f;

            // Log-magnitude parabolic peak interpolation (exact for Hann main lobe, < 0.15 Hz error!)
            float delta = 0.0f;
            if (best_k > 1 && best_k + 1 < kHalf)
            {
                const float alpha = std::log(std::max(1e-12f, std::abs(z[best_k - 1])));
                const float beta = std::log(std::max(1e-12f, best_mag));
                const float gamma = std::log(std::max(1e-12f, std::abs(z[best_k + 1])));
                const float denom = alpha - 2.0f * beta + gamma;
                if (std::abs(denom) > 1e-8f)
                {
                    delta = std::clamp(0.5f * (alpha - gamma) / denom, -0.5f, 0.5f);
                }
            }
            return (static_cast<float>(best_k) + delta) *
                   (static_cast<float>(sample_rate) / static_cast<float>(kSpectrumFftSize));
        }

    } // namespace Audio
} // namespace Genesis
