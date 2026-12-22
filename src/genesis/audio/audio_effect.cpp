/*
 * Genesis Render - Calibrated real-time stereo DSP effect implementations
 */
#include "audio/audio_effect.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>

namespace Genesis
{
    namespace Audio
    {
        namespace
        {
            std::string canonicalEffectKey(const std::string &s)
            {
                std::string out;
                out.reserve(s.size());
                for (char c : s)
                {
                    if (std::isalnum(static_cast<unsigned char>(c)))
                        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
                }
                // Strip optional "audioeffect" prefix (Godot class naming compatibility)
                if (out.rfind("audioeffect", 0) == 0 && out.size() > 11)
                {
                    out = out.substr(11);
                }
                return out;
            }

            //------------------------------------------------------------------
            // Precision RBJ Audio EQ Cookbook stereo Biquad (Direct Form II T)
            //------------------------------------------------------------------
            struct StereoBiquad
            {
                double b0 = 1.0, b1 = 0.0, b2 = 0.0;
                double a1 = 0.0, a2 = 0.0;
                double z1_l = 0.0, z2_l = 0.0;
                double z1_r = 0.0, z2_r = 0.0;

                void resetState()
                {
                    z1_l = z2_l = z1_r = z2_r = 0.0;
                }

                void setNormalized(double nb0, double nb1, double nb2, double na0, double na1, double na2)
                {
                    const double inv_a0 = (std::abs(na0) > 1e-12) ? (1.0 / na0) : 1.0;
                    b0 = nb0 * inv_a0;
                    b1 = nb1 * inv_a0;
                    b2 = nb2 * inv_a0;
                    a1 = na1 * inv_a0;
                    a2 = na2 * inv_a0;
                }

                static double clampFreq(double hz, uint32_t sr)
                {
                    const double max_hz = std::max(40.0, 0.475 * static_cast<double>(sr));
                    return std::clamp(hz, 10.0, max_hz);
                }

                void configureLowPass(double hz, double q, uint32_t sr)
                {
                    const double w0 = 2.0 * 3.14159265358979323846 * clampFreq(hz, sr) / static_cast<double>(sr);
                    const double cw = std::cos(w0);
                    const double sw = std::sin(w0);
                    const double alpha = sw / (2.0 * std::clamp(q, 0.05, 24.0));
                    const double one_m_cw = 1.0 - cw;
                    setNormalized(0.5 * one_m_cw, one_m_cw, 0.5 * one_m_cw,
                                  1.0 + alpha, -2.0 * cw, 1.0 - alpha);
                }

                void configureHighPass(double hz, double q, uint32_t sr)
                {
                    const double w0 = 2.0 * 3.14159265358979323846 * clampFreq(hz, sr) / static_cast<double>(sr);
                    const double cw = std::sin(w0) >= -2.0 ? std::cos(w0) : 0.0;
                    const double sw = std::sin(w0);
                    const double alpha = sw / (2.0 * std::clamp(q, 0.05, 24.0));
                    const double one_p_cw = 1.0 + cw;
                    setNormalized(0.5 * one_p_cw, -one_p_cw, 0.5 * one_p_cw,
                                  1.0 + alpha, -2.0 * cw, 1.0 - alpha);
                }

                // Constant 0 dB peak gain BandPass: H(e^{jw0}) == 1.0 (0.0 dB)
                void configureBandPass(double hz, double q, uint32_t sr)
                {
                    const double w0 = 2.0 * 3.14159265358979323846 * clampFreq(hz, sr) / static_cast<double>(sr);
                    const double cw = std::cos(w0);
                    const double sw = std::sin(w0);
                    const double alpha = sw / (2.0 * std::clamp(q, 0.05, 24.0));
                    setNormalized(alpha, 0.0, -alpha,
                                  1.0 + alpha, -2.0 * cw, 1.0 - alpha);
                }

                void configureNotch(double hz, double q, uint32_t sr)
                {
                    const double w0 = 2.0 * 3.14159265358979323846 * clampFreq(hz, sr) / static_cast<double>(sr);
                    const double cw = std::cos(w0);
                    const double sw = std::sin(w0);
                    const double alpha = sw / (2.0 * std::clamp(q, 0.05, 24.0));
                    setNormalized(1.0, -2.0 * cw, 1.0,
                                  1.0 + alpha, -2.0 * cw, 1.0 - alpha);
                }

                // RBJ Peaking EQ: A = 10^(dBgain / 40) so centre gain == A^2 == 10^(dBgain / 20)
                void configurePeaking(double hz, double q, double db_gain, uint32_t sr)
                {
                    if (std::abs(db_gain) < 1e-4)
                    {
                        b0 = 1.0;
                        b1 = b2 = a1 = a2 = 0.0;
                        return;
                    }
                    const double A = std::pow(10.0, db_gain / 40.0);
                    const double w0 = 2.0 * 3.14159265358979323846 * clampFreq(hz, sr) / static_cast<double>(sr);
                    const double cw = std::cos(w0);
                    const double sw = std::sin(w0);
                    const double alpha = sw / (2.0 * std::clamp(q, 0.05, 24.0));
                    setNormalized(1.0 + alpha * A, -2.0 * cw, 1.0 - alpha * A,
                                  1.0 + alpha / A, -2.0 * cw, 1.0 - alpha / A);
                }

                void configureLowShelf(double hz, double db_gain, uint32_t sr)
                {
                    if (std::abs(db_gain) < 1e-4)
                    {
                        b0 = 1.0;
                        b1 = b2 = a1 = a2 = 0.0;
                        return;
                    }
                    const double A = std::pow(10.0, db_gain / 40.0);
                    const double w0 = 2.0 * 3.14159265358979323846 * clampFreq(hz, sr) / static_cast<double>(sr);
                    const double cw = std::cos(w0);
                    const double sw = std::sin(w0);
                    const double beta = std::sqrt(2.0 * A) * sw; // S = 1 shelf slope
                    setNormalized(A * ((A + 1.0) - (A - 1.0) * cw + beta),
                                  2.0 * A * ((A - 1.0) - (A + 1.0) * cw),
                                  A * ((A + 1.0) - (A - 1.0) * cw - beta),
                                  (A + 1.0) + (A - 1.0) * cw + beta,
                                  -2.0 * ((A - 1.0) + (A + 1.0) * cw),
                                  (A + 1.0) + (A - 1.0) * cw - beta);
                }

                void configureHighShelf(double hz, double db_gain, uint32_t sr)
                {
                    if (std::abs(db_gain) < 1e-4)
                    {
                        b0 = 1.0;
                        b1 = b2 = a1 = a2 = 0.0;
                        return;
                    }
                    const double A = std::pow(10.0, db_gain / 40.0);
                    const double w0 = 2.0 * 3.14159265358979323846 * clampFreq(hz, sr) / static_cast<double>(sr);
                    const double cw = std::cos(w0);
                    const double sw = std::sin(w0);
                    const double beta = std::sqrt(2.0 * A) * sw;
                    setNormalized(A * ((A + 1.0) + (A - 1.0) * cw + beta),
                                  -2.0 * A * ((A - 1.0) + (A + 1.0) * cw),
                                  A * ((A + 1.0) + (A - 1.0) * cw - beta),
                                  (A + 1.0) - (A - 1.0) * cw + beta,
                                  2.0 * ((A - 1.0) - (A + 1.0) * cw),
                                  (A + 1.0) - (A - 1.0) * cw - beta);
                }

                inline StereoFrame tick(StereoFrame in)
                {
                    const double xl = in.left;
                    const double yl = b0 * xl + z1_l;
                    z1_l = b1 * xl - a1 * yl + z2_l;
                    z2_l = b2 * xl - a2 * yl;

                    const double xr = in.right;
                    const double yr = b0 * xr + z1_r;
                    z1_r = b1 * xr - a1 * yr + z2_r;
                    z2_r = b2 * xr - a2 * yr;

                    // Flush denormals
                    if (std::abs(z1_l) < 1e-20) z1_l = 0.0;
                    if (std::abs(z2_l) < 1e-20) z2_l = 0.0;
                    if (std::abs(z1_r) < 1e-20) z1_r = 0.0;
                    if (std::abs(z2_r) < 1e-20) z2_r = 0.0;

                    return {sanitizeSample(static_cast<float>(yl)), sanitizeSample(static_cast<float>(yr))};
                }
            };

            //==================================================================
            // 1. Amplify
            //==================================================================
            class EffectAmplify final : public AudioEffect
            {
            public:
                AudioEffectType type() const override { return AudioEffectType::Amplify; }
                void prepare(uint32_t) override {}
                void reset() override {}

                void process(StereoFrame *frames, uint32_t count, uint32_t) override
                {
                    const float g = dbToLinear(gain_db_);
                    for (uint32_t i = 0; i < count; ++i)
                    {
                        frames[i].left *= g;
                        frames[i].right *= g;
                    }
                }

                const std::vector<EffectParamDesc> &paramDescriptors() const override
                {
                    static const std::vector<EffectParamDesc> kParams = {
                        {"gain_db", "Gain", "dB", -40.0f, 24.0f, 0.0f, false, false,
                         {"Boost or trim the level before the next effect. Zero leaves it unchanged.", "调节送入下一个效果的音量。0 dB 保持原大小。"}},
                    };
                    return kParams;
                }

                float getParam(const std::string &key) const override
                {
                    if (key == "gain_db" || key == "volume_db") return gain_db_;
                    return 0.0f;
                }

                bool setParam(const std::string &key, float v) override
                {
                    if (key == "gain_db" || key == "volume_db")
                    {
                        gain_db_ = Math::clampf(v, -60.0f, 36.0f);
                        return true;
                    }
                    return false;
                }

                AudioEffectPtr clone() const override { return std::make_unique<EffectAmplify>(*this); }

            private:
                float gain_db_ = 0.0f;
            };

