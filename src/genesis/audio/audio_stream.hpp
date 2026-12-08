/*
 * Genesis Render - AudioStream & AudioStreamPlayback
 *
 * Mirrors Godot 4's separation between immutable stream resources
 * (AudioStreamWAV, AudioStreamMP3, AudioStreamGenerator) and per-voice
 * stateful cursors (AudioStreamPlayback), allowing multiple simultaneous
 * 1D / 2D / 3D players to share a single decoded stream with zero contention.
 */
#ifndef __GENESIS_AUDIO_STREAM_HPP__
#define __GENESIS_AUDIO_STREAM_HPP__

#include "audio/audio_types.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace Genesis
{
    namespace Audio
    {
        class AudioStream;
        using AudioStreamPtr = std::shared_ptr<AudioStream>;

        //======================================================================
        // AudioStreamPlayback: per-voice playback instance
        //======================================================================
        class AudioStreamPlayback
        {
        public:
            virtual ~AudioStreamPlayback() = default;

            virtual void start(double from_seconds = 0.0) = 0;
            virtual void stop() = 0;
            virtual void seek(double seconds) = 0;
            virtual double playbackPosition() const = 0;
            virtual bool isPlaying() const = 0;

            virtual void setLoop(bool loop) = 0;
            virtual bool loop() const = 0;
            virtual uint64_t loopCount() const = 0;

            // Renders up to `frame_count` resampled stereo frames at `dst_sample_rate`
            // using `pitch_scale` (> 0). Returns the exact number of frames written
            // into `out_frames` (remaining frames on non-looping EOF are NOT padded here;
            // caller handles completion cleanly).
            virtual uint32_t mix(StereoFrame *out_frames,
                                 uint32_t frame_count,
                                 uint32_t dst_sample_rate,
                                 float pitch_scale = 1.0f) = 0;
        };

        using AudioStreamPlaybackPtr = std::unique_ptr<AudioStreamPlayback>;

        //======================================================================
        // AudioStream: base stream asset
        //======================================================================
        class AudioStream : public std::enable_shared_from_this<AudioStream>
        {
        public:
            virtual ~AudioStream() = default;

            virtual AudioStreamPlaybackPtr instantiatePlayback() const = 0;

            virtual uint32_t sampleRate() const = 0;
            virtual uint32_t channels() const = 0;
            virtual uint64_t frameCount() const = 0;
            virtual double lengthSeconds() const = 0;
            virtual const char *formatName() const = 0;
            virtual bool isProcedural() const { return false; }

            const std::string &sourcePath() const { return source_path_; }
            void setSourcePath(std::string path) { source_path_ = std::move(path); }

            bool defaultLoop() const { return default_loop_; }
            void setDefaultLoop(bool loop) { default_loop_ = loop; }

        protected:
            std::string source_path_;
            bool default_loop_ = false;
        };

        //======================================================================
        // Sampled buffer base shared by WAV and MP3 decoded streams
        //======================================================================
        class AudioStreamSampleBuffer : public AudioStream
        {
        public:
            AudioStreamPlaybackPtr instantiatePlayback() const override;

            uint32_t sampleRate() const override { return sample_rate_; }
            uint32_t channels() const override { return channels_; }
            uint64_t frameCount() const override { return static_cast<uint64_t>(frames_.size()); }
            double lengthSeconds() const override
            {
                return sample_rate_ > 0 ? static_cast<double>(frames_.size()) / static_cast<double>(sample_rate_) : 0.0;
            }

            const std::vector<StereoFrame> &frames() const { return frames_; }

        protected:
            std::vector<StereoFrame> frames_;
            uint32_t sample_rate_ = kDefaultSampleRate;
            uint32_t channels_ = 2;
        };

        //======================================================================
        // AudioStreamWAV: PCM 8/16/24/32-bit int & 32/64-bit IEEE float RIFF/WAVE
        //======================================================================
        class AudioStreamWAV final : public AudioStreamSampleBuffer
        {
        public:
            const char *formatName() const override { return "WAV"; }

            static std::shared_ptr<AudioStreamWAV> loadFromFile(const std::string &path,
                                                                std::string *error = nullptr);
            static std::shared_ptr<AudioStreamWAV> loadFromMemory(const uint8_t *data,
                                                                  size_t size,
                                                                  std::string *error = nullptr);
            static std::shared_ptr<AudioStreamWAV> fromFrames(std::vector<StereoFrame> frames,
                                                              uint32_t sample_rate = kDefaultSampleRate,
                                                              uint32_t channels = 2,
                                                              bool loop = false);
            static std::shared_ptr<AudioStreamWAV> fromMonoSamples(const std::vector<float> &samples,
                                                                   uint32_t sample_rate = kDefaultSampleRate,
                                                                   bool loop = false);
        };

        //======================================================================
        // AudioStreamMP3: CBR/VBR MP3 via minimp3_ex (gapless LAME/Xing aware)
        //======================================================================
        class AudioStreamMP3 final : public AudioStreamSampleBuffer
        {
        public:
            const char *formatName() const override { return "MP3"; }

            static std::shared_ptr<AudioStreamMP3> loadFromFile(const std::string &path,
                                                                std::string *error = nullptr);
            static std::shared_ptr<AudioStreamMP3> loadFromMemory(const uint8_t *data,
                                                                  size_t size,
                                                                  std::string *error = nullptr);
        };

        //======================================================================
        // AudioStreamGenerator: procedural waveform or custom DSP callback
        //======================================================================
        class AudioStreamGenerator final : public AudioStream
        {
        public:
            using CustomCallback = std::function<StereoFrame(double time_sec, double phase, uint32_t sample_rate)>;

            AudioStreamGenerator(AudioWaveform waveform = AudioWaveform::Sine,
                                 float frequency_hz = 440.0f,
                                 float amplitude = 0.5f,
                                 double duration_seconds = 0.0, // <= 0 => infinite stream
                                 uint32_t sample_rate = kDefaultSampleRate);

            AudioStreamPlaybackPtr instantiatePlayback() const override;

            uint32_t sampleRate() const override { return sample_rate_; }
            uint32_t channels() const override { return 2; }
            uint64_t frameCount() const override
            {
                return duration_seconds_ > 0.0
                           ? static_cast<uint64_t>(std::llround(duration_seconds_ * sample_rate_))
                           : 0;
            }
            double lengthSeconds() const override { return duration_seconds_ > 0.0 ? duration_seconds_ : 0.0; }
            const char *formatName() const override { return "Generator"; }
            bool isProcedural() const override { return true; }

            AudioWaveform waveform() const { return waveform_; }
            void setWaveform(AudioWaveform w) { waveform_ = w; }

            float frequencyHz() const { return frequency_hz_; }
            void setFrequencyHz(float hz) { frequency_hz_ = std::max(1.0f, hz); }

            float amplitude() const { return amplitude_; }
            void setAmplitude(float amp) { amplitude_ = Math::clampf(amp, 0.0f, 4.0f); }

            void setCustomCallback(CustomCallback cb) { custom_callback_ = std::move(cb); }
            const CustomCallback &customCallback() const { return custom_callback_; }

        private:
            AudioWaveform waveform_ = AudioWaveform::Sine;
            float frequency_hz_ = 440.0f;
            float amplitude_ = 0.5f;
            double duration_seconds_ = 0.0;
            uint32_t sample_rate_ = kDefaultSampleRate;
            CustomCallback custom_callback_;
        };

        //======================================================================
        // Unified loader: inspects header magic and file extension (.mp3 / .wav)
        //======================================================================
        AudioStreamPtr loadAudioStream(const std::string &path, std::string *error = nullptr);
        AudioStreamPtr loadAudioStreamFromMemory(const uint8_t *data,
                                                 size_t size,
                                                 const std::string &hint_ext = "",
                                                 std::string *error = nullptr);

    } // namespace Audio
} // namespace Genesis

#endif /* __GENESIS_AUDIO_STREAM_HPP__ */
