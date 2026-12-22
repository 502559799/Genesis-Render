/*
 * Genesis Render - AudioEffect DSP chain (Godot master AudioEffect suite)
 *
 * Implements 17 calibrated stereo real-time DSP effects with reflective
 * parameter descriptors for UI inspector binding, JSON bus-layout persistence,
 * and scripting automation.
 */
#ifndef __GENESIS_AUDIO_EFFECT_HPP__
#define __GENESIS_AUDIO_EFFECT_HPP__

#include "audio/audio_analysis.hpp"
#include "audio/audio_types.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Genesis
{
    namespace Audio
    {
        enum class AudioEffectType : uint32_t
        {
            Amplify = 0,
            LowPassFilter,
            HighPassFilter,
            BandPassFilter,
            NotchFilter,
            EQ,
            EQ6,
            Compressor,
            Limiter,
            Reverb,
            Delay,
            Chorus,
            Distortion,
            PitchShift,
            Panner,
            StereoEnhance,
            SpectrumAnalyzer,
            Count
        };

        const char *audioEffectTypeName(AudioEffectType type);
        const char *audioEffectDisplayName(AudioEffectType type);
        bool parseAudioEffectType(const std::string &name, AudioEffectType &out_type);

        // Static strings shared by editor, demo and tools. Never serialized into a mix.
        struct AudioHelpText
        {
            const char *en;
            const char *zh;
        };
        AudioHelpText audioEffectHelp(AudioEffectType type);

        struct EffectParamDesc
        {
            std::string key;
            std::string label;
            std::string unit;
            float min_value = 0.0f;
            float max_value = 1.0f;
            float default_value = 0.0f;
            bool logarithmic = false;
            bool integer_step = false;
            AudioHelpText help{};
        };

        class AudioEffect
        {
        public:
            virtual ~AudioEffect() = default;

            virtual AudioEffectType type() const = 0;
            const char *typeName() const { return audioEffectTypeName(type()); }
            const char *displayName() const { return audioEffectDisplayName(type()); }

            bool enabled() const { return enabled_; }
            void setEnabled(bool e) { enabled_ = e; }

            virtual void prepare(uint32_t sample_rate) = 0;
            virtual void reset() = 0;
            virtual void process(StereoFrame *frames, uint32_t frame_count, uint32_t sample_rate) = 0;

            virtual const std::vector<EffectParamDesc> &paramDescriptors() const = 0;
            virtual float getParam(const std::string &key) const = 0;
            virtual bool setParam(const std::string &key, float value) = 0;

            virtual std::unique_ptr<AudioEffect> clone() const = 0;

            // Non-null only when type() == AudioEffectType::SpectrumAnalyzer
            virtual const SpectrumAnalyzerProcessor *spectrumAnalyzer() const { return nullptr; }

        protected:
            bool enabled_ = true;
        };

        using AudioEffectPtr = std::unique_ptr<AudioEffect>;

        // Factory creating any of the 17 built-in DSP effects (Amplify..SpectrumAnalyzer)
        AudioEffectPtr createAudioEffect(AudioEffectType type);
        AudioEffectPtr createAudioEffectByName(const std::string &type_name);

    } // namespace Audio
} // namespace Genesis

#endif /* __GENESIS_AUDIO_EFFECT_HPP__ */