            //==================================================================
            // 2-5. Second-order Resonant Filters (LPF / HPF / BPF / Notch)
            //==================================================================
            class EffectBiquadFilter final : public AudioEffect
            {
            public:
                explicit EffectBiquadFilter(AudioEffectType kind, float default_cutoff)
                    : kind_(kind), cutoff_hz_(default_cutoff)
                {
                }

                AudioEffectType type() const override { return kind_; }

                void prepare(uint32_t sr) override
                {
                    if (sr != sample_rate_)
                    {
                        sample_rate_ = std::max<uint32_t>(8000, sr);
                        dirty_ = true;
                    }
                    if (dirty_) updateCoeffs();
                }

                void reset() override { biquad_.resetState(); }

                void process(StereoFrame *frames, uint32_t count, uint32_t sr) override
                {
                    prepare(sr);
                    for (uint32_t i = 0; i < count; ++i)
                    {
                        frames[i] = biquad_.tick(frames[i]);
                    }
                }

                const std::vector<EffectParamDesc> &paramDescriptors() const override
                {
                    static const std::vector<EffectParamDesc> kParams = {
                        {"cutoff_hz", "Cutoff", "Hz", 20.0f, 20000.0f, 1200.0f, true, false,
                         {"Set the filter edge, or the center for Band-Pass and Notch. Higher values target higher notes.", "调节过滤的边界频率。带通和带阻使用中心频率，数值越大对应的音越高。"}},
                        {"resonance", "Resonance (Q)", "", 0.1f, 12.0f, 0.7071f, false, false,
                         {"Higher Q sharpens the filter near cutoff or narrows the affected band.", "提高 Q 会加强边界附近的共振，或让处理的频段更窄。"}},
                    };
                    return kParams;
                }

                float getParam(const std::string &key) const override
                {
                    if (key == "cutoff_hz" || key == "freq_hz") return cutoff_hz_;
                    if (key == "resonance" || key == "q") return resonance_;
                    return 0.0f;
                }

                bool setParam(const std::string &key, float v) override
                {
                    if (key == "cutoff_hz" || key == "freq_hz")
                    {
                        cutoff_hz_ = Math::clampf(v, 20.0f, 20000.0f);
                        dirty_ = true;
                        return true;
                    }
                    if (key == "resonance" || key == "q")
                    {
                        resonance_ = Math::clampf(v, 0.1f, 16.0f);
                        dirty_ = true;
                        return true;
                    }
                    return false;
                }

                AudioEffectPtr clone() const override { return std::make_unique<EffectBiquadFilter>(*this); }

            private:
                void updateCoeffs()
                {
                    switch (kind_)
                    {
                    case AudioEffectType::LowPassFilter:
                        biquad_.configureLowPass(cutoff_hz_, resonance_, sample_rate_);
                        break;
                    case AudioEffectType::HighPassFilter:
                        biquad_.configureHighPass(cutoff_hz_, resonance_, sample_rate_);
                        break;
                    case AudioEffectType::BandPassFilter:
                        biquad_.configureBandPass(cutoff_hz_, resonance_, sample_rate_);
                        break;
                    case AudioEffectType::NotchFilter:
                    default:
                        biquad_.configureNotch(cutoff_hz_, resonance_, sample_rate_);
                        break;
                    }
                    dirty_ = false;
                }

                AudioEffectType kind_;
                uint32_t sample_rate_ = kDefaultSampleRate;
                float cutoff_hz_ = 1200.0f;
                float resonance_ = 0.70710678f;
                bool dirty_ = true;
                StereoBiquad biquad_{};
            };

            //==================================================================
            // 6. 3-Band Parametric + Shelf EQ
            //==================================================================
            class EffectEQ3 final : public AudioEffect
            {
            public:
                AudioEffectType type() const override { return AudioEffectType::EQ; }

                void prepare(uint32_t sr) override
                {
                    if (sr != sample_rate_)
                    {
                        sample_rate_ = std::max<uint32_t>(8000, sr);
                        dirty_ = true;
                    }
                    if (dirty_)
                    {
                        low_.configureLowShelf(low_freq_, low_db_, sample_rate_);
                        mid_.configurePeaking(mid_freq_, mid_q_, mid_db_, sample_rate_);
                        high_.configureHighShelf(high_freq_, high_db_, sample_rate_);
                        dirty_ = false;
                    }
                }

                void reset() override
                {
                    low_.resetState();
                    mid_.resetState();
                    high_.resetState();
                }

                void process(StereoFrame *frames, uint32_t count, uint32_t sr) override
                {
                    prepare(sr);
                    for (uint32_t i = 0; i < count; ++i)
                    {
                        frames[i] = high_.tick(mid_.tick(low_.tick(frames[i])));
                    }
                }

                const std::vector<EffectParamDesc> &paramDescriptors() const override
                {
                    static const std::vector<EffectParamDesc> kParams = {
                        {"low_db", "Low Gain", "dB", -24.0f, 24.0f, 0.0f, false, false,
                         {"Raise bass for more weight or cut it to reduce rumble.", "提高低音让声音更厚，降低可减少低频杂音。"}},
                        {"mid_db", "Mid Gain", "dB", -24.0f, 24.0f, 0.0f, false, false,
                         {"Lift the middle band for more presence in speech.", "提高中音，让人声更突出。"}},
                        {"high_db", "High Gain", "dB", -24.0f, 24.0f, 0.0f, false, false,
                         {"Boost for brightness or cut to soften sharp highs.", "提高让声音更明亮，降低让高音更柔和。"}},
                        {"low_freq", "Low Shelf", "Hz", 40.0f, 500.0f, 120.0f, true, false,
                         {"Raise this edge to include more of the lower mids in the bass adjustment.", "调高后，低音调节会影响更多中低音。"}},
                        {"mid_freq", "Mid Freq", "Hz", 200.0f, 6000.0f, 1000.0f, true, false,
                         {"Move the middle band to the pitch range you want to boost or cut.", "选择中音调节的中心频率。"}},
                        {"mid_q", "Mid Q", "", 0.25f, 8.0f, 1.0f, false, false,
                         {"Higher values focus the mid adjustment on a narrower range.", "数值越高，中音调节影响的频段越窄。"}},
                        {"high_freq", "High Shelf", "Hz", 1500.0f, 16000.0f, 6500.0f, true, false,
                         {"Lower this edge to include more of the upper mids in the treble adjustment.", "调低后，高音调节会影响更多中高音。"}},
                    };
                    return kParams;
                }

                float getParam(const std::string &key) const override
                {
                    if (key == "low_db") return low_db_;
                    if (key == "mid_db") return mid_db_;
                    if (key == "high_db") return high_db_;
                    if (key == "low_freq") return low_freq_;
                    if (key == "mid_freq") return mid_freq_;
                    if (key == "mid_q") return mid_q_;
                    if (key == "high_freq") return high_freq_;
                    return 0.0f;
                }

                bool setParam(const std::string &key, float v) override
                {
                    if (key == "low_db") { low_db_ = Math::clampf(v, -24.0f, 24.0f); dirty_ = true; return true; }
                    if (key == "mid_db") { mid_db_ = Math::clampf(v, -24.0f, 24.0f); dirty_ = true; return true; }
                    if (key == "high_db") { high_db_ = Math::clampf(v, -24.0f, 24.0f); dirty_ = true; return true; }
                    if (key == "low_freq") { low_freq_ = Math::clampf(v, 30.0f, 800.0f); dirty_ = true; return true; }
                    if (key == "mid_freq") { mid_freq_ = Math::clampf(v, 120.0f, 10000.0f); dirty_ = true; return true; }
                    if (key == "mid_q") { mid_q_ = Math::clampf(v, 0.2f, 12.0f); dirty_ = true; return true; }
                    if (key == "high_freq") { high_freq_ = Math::clampf(v, 1000.0f, 18000.0f); dirty_ = true; return true; }
                    return false;
                }

                AudioEffectPtr clone() const override { return std::make_unique<EffectEQ3>(*this); }

            private:
                uint32_t sample_rate_ = kDefaultSampleRate;
                float low_db_ = 0.0f, mid_db_ = 0.0f, high_db_ = 0.0f;
                float low_freq_ = 120.0f, mid_freq_ = 1000.0f, mid_q_ = 1.0f, high_freq_ = 6500.0f;
                bool dirty_ = true;
                StereoBiquad low_{}, mid_{}, high_{};
            };

            //==================================================================
            // 7. Godot AudioEffectEQ6 (32 / 100 / 320 / 1000 / 3200 / 10000 Hz)
            //==================================================================
            class EffectEQ6 final : public AudioEffect
            {
            public:
                static constexpr std::array<float, 6> kCentres = {32.0f, 100.0f, 320.0f, 1000.0f, 3200.0f, 10000.0f};
                static constexpr std::array<const char *, 6> kKeys = {
                    "band_32_db", "band_100_db", "band_320_db", "band_1000_db", "band_3200_db", "band_10000_db"};

                AudioEffectType type() const override { return AudioEffectType::EQ6; }

                void prepare(uint32_t sr) override
                {
                    if (sr != sample_rate_)
                    {
                        sample_rate_ = std::max<uint32_t>(8000, sr);
                        dirty_ = true;
                    }
                    if (dirty_)
                    {
                        for (size_t i = 0; i < 6; ++i)
                        {
                            // Narrow Q (2.2) minimizes inter-band overlap so each band hits its exact dB target
                            filters_[i].configurePeaking(kCentres[i], 2.2, gains_db_[i], sample_rate_);
                        }
                        dirty_ = false;
                    }
                }

                void reset() override
                {
                    for (auto &f : filters_) f.resetState();
                }

                void process(StereoFrame *frames, uint32_t count, uint32_t sr) override
                {
                    prepare(sr);
                    for (uint32_t i = 0; i < count; ++i)
                    {
                        StereoFrame s = frames[i];
                        for (size_t b = 0; b < 6; ++b) s = filters_[b].tick(s);
                        frames[i] = s;
                    }
                }

                const std::vector<EffectParamDesc> &paramDescriptors() const override
                {
                    static const std::vector<EffectParamDesc> kParams = {
                        {"band_32_db", "32 Hz", "dB", -24.0f, 24.0f, 0.0f, false, false,
                         {"Adjust deep sub-bass such as distant explosions.", "控制极低音，例如远处爆炸的低沉感。"}},
                        {"band_100_db", "100 Hz", "dB", -24.0f, 24.0f, 0.0f, false, false,
                         {"Adjust bass weight in drums and impacts.", "控制低音，例如鼓声和打击声的厚度。"}},
                        {"band_320_db", "320 Hz", "dB", -24.0f, 24.0f, 0.0f, false, false,
                         {"Add warmth or cut to clear muddy low mids.", "提高让声音更温暖，降低可减少中低音的混杂感。"}},
                        {"band_1000_db", "1 kHz", "dB", -24.0f, 24.0f, 0.0f, false, false,
                         {"Adjust the middle of speech and instruments.", "控制人声和乐器的中音。"}},
                        {"band_3200_db", "3.2 kHz", "dB", -24.0f, 24.0f, 0.0f, false, false,
                         {"Bring out speech detail or soften harsh attacks.", "提高可突出对白细节，降低可减少尖声。"}},
                        {"band_10000_db", "10 kHz", "dB", -24.0f, 24.0f, 0.0f, false, false,
                         {"Adjust the brightness of high detail such as cymbals.", "控制高音细节的明亮程度。"}},
                    };
                    return kParams;
                }

                float getParam(const std::string &key) const override
                {
                    for (size_t i = 0; i < 6; ++i)
                        if (key == kKeys[i]) return gains_db_[i];
                    return 0.0f;
                }

                bool setParam(const std::string &key, float v) override
                {
                    for (size_t i = 0; i < 6; ++i)
                    {
                        if (key == kKeys[i])
                        {
                            gains_db_[i] = Math::clampf(v, -24.0f, 24.0f);
                            dirty_ = true;
                            return true;
                        }
                    }
                    return false;
                }

                AudioEffectPtr clone() const override { return std::make_unique<EffectEQ6>(*this); }

            private:
                uint32_t sample_rate_ = kDefaultSampleRate;
                std::array<float, 6> gains_db_{};
                std::array<StereoBiquad, 6> filters_{};
                bool dirty_ = true;
            };

            //==================================================================
            // 8. Compressor
            //==================================================================
            class EffectCompressor final : public AudioEffect
            {
            public:
                AudioEffectType type() const override { return AudioEffectType::Compressor; }

                void prepare(uint32_t sr) override
                {
                    sample_rate_ = std::max<uint32_t>(8000, sr);
                }

                void reset() override { env_ = 0.0f; }

                void process(StereoFrame *frames, uint32_t count, uint32_t sr) override
                {
                    prepare(sr);
                    const float sr_f = static_cast<float>(sample_rate_);
                    const float att = std::exp(-1.0f / std::max(1.0f, attack_ms_ * 0.001f * sr_f));
                    const float rel = std::exp(-1.0f / std::max(1.0f, release_ms_ * 0.001f * sr_f));
                    const float makeup = dbToLinear(gain_db_);
                    const float slope = 1.0f - 1.0f / std::max(1.0f, ratio_);

                    for (uint32_t i = 0; i < count; ++i)
                    {
                        const StereoFrame dry = frames[i];
                        const float peak = std::max(std::abs(dry.left), std::abs(dry.right));
                        const float c = (peak > env_) ? att : rel;
                        env_ = env_ * c + peak * (1.0f - c);

                        float gr_lin = 1.0f;
                        if (env_ > 1e-6f)
                        {
                            const float env_db = linearToDb(env_);
                            if (env_db > threshold_db_)
                            {
                                const float over_db = env_db - threshold_db_;
                                gr_lin = dbToLinear(-over_db * slope);
                            }
                        }

                        const StereoFrame wet = dry * (gr_lin * makeup);
                        frames[i].left = dry.left * (1.0f - mix_) + wet.left * mix_;
                        frames[i].right = dry.right * (1.0f - mix_) + wet.right * mix_;
                    }
                }

                const std::vector<EffectParamDesc> &paramDescriptors() const override
                {
                    static const std::vector<EffectParamDesc> kParams = {
                        {"threshold_db", "Threshold", "dB", -60.0f, 0.0f, -16.0f, false, false,
                         {"Lower this level to compress more of the sound.", "降低门限会让更多声音受到压缩。"}},
                        {"ratio", "Ratio", ":1", 1.0f, 20.0f, 4.0f, false, false,
                         {"At 4 to 1, each 4 dB above threshold becomes 1 dB.", "设为 4 时，超过门限的每 4 dB 会压到 1 dB。"}},
                        {"attack_ms", "Attack", "ms", 0.1f, 200.0f, 8.0f, true, false,
                         {"Shorter times catch sharp hits. Longer times let the first impact through.", "时间越短，越快压低突然出现的强音。调长可保留打击的起音。"}},
                        {"release_ms", "Release", "ms", 5.0f, 1500.0f, 120.0f, true, false,
                         {"Time for the gain to recover after a loud sound. Longer feels smoother.", "强音结束后音量恢复的时间。调长会更平滑。"}},
                        {"gain_db", "Makeup Gain", "dB", -12.0f, 24.0f, 0.0f, false, false,
                         {"Restore level lost to compression. Compare with bypass at similar loudness.", "补回压缩后损失的音量，方便在相近音量下比较效果。"}},
                        {"mix", "Mix", "", 0.0f, 1.0f, 1.0f, false, false,
                         {"Blend original and processed sound. Zero is original, one is fully processed.", "混合原声和处理后的声音。0 为原声，1 为完全处理。"}},
                    };
                    return kParams;
                }

                float getParam(const std::string &key) const override
                {
                    if (key == "threshold_db") return threshold_db_;
                    if (key == "ratio") return ratio_;
                    if (key == "attack_ms") return attack_ms_;
                    if (key == "release_ms") return release_ms_;
                    if (key == "gain_db") return gain_db_;
                    if (key == "mix") return mix_;
                    return 0.0f;
                }

                bool setParam(const std::string &key, float v) override
                {
                    if (key == "threshold_db") { threshold_db_ = Math::clampf(v, -60.0f, 0.0f); return true; }
                    if (key == "ratio") { ratio_ = Math::clampf(v, 1.0f, 32.0f); return true; }
                    if (key == "attack_ms") { attack_ms_ = Math::clampf(v, 0.05f, 500.0f); return true; }
                    if (key == "release_ms") { release_ms_ = Math::clampf(v, 1.0f, 2500.0f); return true; }
                    if (key == "gain_db") { gain_db_ = Math::clampf(v, -24.0f, 24.0f); return true; }
                    if (key == "mix") { mix_ = Math::clampf(v, 0.0f, 1.0f); return true; }
                    return false;
                }

                AudioEffectPtr clone() const override { return std::make_unique<EffectCompressor>(*this); }

            private:
                uint32_t sample_rate_ = kDefaultSampleRate;
                float threshold_db_ = -16.0f;
                float ratio_ = 4.0f;
                float attack_ms_ = 8.0f;
                float release_ms_ = 120.0f;
                float gain_db_ = 0.0f;
                float mix_ = 1.0f;
                float env_ = 0.0f;
            };

            //==================================================================
            // 9. Brickwall Limiter (Zero-attack instantaneous peak ceiling)
            //==================================================================
            class EffectLimiter final : public AudioEffect
            {
            public:
                AudioEffectType type() const override { return AudioEffectType::Limiter; }

                void prepare(uint32_t sr) override
                {
                    sample_rate_ = std::max<uint32_t>(8000, sr);
                }

                void reset() override { env_ = 0.0f; }

                void process(StereoFrame *frames, uint32_t count, uint32_t sr) override
                {
                    prepare(sr);
                    const float ceiling = dbToLinear(ceiling_db_);
                    const float thresh = dbToLinear(threshold_db_);
                    const float rel = std::exp(-1.0f / std::max(1.0f, release_ms_ * 0.001f * static_cast<float>(sample_rate_)));

                    for (uint32_t i = 0; i < count; ++i)
                    {
                        StereoFrame s = frames[i];
                        // Optional soft knee above threshold before brickwall ceiling
                        float peak = std::max(std::abs(s.left), std::abs(s.right));
                        if (peak > thresh && thresh > 1e-6f && ceiling > thresh)
                        {
                            const float compressed = thresh + (ceiling - thresh) * std::tanh((peak - thresh) / (ceiling - thresh));
                            const float sg = compressed / peak;
                            s = s * sg;
                            peak = compressed;
                        }

                        // Instantaneous zero-attack peak follower guarantees |out| <= ceiling on sample 0!
                        env_ = std::max(peak, env_ * rel);
                        const float g = (env_ > ceiling && env_ > 1e-9f) ? (ceiling / env_) : 1.0f;
                        frames[i] = s * g;
                    }
                }

                const std::vector<EffectParamDesc> &paramDescriptors() const override
                {
                    static const std::vector<EffectParamDesc> kParams = {
                        {"ceiling_db", "Ceiling", "dB", -24.0f, 0.0f, -0.3f, false, false,
                         {"Set the maximum output peak. A negative value leaves room below full scale.", "设置输出峰值上限。负值可以为最大电平留出余量。"}},
                        {"threshold_db", "Threshold", "dB", -30.0f, 0.0f, -6.0f, false, false,
                         {"Below the ceiling, this is where loud peaks start to soften.", "设在上限以下时，超过这个电平的强音开始平滑压低。"}},
                        {"release_ms", "Release", "ms", 5.0f, 1000.0f, 80.0f, true, false,
                         {"Longer times hold the level down longer after a peak.", "调长后，峰值过后音量恢复得更慢。"}},
                    };
                    return kParams;
                }

                float getParam(const std::string &key) const override
                {
                    if (key == "ceiling_db") return ceiling_db_;
                    if (key == "threshold_db") return threshold_db_;
                    if (key == "release_ms") return release_ms_;
                    return 0.0f;
                }

                bool setParam(const std::string &key, float v) override
                {
                    if (key == "ceiling_db") { ceiling_db_ = Math::clampf(v, -36.0f, 0.0f); return true; }
                    if (key == "threshold_db") { threshold_db_ = Math::clampf(v, -36.0f, 0.0f); return true; }
                    if (key == "release_ms") { release_ms_ = Math::clampf(v, 1.0f, 2000.0f); return true; }
                    return false;
                }

                AudioEffectPtr clone() const override { return std::make_unique<EffectLimiter>(*this); }

            private:
                uint32_t sample_rate_ = kDefaultSampleRate;
                float ceiling_db_ = -0.3f;
                float threshold_db_ = -6.0f;
                float release_ms_ = 80.0f;
                float env_ = 0.0f;
            };

            //==================================================================
            // 10. Stereo Freeverb Reverb (zero-latency dry path + predelay wet)
            //==================================================================
            class EffectReverb final : public AudioEffect
            {
            public:
                EffectReverb() { prepare(kDefaultSampleRate); }

                AudioEffectType type() const override { return AudioEffectType::Reverb; }

                void prepare(uint32_t sr) override
                {
                    sr = std::max<uint32_t>(8000, sr);
                    if (sr == sample_rate_ && initialized_) return;
                    sample_rate_ = sr;

                    static constexpr std::array<int, 8> kComb44 = {1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617};
                    static constexpr std::array<int, 4> kAllpass44 = {556, 441, 341, 225};
                    const double scale = static_cast<double>(sr) / 44100.0;
                    const int stereo_spread = std::max(1, static_cast<int>(std::round(23.0 * scale)));

                    for (size_t i = 0; i < 8; ++i)
                    {
                        const int len_l = std::max(16, static_cast<int>(std::round(kComb44[i] * scale)));
                        const int len_r = len_l + stereo_spread;
                        combs_l_[i].assign(static_cast<size_t>(len_l), 0.0f);
                        combs_r_[i].assign(static_cast<size_t>(len_r), 0.0f);
                        comb_pos_l_[i] = comb_pos_r_[i] = 0;
                        comb_store_l_[i] = comb_store_r_[i] = 0.0f;
                    }
                    for (size_t i = 0; i < 4; ++i)
                    {
                        const int len_l = std::max(8, static_cast<int>(std::round(kAllpass44[i] * scale)));
                        const int len_r = len_l + stereo_spread;
                        allpass_l_[i].assign(static_cast<size_t>(len_l), 0.0f);
                        allpass_r_[i].assign(static_cast<size_t>(len_r), 0.0f);
                        ap_pos_l_[i] = ap_pos_r_[i] = 0;
                    }

                    predelay_buf_.assign(static_cast<size_t>(sr / 2 + 8), 0.0f); // up to 500ms predelay
                    predelay_write_ = 0;
                    initialized_ = true;
                }

                void reset() override
                {
                    for (size_t i = 0; i < 8; ++i)
                    {
                        std::fill(combs_l_[i].begin(), combs_l_[i].end(), 0.0f);
                        std::fill(combs_r_[i].begin(), combs_r_[i].end(), 0.0f);
                        comb_store_l_[i] = comb_store_r_[i] = 0.0f;
                    }
                    for (size_t i = 0; i < 4; ++i)
                    {
                        std::fill(allpass_l_[i].begin(), allpass_l_[i].end(), 0.0f);
                        std::fill(allpass_r_[i].begin(), allpass_r_[i].end(), 0.0f);
                    }
                    std::fill(predelay_buf_.begin(), predelay_buf_.end(), 0.0f);
                    predelay_write_ = 0;
                }

                void process(StereoFrame *frames, uint32_t count, uint32_t sr) override
                {
                    prepare(sr);

                    const float feedback = 0.70f + room_size_ * 0.275f;
                    const float damp1 = damping_ * 0.45f;
                    const float damp2 = 1.0f - damp1;
                    const float wet1 = wet_ * (0.5f * spread_ + 0.5f);
                    const float wet2 = wet_ * (0.5f - 0.5f * spread_);
                    const size_t pd_cap = predelay_buf_.size();
                    const size_t pd_samples = std::clamp<size_t>(
                        static_cast<size_t>(std::llround(predelay_ms_ * 0.001 * sample_rate_)),
                        0, pd_cap - 1);

                    for (uint32_t i = 0; i < count; ++i)
                    {
                        const StereoFrame in = frames[i];
                        if (wet_ <= 1e-6f)
                        {
                            // Guaranteed zero-sample latency when wet == 0
                            frames[i] = in * dry_;
                            continue;
                        }

                        const float mono_in = (in.left + in.right) * 0.015f;
                        float rev_in = mono_in;
                        if (pd_samples > 0)
                        {
                            const size_t rpos = (predelay_write_ + pd_cap - pd_samples) % pd_cap;
                            rev_in = predelay_buf_[rpos];
                            predelay_buf_[predelay_write_] = mono_in;
                            predelay_write_ = (predelay_write_ + 1) % pd_cap;
                        }

                        float out_l = 0.0f;
                        float out_r = 0.0f;
                        for (size_t c = 0; c < 8; ++c)
                        {
                            // Left comb
                            auto &bl = combs_l_[c];
                            size_t &pl = comb_pos_l_[c];
                            const float yl = bl[pl];
                            comb_store_l_[c] = yl * damp2 + comb_store_l_[c] * damp1;
                            bl[pl] = rev_in + comb_store_l_[c] * feedback;
                            if (++pl >= bl.size()) pl = 0;
                            out_l += yl;

                            // Right comb
                            auto &br = combs_r_[c];
                            size_t &pr = comb_pos_r_[c];
                            const float yr = br[pr];
                            comb_store_r_[c] = yr * damp2 + comb_store_r_[c] * damp1;
                            br[pr] = rev_in + comb_store_r_[c] * feedback;
                            if (++pr >= br.size()) pr = 0;
                            out_r += yr;
                        }

                        for (size_t a = 0; a < 4; ++a)
                        {
                            auto &al = allpass_l_[a];
                            size_t &pl = ap_pos_l_[a];
                            const float bufl = al[pl];
                            const float xl = out_l;
                            out_l = -xl + bufl;
                            al[pl] = xl + bufl * 0.5f;
                            if (++pl >= al.size()) pl = 0;

                            auto &ar = allpass_r_[a];
                            size_t &pr = ap_pos_r_[a];
                            const float bufr = ar[pr];
                            const float xr = out_r;
                            out_r = -xr + bufr;
                            ar[pr] = xr + bufr * 0.5f;
                            if (++pr >= ar.size()) pr = 0;
                        }

                        // Direct dry path has strictly 0 samples of latency
                        frames[i].left = sanitizeSample(in.left * dry_ + out_l * wet1 + out_r * wet2);
                        frames[i].right = sanitizeSample(in.right * dry_ + out_r * wet1 + out_l * wet2);
                    }
                }

                const std::vector<EffectParamDesc> &paramDescriptors() const override
                {
                    static const std::vector<EffectParamDesc> kParams = {
                        {"room_size", "Room Size", "", 0.0f, 1.0f, 0.72f, false, false,
                         {"Increase for a longer tail and the impression of a larger room.", "调大让混响持续更久，听起来像更大的房间。"}},
                        {"damping", "Damping", "", 0.0f, 1.0f, 0.45f, false, false,
                         {"Higher values absorb more high frequencies for a darker tail.", "调高会吸收更多高音，让混响尾音更暗。"}},
                        {"spread", "Stereo Spread", "", 0.0f, 1.0f, 0.85f, false, false,
                         {"Increase to separate the left and right reflections.", "调大让左右两侧的反射声分得更开。"}},
                        {"predelay_ms", "Pre-delay", "ms", 0.0f, 250.0f, 15.0f, false, false,
                         {"Wait before feeding the reverb. Increase to keep the original attack clear.", "原声进入混响前的等待时间。调长让起音更清楚。"}},
                        {"dry", "Dry", "", 0.0f, 1.0f, 0.85f, false, false,
                         {"Level of the original sound. Set to zero on a reverb return to hear reflections only.", "原声音量。在独立混响总线上设为 0 可以只保留反射声。"}},
                        {"wet", "Wet", "", 0.0f, 1.0f, 0.32f, false, false,
                         {"Level of the room reflections. Increase to hear more space.", "反射声的音量。调大让空间感更强。"}},
                    };
                    return kParams;
                }

                float getParam(const std::string &key) const override
                {
                    if (key == "room_size") return room_size_;
                    if (key == "damping") return damping_;
                    if (key == "spread") return spread_;
                    if (key == "predelay_ms") return predelay_ms_;
                    if (key == "dry") return dry_;
                    if (key == "wet") return wet_;
                    return 0.0f;
                }

                bool setParam(const std::string &key, float v) override
                {
                    if (key == "room_size") { room_size_ = Math::clampf(v, 0.0f, 1.0f); return true; }
                    if (key == "damping") { damping_ = Math::clampf(v, 0.0f, 1.0f); return true; }
                    if (key == "spread") { spread_ = Math::clampf(v, 0.0f, 1.0f); return true; }
                    if (key == "predelay_ms") { predelay_ms_ = Math::clampf(v, 0.0f, 400.0f); return true; }
                    if (key == "dry") { dry_ = Math::clampf(v, 0.0f, 1.5f); return true; }
                    if (key == "wet") { wet_ = Math::clampf(v, 0.0f, 1.5f); return true; }
                    return false;
                }

                AudioEffectPtr clone() const override { return std::make_unique<EffectReverb>(*this); }

            private:
                uint32_t sample_rate_ = kDefaultSampleRate;
                bool initialized_ = false;
                float room_size_ = 0.72f;
                float damping_ = 0.45f;
                float spread_ = 0.85f;
                float predelay_ms_ = 15.0f;
                float dry_ = 0.85f;
                float wet_ = 0.32f;

                std::array<std::vector<float>, 8> combs_l_{}, combs_r_{};
                std::array<size_t, 8> comb_pos_l_{}, comb_pos_r_{};
                std::array<float, 8> comb_store_l_{}, comb_store_r_{};
                std::array<std::vector<float>, 4> allpass_l_{}, allpass_r_{};
                std::array<size_t, 4> ap_pos_l_{}, ap_pos_r_{};
                std::vector<float> predelay_buf_;
                size_t predelay_write_ = 0;
            };

            //==================================================================
            // 11. Stereo Delay (sample-rate aware millisecond authority)
            //==================================================================
            class EffectDelay final : public AudioEffect
            {
            public:
                EffectDelay() { prepare(kDefaultSampleRate); }

                AudioEffectType type() const override { return AudioEffectType::Delay; }

                void prepare(uint32_t sr) override
                {
                    sr = std::max<uint32_t>(8000, sr);
                    const size_t needed = static_cast<size_t>(sr) * 3 + 16; // up to 3.0s
                    if (sr != sample_rate_ || buffer_.size() != needed)
                    {
                        sample_rate_ = sr;
                        buffer_.assign(needed, StereoFrame{});
                        write_pos_ = 0;
                        fb_lp_.resetState();
                    }
                    fb_lp_.configureLowPass(lowpass_hz_, 0.7071, sample_rate_);
                }

                void reset() override
                {
                    std::fill(buffer_.begin(), buffer_.end(), StereoFrame{});
                    write_pos_ = 0;
                    fb_lp_.resetState();
                }

                void process(StereoFrame *frames, uint32_t count, uint32_t sr) override
                {
                    prepare(sr);
                    const size_t cap = buffer_.size();
                    const size_t delay_samples = std::clamp<size_t>(
                        static_cast<size_t>(std::llround(static_cast<double>(delay_ms_) * 0.001 *
                                                         static_cast<double>(sample_rate_))),
                        1, cap - 1);
                    const float fb = Math::clampf(dbToLinear(feedback_db_), 0.0f, 0.96f);
                    float pan_l = 1.0f, pan_r = 1.0f;
                    equalPowerPanGains(pan_, pan_l, pan_r);
                    // Normalise centre pan so pan==0 gives unity wet level per channel
                    pan_l *= 1.41421356f;
                    pan_r *= 1.41421356f;

                    for (uint32_t i = 0; i < count; ++i)
                    {
                        const StereoFrame in = frames[i];
                        const size_t read_pos = (write_pos_ + cap - delay_samples) % cap;
                        const StereoFrame delayed = buffer_[read_pos];

                        frames[i].left = sanitizeSample(in.left * dry_ + delayed.left * pan_l * wet_);
                        frames[i].right = sanitizeSample(in.right * dry_ + delayed.right * pan_r * wet_);

                        // Ping-pong cross-feed proportional to |pan_|
                        const float cross = std::abs(pan_) * 0.5f;
                        StereoFrame fb_in{
                            in.left + (delayed.left * (1.0f - cross) + delayed.right * cross) * fb,
                            in.right + (delayed.right * (1.0f - cross) + delayed.left * cross) * fb,
                        };
                        buffer_[write_pos_] = fb_lp_.tick(fb_in);
                        if (++write_pos_ >= cap) write_pos_ = 0;
                    }
                }

                const std::vector<EffectParamDesc> &paramDescriptors() const override
                {
                    static const std::vector<EffectParamDesc> kParams = {
                        {"delay_ms", "Delay Time", "ms", 1.0f, 2500.0f, 250.0f, false, false,
                         {"Time between repeats. Larger values spread the echoes apart.", "回声之间的时间。调大让每次回声相隔更远。"}},
                        {"feedback_db", "Feedback", "dB", -60.0f, -1.0f, -9.0f, false, false,
                         {"Closer to zero feeds more echo back for longer repeats.", "越接近 0，送回的声音越多，回声持续越久。"}},
                        {"lowpass_hz", "Feedback LPF", "Hz", 400.0f, 18000.0f, 9000.0f, true, false,
                         {"Lower to make each repeat lose more treble.", "调低让每次回声失去更多高音。"}},
                        {"pan", "Echo Pan", "", -1.0f, 1.0f, 0.0f, false, false,
                         {"Move the echo left with negative values or right with positive values.", "回声的位置。负值偏左，正值偏右。"}},
                        {"dry", "Dry", "", 0.0f, 1.0f, 1.0f, false, false,
                         {"Level of the original sound before echoes.", "回声出现前的原声音量。"}},
                        {"wet", "Wet", "", 0.0f, 1.0f, 0.35f, false, false,
                         {"Raise to make the repeats louder.", "调高让回声更响。"}},
                    };
                    return kParams;
                }

                float getParam(const std::string &key) const override
                {
                    if (key == "delay_ms") return delay_ms_;
                    if (key == "feedback_db") return feedback_db_;
                    if (key == "lowpass_hz") return lowpass_hz_;
                    if (key == "pan") return pan_;
                    if (key == "dry") return dry_;
                    if (key == "wet") return wet_;
                    return 0.0f;
                }

                bool setParam(const std::string &key, float v) override
                {
                    if (key == "delay_ms") { delay_ms_ = Math::clampf(v, 1.0f, 2800.0f); return true; }
                    if (key == "feedback_db") { feedback_db_ = Math::clampf(v, -80.0f, -0.5f); return true; }
                    if (key == "lowpass_hz")
                    {
                        lowpass_hz_ = Math::clampf(v, 200.0f, 20000.0f);
                        fb_lp_.configureLowPass(lowpass_hz_, 0.7071, sample_rate_);
                        return true;
                    }
                    if (key == "pan") { pan_ = Math::clampf(v, -1.0f, 1.0f); return true; }
                    if (key == "dry") { dry_ = Math::clampf(v, 0.0f, 1.5f); return true; }
                    if (key == "wet") { wet_ = Math::clampf(v, 0.0f, 1.5f); return true; }
                    return false;
                }

                AudioEffectPtr clone() const override { return std::make_unique<EffectDelay>(*this); }

            private:
                uint32_t sample_rate_ = kDefaultSampleRate;
                float delay_ms_ = 250.0f;
                float feedback_db_ = -9.0f;
                float lowpass_hz_ = 9000.0f;
                float pan_ = 0.0f;
                float dry_ = 1.0f;
                float wet_ = 0.35f;
                std::vector<StereoFrame> buffer_;
                size_t write_pos_ = 0;
                StereoBiquad fb_lp_{};
            };

            //==================================================================
            // 12. Stereo Quadrature Chorus
            //==================================================================
            class EffectChorus final : public AudioEffect
            {
            public:
                EffectChorus() { prepare(kDefaultSampleRate); }

                AudioEffectType type() const override { return AudioEffectType::Chorus; }

                void prepare(uint32_t sr) override
                {
                    sr = std::max<uint32_t>(8000, sr);
                    const size_t needed = static_cast<size_t>(sr / 5 + 32); // 200ms max
                    if (sr != sample_rate_ || buffer_.size() != needed)
                    {
                        sample_rate_ = sr;
                        buffer_.assign(needed, StereoFrame{});
                        write_pos_ = 0;
                    }
                }

                void reset() override
                {
                    std::fill(buffer_.begin(), buffer_.end(), StereoFrame{});
                    write_pos_ = 0;
                    lfo_phase_ = 0.0;
                }

                void process(StereoFrame *frames, uint32_t count, uint32_t sr) override
                {
                    prepare(sr);
                    const size_t cap = buffer_.size();
                    const double sr_d = static_cast<double>(sample_rate_);
                    const double phase_inc = static_cast<double>(rate_hz_) / sr_d;

                    auto sampleDelay = [&](double delay_samples, bool right_ch) -> float
                    {
                        delay_samples = std::clamp(delay_samples, 1.0, static_cast<double>(cap - 3));
                        double rpos = static_cast<double>(write_pos_) - delay_samples;
                        while (rpos < 0.0) rpos += static_cast<double>(cap);
                        const size_t i0 = static_cast<size_t>(rpos) % cap;
                        const size_t i1 = (i0 + 1) % cap;
                        const float frac = static_cast<float>(rpos - std::floor(rpos));
                        const float a = right_ch ? buffer_[i0].right : buffer_[i0].left;
                        const float b = right_ch ? buffer_[i1].right : buffer_[i1].left;
                        return a + (b - a) * frac;
                    };

                    for (uint32_t i = 0; i < count; ++i)
                    {
                        const StereoFrame in = frames[i];
                        buffer_[write_pos_] = in;

                        const double mod_l = std::sin(2.0 * 3.14159265358979323846 * lfo_phase_);
                        const double mod_r = std::cos(2.0 * 3.14159265358979323846 * lfo_phase_);
                        const double dl = (delay_ms_ + depth_ms_ * mod_l) * 0.001 * sr_d;
                        const double dr = (delay_ms_ + depth_ms_ * mod_r) * 0.001 * sr_d;

                        const float wl = sampleDelay(dl, false);
                        const float wr = sampleDelay(dr, true);

                        frames[i].left = in.left * dry_ + wl * wet_;
                        frames[i].right = in.right * dry_ + wr * wet_;

                        if (++write_pos_ >= cap) write_pos_ = 0;
                        lfo_phase_ += phase_inc;
                        if (lfo_phase_ >= 1.0) lfo_phase_ -= 1.0;
                    }
                }

                const std::vector<EffectParamDesc> &paramDescriptors() const override
                {
                    static const std::vector<EffectParamDesc> kParams = {
                        {"rate_hz", "LFO Rate", "Hz", 0.05f, 10.0f, 1.1f, false, false,
                         {"How fast the extra voices wobble. Higher values move faster.", "副本声音的变化速度。越高变化越快。"}},
                        {"depth_ms", "Depth", "ms", 0.1f, 15.0f, 3.5f, false, false,
                         {"Increase for a stronger pitch wobble in the added voices.", "调大让副本的音高变化更明显。"}},
                        {"delay_ms", "Base Delay", "ms", 2.0f, 40.0f, 14.0f, false, false,
                         {"Average time offset between the original and the added voices.", "原声与合唱副本之间的基础延时。"}},
                        {"dry", "Dry", "", 0.0f, 1.0f, 0.85f, false, false,
                         {"Level of the original voice in the chorus.", "合唱中原声的音量。"}},
                        {"wet", "Wet", "", 0.0f, 1.0f, 0.45f, false, false,
                         {"Increase to hear more of the moving voices.", "调高让合唱副本更明显。"}},
                    };
                    return kParams;
                }

                float getParam(const std::string &key) const override
                {
                    if (key == "rate_hz") return rate_hz_;
                    if (key == "depth_ms") return depth_ms_;
                    if (key == "delay_ms") return delay_ms_;
                    if (key == "dry") return dry_;
                    if (key == "wet") return wet_;
                    return 0.0f;
                }

                bool setParam(const std::string &key, float v) override
                {
                    if (key == "rate_hz") { rate_hz_ = Math::clampf(v, 0.05f, 16.0f); return true; }
                    if (key == "depth_ms") { depth_ms_ = Math::clampf(v, 0.0f, 25.0f); return true; }
                    if (key == "delay_ms") { delay_ms_ = Math::clampf(v, 1.0f, 50.0f); return true; }
                    if (key == "dry") { dry_ = Math::clampf(v, 0.0f, 1.5f); return true; }
                    if (key == "wet") { wet_ = Math::clampf(v, 0.0f, 1.5f); return true; }
                    return false;
                }

                AudioEffectPtr clone() const override { return std::make_unique<EffectChorus>(*this); }

            private:
                uint32_t sample_rate_ = kDefaultSampleRate;
                float rate_hz_ = 1.1f;
                float depth_ms_ = 3.5f;
                float delay_ms_ = 14.0f;
                float dry_ = 0.85f;
                float wet_ = 0.45f;
                double lfo_phase_ = 0.0;
                std::vector<StereoFrame> buffer_;
                size_t write_pos_ = 0;
            };

            //==================================================================
            // 13. Distortion (0=SoftClip, 1=Overdrive, 2=Bitcrush, 3=Wavefold)
            //==================================================================
            class EffectDistortion final : public AudioEffect
            {
            public:
                AudioEffectType type() const override { return AudioEffectType::Distortion; }
                void prepare(uint32_t) override {}
                void reset() override {}

                void process(StereoFrame *frames, uint32_t count, uint32_t) override
                {
                    const int mode = std::clamp(static_cast<int>(std::round(mode_)), 0, 3);
                    const float drive_gain = 1.0f + drive_ * 24.0f;
                    const float post = dbToLinear(post_gain_db_);
                    const float quant = std::pow(2.0f, std::max(2.0f, 12.0f - drive_ * 9.0f));

                    auto shape = [&](float x) -> float
                    {
                        switch (mode)
                        {
                        case 0: // Soft tanh saturation
                            return std::tanh(x * drive_gain) / std::tanh(std::max(1.0f, drive_gain * 0.55f));
                        case 1: // Asymmetric tube-like overdrive
                        {
                            float u = x * drive_gain;
                            return (u >= 0.0f) ? (1.0f - std::exp(-u)) : (-0.85f * (1.0f - std::exp(u)));
                        }
                        case 2: // Bitcrusher
                            return std::round(Math::clampf(x * (1.0f + drive_ * 2.0f), -1.0f, 1.0f) * quant) / quant;
                        case 3: // Wavefolder
                        default:
                            return std::sin(x * (1.0f + drive_ * 8.0f));
                        }
                    };

                    for (uint32_t i = 0; i < count; ++i)
                    {
                        const StereoFrame dry = frames[i];
                        const StereoFrame wet{shape(dry.left) * post, shape(dry.right) * post};
                        frames[i].left = dry.left * (1.0f - mix_) + wet.left * mix_;
                        frames[i].right = dry.right * (1.0f - mix_) + wet.right * mix_;
                    }
                }

                const std::vector<EffectParamDesc> &paramDescriptors() const override
                {
                    static const std::vector<EffectParamDesc> kParams = {
                        {"mode", "Mode (0=Clip,1=OD,2=Crush,3=Fold)", "", 0.0f, 3.0f, 0.0f, false, true,
                         {"0 clips peaks, 1 overdrives, 2 reduces bit depth and 3 folds the waveform.", "0 切掉峰值，1 过载，2 降低位数，3 折叠波形。"}},
                        {"drive", "Drive", "", 0.0f, 1.0f, 0.45f, false, false,
                         {"Increase for stronger distortion and more grit.", "调高让失真更强，声音更粗。"}},
                        {"post_gain_db", "Post Gain", "dB", -24.0f, 12.0f, -2.0f, false, false,
                         {"Trim the output after distortion to avoid a jump in loudness.", "调节失真后的输出，防止音量突然变大。"}},
                        {"mix", "Mix", "", 0.0f, 1.0f, 1.0f, false, false,
                         {"Zero keeps the original. One gives only the distorted signal.", "0 保留原声，1 只听失真后的声音。"}},
                    };
                    return kParams;
                }

                float getParam(const std::string &key) const override
                {
                    if (key == "mode") return mode_;
                    if (key == "drive") return drive_;
                    if (key == "post_gain_db") return post_gain_db_;
                    if (key == "mix") return mix_;
                    return 0.0f;
                }

                bool setParam(const std::string &key, float v) override
                {
                    if (key == "mode") { mode_ = Math::clampf(std::round(v), 0.0f, 3.0f); return true; }
                    if (key == "drive") { drive_ = Math::clampf(v, 0.0f, 1.0f); return true; }
                    if (key == "post_gain_db") { post_gain_db_ = Math::clampf(v, -36.0f, 24.0f); return true; }
                    if (key == "mix") { mix_ = Math::clampf(v, 0.0f, 1.0f); return true; }
                    return false;
                }

                AudioEffectPtr clone() const override { return std::make_unique<EffectDistortion>(*this); }

            private:
                float mode_ = 0.0f;
                float drive_ = 0.45f;
                float post_gain_db_ = -2.0f;
                float mix_ = 1.0f;
            };

            //==================================================================
            // 14. Dual-Hann Granular PitchShift (exact ratio = 2^(semitones/12))
            //==================================================================
            class EffectPitchShift final : public AudioEffect
            {
            public:
                static constexpr size_t kBufSize = 4096; // power of two
                static constexpr size_t kBufMask = kBufSize - 1;
                static constexpr double kGrainSize = 2048.0;

                EffectPitchShift() { reset(); }

                AudioEffectType type() const override { return AudioEffectType::PitchShift; }
                void prepare(uint32_t sr) override { sample_rate_ = std::max<uint32_t>(8000, sr); }

                void reset() override
                {
                    ring_.fill({});
                    write_pos_ = 0;
                    phase_ = 0.0;
                }

                void process(StereoFrame *frames, uint32_t count, uint32_t sr) override
                {
                    prepare(sr);
                    const double ratio = std::pow(2.0, static_cast<double>(semitones_) / 12.0) *
                                         std::clamp(static_cast<double>(pitch_scale_), 0.25, 4.0);
                    // Read position p(n) = n - d(n); for dp/dn == ratio we MUST have dd/dn == 1.0 - ratio!
                    const double phase_step = (1.0 - ratio) / kGrainSize;

                    auto readDelayed = [&](double delay) -> StereoFrame
                    {
                        double rpos = static_cast<double>(write_pos_) - delay;
                        while (rpos < 0.0) rpos += static_cast<double>(kBufSize);
                        const size_t i0 = static_cast<size_t>(rpos) & kBufMask;
                        const size_t i1 = (i0 + 1) & kBufMask;
                        const float frac = static_cast<float>(rpos - std::floor(rpos));
                        return {
                            ring_[i0].left + (ring_[i1].left - ring_[i0].left) * frac,
                            ring_[i0].right + (ring_[i1].right - ring_[i0].right) * frac,
                        };
                    };

                    for (uint32_t i = 0; i < count; ++i)
                    {
                        const StereoFrame in = frames[i];
                        ring_[write_pos_] = in;

                        const double p0 = phase_;
                        double p1 = phase_ + 0.5;
                        if (p1 >= 1.0) p1 -= 1.0;

                        // sin^2(pi*p0) + sin^2(pi*(p0+0.5)) == 1.0 everywhere, 0.0 at seam wrap
                        const float w0 = static_cast<float>(0.5 * (1.0 - std::cos(2.0 * 3.14159265358979323846 * p0)));
                        const float w1 = 1.0f - w0;

                        const StereoFrame g0 = readDelayed(p0 * kGrainSize + 4.0);
                        const StereoFrame g1 = readDelayed(p1 * kGrainSize + 4.0);
                        const StereoFrame wet = g0 * w0 + g1 * w1;

                        frames[i] = in * (1.0f - mix_) + wet * mix_;

                        write_pos_ = (write_pos_ + 1) & kBufMask;
                        phase_ += phase_step;
                        phase_ -= std::floor(phase_);
                    }
                }

                const std::vector<EffectParamDesc> &paramDescriptors() const override
                {
                    static const std::vector<EffectParamDesc> kParams = {
                        {"semitones", "Semitones", "st", -24.0f, 24.0f, 0.0f, false, false,
                         {"Shift by musical steps. Plus 12 raises pitch one octave.", "按半音改变音高。增加 12 个半音提高一个八度。"}},
                        {"pitch_scale", "Fine Scale", "x", 0.5f, 2.0f, 1.0f, false, false,
                         {"Multiply the shifted pitch. One leaves it unchanged.", "在半音变化的基础上再调整音高倍数。1 保持不变。"}},
                        {"mix", "Mix", "", 0.0f, 1.0f, 1.0f, false, false,
                         {"Zero keeps the original. One gives only the shifted voice.", "0 保留原声，1 只听变调后的声音。"}},
                    };
                    return kParams;
                }

                float getParam(const std::string &key) const override
                {
                    if (key == "semitones") return semitones_;
                    if (key == "pitch_scale") return pitch_scale_;
                    if (key == "mix") return mix_;
                    return 0.0f;
                }

                bool setParam(const std::string &key, float v) override
                {
                    if (key == "semitones") { semitones_ = Math::clampf(v, -24.0f, 24.0f); return true; }
                    if (key == "pitch_scale") { pitch_scale_ = Math::clampf(v, 0.25f, 4.0f); return true; }
                    if (key == "mix") { mix_ = Math::clampf(v, 0.0f, 1.0f); return true; }
                    return false;
                }

                AudioEffectPtr clone() const override { return std::make_unique<EffectPitchShift>(*this); }

            private:
                uint32_t sample_rate_ = kDefaultSampleRate;
                float semitones_ = 0.0f;
                float pitch_scale_ = 1.0f;
                float mix_ = 1.0f;
                std::array<StereoFrame, kBufSize> ring_{};
                size_t write_pos_ = 0;
                double phase_ = 0.0;
            };

            //==================================================================
            // 15. Stereo Panner
            //==================================================================
            class EffectPanner final : public AudioEffect
            {
            public:
                AudioEffectType type() const override { return AudioEffectType::Panner; }
                void prepare(uint32_t) override {}
                void reset() override {}

                void process(StereoFrame *frames, uint32_t count, uint32_t) override
                {
                    // Stereo balance + cross-pan law matching Godot AudioEffectPanner
                    const float p = Math::clampf(pan_, -1.0f, 1.0f);
                    const float l_from_l = Math::clampf(1.0f - p, 0.0f, 1.0f);
                    const float l_from_r = Math::clampf(-p, 0.0f, 1.0f);
                    const float r_from_r = Math::clampf(1.0f + p, 0.0f, 1.0f);
                    const float r_from_l = Math::clampf(p, 0.0f, 1.0f);

                    for (uint32_t i = 0; i < count; ++i)
                    {
                        const StereoFrame in = frames[i];
                        frames[i].left = in.left * l_from_l + in.right * l_from_r;
                        frames[i].right = in.right * r_from_r + in.left * r_from_l;
                    }
                }

                const std::vector<EffectParamDesc> &paramDescriptors() const override
                {
                    static const std::vector<EffectParamDesc> kParams = {
                        {"pan", "Pan", "", -1.0f, 1.0f, 0.0f, false, false,
                         {"Negative moves left, positive moves right and zero centers the sound.", "负值偏左，正值偏右，0 居中。"}},
                    };
                    return kParams;
                }

                float getParam(const std::string &key) const override
                {
                    return (key == "pan") ? pan_ : 0.0f;
                }

                bool setParam(const std::string &key, float v) override
                {
                    if (key == "pan") { pan_ = Math::clampf(v, -1.0f, 1.0f); return true; }
                    return false;
                }

                AudioEffectPtr clone() const override { return std::make_unique<EffectPanner>(*this); }

            private:
                float pan_ = 0.0f;
            };

            //==================================================================
            // 16. StereoEnhance (Mid/Side width + Haas micro-delay)
            //==================================================================
            class EffectStereoEnhance final : public AudioEffect
            {
            public:
                EffectStereoEnhance() { prepare(kDefaultSampleRate); }

                AudioEffectType type() const override { return AudioEffectType::StereoEnhance; }

                void prepare(uint32_t sr) override
                {
                    sr = std::max<uint32_t>(8000, sr);
                    const size_t needed = static_cast<size_t>(sr / 16 + 16); // ~62ms max Haas
                    if (sr != sample_rate_ || delay_r_.size() != needed)
                    {
                        sample_rate_ = sr;
                        delay_r_.assign(needed, 0.0f);
                        write_pos_ = 0;
                    }
                }

                void reset() override
                {
                    std::fill(delay_r_.begin(), delay_r_.end(), 0.0f);
                    write_pos_ = 0;
                }

                void process(StereoFrame *frames, uint32_t count, uint32_t sr) override
                {
                    prepare(sr);
                    const size_t cap = delay_r_.size();
                    const size_t haas = std::clamp<size_t>(
                        static_cast<size_t>(std::llround(time_pullout_ms_ * 0.001 * sample_rate_)),
                        0, cap - 1);

                    for (uint32_t i = 0; i < count; ++i)
                    {
                        float l = frames[i].left;
                        float r = frames[i].right;
                        if (haas > 0)
                        {
                            const size_t rpos = (write_pos_ + cap - haas) % cap;
                            const float delayed_r = delay_r_[rpos];
                            delay_r_[write_pos_] = r;
                            if (++write_pos_ >= cap) write_pos_ = 0;
                            r = r * (1.0f - surround_) + delayed_r * (surround_ > 0.0f ? 1.0f : 0.7f);
                        }

                        const float mid = 0.5f * (l + r);
                        const float side = 0.5f * (l - r) * pan_pullout_;
                        frames[i].left = mid + side;
                        frames[i].right = mid - side;
                    }
                }

                const std::vector<EffectParamDesc> &paramDescriptors() const override
                {
                    static const std::vector<EffectParamDesc> kParams = {
                        {"pan_pullout", "Width", "x", 0.0f, 3.0f, 1.25f, false, false,
                         {"Zero collapses to mono. Above one widens left and right differences.", "0 合成单声道，大于 1 放大左右差异。"}},
                        {"time_pullout_ms", "Haas Delay", "ms", 0.0f, 35.0f, 4.0f, false, false,
                         {"Delay the right side slightly to add a sense of width.", "给右声道增加短延时，形成更宽的听感。"}},
                        {"surround", "Surround", "", 0.0f, 1.0f, 0.2f, false, false,
                         {"With Haas delay on, raise this to favor the delayed right channel over the direct one.", "开启延时后，调高会减少右声道的原声，让延时声更突出。"}},
                    };
                    return kParams;
                }

                float getParam(const std::string &key) const override
                {
                    if (key == "pan_pullout") return pan_pullout_;
                    if (key == "time_pullout_ms") return time_pullout_ms_;
                    if (key == "surround") return surround_;
                    return 0.0f;
                }

                bool setParam(const std::string &key, float v) override
                {
                    if (key == "pan_pullout") { pan_pullout_ = Math::clampf(v, 0.0f, 4.0f); return true; }
                    if (key == "time_pullout_ms") { time_pullout_ms_ = Math::clampf(v, 0.0f, 50.0f); return true; }
                    if (key == "surround") { surround_ = Math::clampf(v, 0.0f, 1.0f); return true; }
                    return false;
                }

                AudioEffectPtr clone() const override { return std::make_unique<EffectStereoEnhance>(*this); }

            private:
                uint32_t sample_rate_ = kDefaultSampleRate;
                float pan_pullout_ = 1.25f;
                float time_pullout_ms_ = 4.0f;
                float surround_ = 0.2f;
                std::vector<float> delay_r_;
                size_t write_pos_ = 0;
            };

            //==================================================================
            // 17. SpectrumAnalyzer tap effect (non-destructive bus tap)
            //==================================================================
            class EffectSpectrumAnalyzer final : public AudioEffect
            {
            public:
                AudioEffectType type() const override { return AudioEffectType::SpectrumAnalyzer; }

                void prepare(uint32_t sr) override
                {
                    if (sr != sample_rate_)
                    {
                        sample_rate_ = std::max<uint32_t>(8000, sr);
                    }
                }

                void reset() override { analyzer_.reset(sample_rate_); }

                void process(StereoFrame *frames, uint32_t count, uint32_t sr) override
                {
                    prepare(sr);
                    analyzer_.pushFrames(frames, count, sample_rate_);
                }

                const SpectrumAnalyzerProcessor *spectrumAnalyzer() const override { return &analyzer_; }

                const std::vector<EffectParamDesc> &paramDescriptors() const override
                {
                    static const std::vector<EffectParamDesc> kParams = {
                        {"floor_db", "Floor", "dB", -90.0f, -30.0f, -62.0f, false, false,
                         {"Lower the analysis floor to include quieter frequencies.", "调低分析下限，让更轻的声音也能进入频谱。"}},
                        {"smoothing", "Smoothing", "", 0.0f, 0.95f, 0.62f, false, false,
                         {"Higher values make the spectrum steadier but slower to respond.", "调高让频谱更平稳，反应也更慢。"}},
                    };
                    return kParams;
                }

                float getParam(const std::string &key) const override
                {
                    if (key == "floor_db") return analyzer_.floorDb();
                    if (key == "smoothing") return analyzer_.smoothing();
                    return 0.0f;
                }

                bool setParam(const std::string &key, float v) override
                {
                    if (key == "floor_db") { analyzer_.setFloorDb(v); return true; }
                    if (key == "smoothing") { analyzer_.setSmoothing(v); return true; }
                    return false;
                }

                AudioEffectPtr clone() const override { return std::make_unique<EffectSpectrumAnalyzer>(*this); }

            private:
                uint32_t sample_rate_ = kDefaultSampleRate;
                SpectrumAnalyzerProcessor analyzer_{};
            };

        } // namespace

        //======================================================================
        // Registry & Factory
        //======================================================================
        const char *audioEffectTypeName(AudioEffectType type)
        {
            switch (type)
            {
            case AudioEffectType::Amplify: return "Amplify";
            case AudioEffectType::LowPassFilter: return "LowPassFilter";
            case AudioEffectType::HighPassFilter: return "HighPassFilter";
            case AudioEffectType::BandPassFilter: return "BandPassFilter";
            case AudioEffectType::NotchFilter: return "NotchFilter";
            case AudioEffectType::EQ: return "EQ";
            case AudioEffectType::EQ6: return "EQ6";
            case AudioEffectType::Compressor: return "Compressor";
            case AudioEffectType::Limiter: return "Limiter";
            case AudioEffectType::Reverb: return "Reverb";
            case AudioEffectType::Delay: return "Delay";
            case AudioEffectType::Chorus: return "Chorus";
            case AudioEffectType::Distortion: return "Distortion";
            case AudioEffectType::PitchShift: return "PitchShift";
            case AudioEffectType::Panner: return "Panner";
            case AudioEffectType::StereoEnhance: return "StereoEnhance";
            case AudioEffectType::SpectrumAnalyzer: return "SpectrumAnalyzer";
            case AudioEffectType::Count: break;
            }
            return "Amplify";
        }

        const char *audioEffectDisplayName(AudioEffectType type)
        {
            switch (type)
            {
            case AudioEffectType::Amplify: return "Amplify (Gain)";
            case AudioEffectType::LowPassFilter: return "Low-Pass Filter";
            case AudioEffectType::HighPassFilter: return "High-Pass Filter";
            case AudioEffectType::BandPassFilter: return "Band-Pass Filter";
            case AudioEffectType::NotchFilter: return "Notch Filter";
            case AudioEffectType::EQ: return "EQ (3-Band)";
            case AudioEffectType::EQ6: return "EQ6 (6-Band)";
            case AudioEffectType::Compressor: return "Compressor";
            case AudioEffectType::Limiter: return "Brickwall Limiter";
            case AudioEffectType::Reverb: return "Freeverb Reverb";
            case AudioEffectType::Delay: return "Stereo Delay";
            case AudioEffectType::Chorus: return "Stereo Chorus";
            case AudioEffectType::Distortion: return "Multi-Mode Distortion";
            case AudioEffectType::PitchShift: return "Pitch Shift";
            case AudioEffectType::Panner: return "Stereo Panner";
            case AudioEffectType::StereoEnhance: return "Stereo Enhance";
            case AudioEffectType::SpectrumAnalyzer: return "Spectrum Analyzer";
            case AudioEffectType::Count: break;
            }
            return "Amplify";
        }

        AudioHelpText audioEffectHelp(AudioEffectType type)
        {
            switch (type)
            {
            case AudioEffectType::Amplify:
                return {"Raise or lower the signal at this point in the chain, for example before a compressor.",
                        "在效果链的这个位置改变音量，例如先把人声放大再送进压缩器。"};
            case AudioEffectType::LowPassFilter:
                return {"Keep bass and soften highs. Lower the cutoff for a muffled underwater sound.",
                        "保留低音，减少高音。降低截止频率可以模拟水下听感。"};
            case AudioEffectType::HighPassFilter:
                return {"Keep highs and cut low rumble. Useful for cleaning up dialogue.",
                        "保留高音，减少低音。可去掉对白中的低频杂音。"};
            case AudioEffectType::BandPassFilter:
                return {"Keep a band around a center frequency for a radio or telephone voice.",
                        "只保留中心频率附近的声音，模拟电话或收音机。"};
            case AudioEffectType::NotchFilter:
                return {"Cut a narrow band to remove a steady whine without losing the rest of a voice.",
                        "减少指定频率附近的声音，可去掉持续的尖声。"};
            case AudioEffectType::EQ:
                return {"Balance bass, midrange and treble. Try lifting the mids to bring out speech.",
                        "分别调节低、中、高音。提高中音可让对白更清楚。"};
            case AudioEffectType::EQ6:
                return {"Adjust six frequency bands independently for finer control of tone.",
                        "分别调节六个频段，更细地改变音色。"};
            case AudioEffectType::Compressor:
                return {"Tame loud passages so quiet words and loud shouts sit closer together.",
                        "压低过响的部分，让轻声说话和大声叫喊的音量更接近。"};
            case AudioEffectType::Limiter:
                return {"Cap sudden peaks. Use near the end of Master to keep loud hits in check.",
                        "限制突然出现的高电平。可放在 Master 末端控制爆炸声的峰值。"};
            case AudioEffectType::Reverb:
                return {"Add reflections that linger after a sound. Try it on footsteps in a hall.",
                        "增加声音结束后的空间反射，模拟大厅里的脚步声。"};
            case AudioEffectType::Delay:
                return {"Repeat a sound as distinct echoes. Try it on a call across a canyon.",
                        "让声音隔一段时间重复，模拟山谷中的回声。"};
            case AudioEffectType::Chorus:
                return {"Blend in slightly shifting copies for a fuller, gently moving sound.",
                        "加入轻微变化的副本，让声音更丰富，带有合唱感。"};
            case AudioEffectType::Distortion:
                return {"Drive the signal for grit, from soft overdrive to digital crunch.",
                        "改变波形，给声音增加从轻微失真到电子破音的效果。"};
            case AudioEffectType::PitchShift:
                return {"Change pitch without changing playback speed. Try a lower monster voice.",
                        "保持播放速度，改变音高。例如降低人声来制作怪物声音。"};
            case AudioEffectType::Panner:
                return {"Place a sound to the left or right in the stereo mix.",
                        "调节声音在左右耳之间的位置。"};
            case AudioEffectType::StereoEnhance:
                return {"Widen a stereo image using channel differences and a short delay.",
                        "利用左右声道的差异和短延时，让声音听起来更宽。"};
            case AudioEffectType::SpectrumAnalyzer:
                return {"Measure the frequency balance without changing the sound. Bus meters have their own analysis.",
                        "分析各频段的强弱，声音保持原样。总线的频谱显示另有独立分析。"};
            case AudioEffectType::Count: break;
            }
            return {};
        }

        bool parseAudioEffectType(const std::string &name, AudioEffectType &out_type)
        {
            const std::string key = canonicalEffectKey(name);
            if (key == "amplify" || key == "gain") { out_type = AudioEffectType::Amplify; return true; }
            if (key == "lowpassfilter" || key == "lowpass" || key == "lpf") { out_type = AudioEffectType::LowPassFilter; return true; }
            if (key == "highpassfilter" || key == "highpass" || key == "hpf") { out_type = AudioEffectType::HighPassFilter; return true; }
            if (key == "bandpassfilter" || key == "bandpass" || key == "bpf") { out_type = AudioEffectType::BandPassFilter; return true; }
            if (key == "notchfilter" || key == "notch") { out_type = AudioEffectType::NotchFilter; return true; }
            if (key == "eq" || key == "eq3") { out_type = AudioEffectType::EQ; return true; }
            if (key == "eq6" || key == "eq10" || key == "eq21") { out_type = AudioEffectType::EQ6; return true; }
            if (key == "compressor") { out_type = AudioEffectType::Compressor; return true; }
            if (key == "limiter" || key == "hardlimiter") { out_type = AudioEffectType::Limiter; return true; }
            if (key == "reverb") { out_type = AudioEffectType::Reverb; return true; }
            if (key == "delay") { out_type = AudioEffectType::Delay; return true; }
            if (key == "chorus") { out_type = AudioEffectType::Chorus; return true; }
            if (key == "distortion") { out_type = AudioEffectType::Distortion; return true; }
            if (key == "pitchshift") { out_type = AudioEffectType::PitchShift; return true; }
            if (key == "panner") { out_type = AudioEffectType::Panner; return true; }
            if (key == "stereoenhance") { out_type = AudioEffectType::StereoEnhance; return true; }
            if (key == "spectrumanalyzer" || key == "spectrum") { out_type = AudioEffectType::SpectrumAnalyzer; return true; }
            return false;
        }

        AudioEffectPtr createAudioEffect(AudioEffectType type)
        {
            switch (type)
            {
            case AudioEffectType::Amplify: return std::make_unique<EffectAmplify>();
            case AudioEffectType::LowPassFilter: return std::make_unique<EffectBiquadFilter>(type, 2200.0f);
            case AudioEffectType::HighPassFilter: return std::make_unique<EffectBiquadFilter>(type, 240.0f);
            case AudioEffectType::BandPassFilter: return std::make_unique<EffectBiquadFilter>(type, 1000.0f);
            case AudioEffectType::NotchFilter: return std::make_unique<EffectBiquadFilter>(type, 1000.0f);
            case AudioEffectType::EQ: return std::make_unique<EffectEQ3>();
            case AudioEffectType::EQ6: return std::make_unique<EffectEQ6>();
            case AudioEffectType::Compressor: return std::make_unique<EffectCompressor>();
            case AudioEffectType::Limiter: return std::make_unique<EffectLimiter>();
            case AudioEffectType::Reverb: return std::make_unique<EffectReverb>();
            case AudioEffectType::Delay: return std::make_unique<EffectDelay>();
            case AudioEffectType::Chorus: return std::make_unique<EffectChorus>();
            case AudioEffectType::Distortion: return std::make_unique<EffectDistortion>();
            case AudioEffectType::PitchShift: return std::make_unique<EffectPitchShift>();
            case AudioEffectType::Panner: return std::make_unique<EffectPanner>();
            case AudioEffectType::StereoEnhance: return std::make_unique<EffectStereoEnhance>();
            case AudioEffectType::SpectrumAnalyzer: return std::make_unique<EffectSpectrumAnalyzer>();
            case AudioEffectType::Count: break;
            }
            return std::make_unique<EffectAmplify>();
        }

        AudioEffectPtr createAudioEffectByName(const std::string &type_name)
        {
            AudioEffectType t = AudioEffectType::Amplify;
            if (!parseAudioEffectType(type_name, t)) return nullptr;
            return createAudioEffect(t);
        }

    } // namespace Audio
} // namespace Genesis
