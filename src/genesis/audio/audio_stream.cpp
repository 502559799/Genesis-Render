/*
 * Genesis Render - AudioStream & AudioStreamPlayback implementation
 */
#include "audio/audio_stream.hpp"
#include "resource/resource_types.hpp"

#define MINIMP3_IMPLEMENTATION
#define MINIMP3_FLOAT_OUTPUT
#include "minimp3.h"
#include "minimp3_ex.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

namespace Genesis
{
    namespace Audio
    {
        namespace
        {
            uint16_t readU16LE(const uint8_t *p)
            {
                return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
            }

            uint32_t readU32LE(const uint8_t *p)
            {
                return static_cast<uint32_t>(p[0]) |
                       (static_cast<uint32_t>(p[1]) << 8) |
                       (static_cast<uint32_t>(p[2]) << 16) |
                       (static_cast<uint32_t>(p[3]) << 24);
            }

            std::string lowerExtension(const std::string &path)
            {
                auto dot = path.find_last_of('.');
                if (dot == std::string::npos) return {};
                std::string ext = path.substr(dot);
                for (char &c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                return ext;
            }

            //------------------------------------------------------------------
            // Sample-buffer playback: double-precision fractional phase with
            // exact gapless loop modulo (never truncates sub-sample phase).
            //------------------------------------------------------------------
            class SampleBufferPlayback final : public AudioStreamPlayback
            {
            public:
                explicit SampleBufferPlayback(std::shared_ptr<const AudioStreamSampleBuffer> stream)
                    : stream_(std::move(stream)),
                      loop_(stream_ ? stream_->defaultLoop() : false)
                {
                }

                void start(double from_seconds) override
                {
                    seek(from_seconds);
                    loop_count_ = 0;
                    playing_ = stream_ && !stream_->frames().empty();
                }

                void stop() override
                {
                    playing_ = false;
                }

                void seek(double seconds) override
                {
                    if (!stream_ || stream_->frames().empty() || stream_->sampleRate() == 0)
                    {
                        cursor_ = 0.0;
                        return;
                    }
                    const double n = static_cast<double>(stream_->frames().size());
                    double target = std::max(0.0, seconds) * static_cast<double>(stream_->sampleRate());
                    if (loop_ && n > 0.0)
                    {
                        target = std::fmod(target, n);
                        if (target < 0.0) target += n;
                    }
                    else
                    {
                        target = std::min(target, n);
                    }
                    cursor_ = target;
                }

                double playbackPosition() const override
                {
                    if (!stream_ || stream_->sampleRate() == 0) return 0.0;
                    return cursor_ / static_cast<double>(stream_->sampleRate());
                }

                bool isPlaying() const override { return playing_; }
                void setLoop(bool loop) override { loop_ = loop; }
                bool loop() const override { return loop_; }
                uint64_t loopCount() const override { return loop_count_; }

                uint32_t mix(StereoFrame *out_frames,
                             uint32_t frame_count,
                             uint32_t dst_sample_rate,
                             float pitch_scale) override
                {
                    if (!playing_ || !stream_ || !out_frames || frame_count == 0 || dst_sample_rate == 0)
                    {
                        return 0;
                    }

                    const auto &src = stream_->frames();
                    const size_t n = src.size();
                    const uint32_t src_rate = stream_->sampleRate();
                    if (n == 0 || src_rate == 0)
                    {
                        playing_ = false;
                        return 0;
                    }

                    const double n_d = static_cast<double>(n);
                    const double safe_pitch = std::clamp(static_cast<double>(pitch_scale), 0.05, 8.0);
                    // Exact resampling ratio: src_rate / dst_rate * pitch_scale
                    const double step = (static_cast<double>(src_rate) / static_cast<double>(dst_sample_rate)) * safe_pitch;

                    uint32_t produced = 0;
                    for (uint32_t i = 0; i < frame_count; ++i)
                    {
                        if (loop_)
                        {
                            while (cursor_ >= n_d)
                            {
                                cursor_ -= n_d;
                                ++loop_count_;
                            }
                            if (cursor_ < 0.0) cursor_ = 0.0;
                        }
                        else if (cursor_ >= n_d)
                        {
                            playing_ = false;
                            break;
                        }

                        const size_t idx0 = std::min<size_t>(static_cast<size_t>(cursor_), n - 1);
                        const float frac = static_cast<float>(cursor_ - static_cast<double>(idx0));
                        const size_t idx1 = loop_ ? ((idx0 + 1 < n) ? (idx0 + 1) : 0)
                                                  : std::min<size_t>(idx0 + 1, n - 1);

                        const StereoFrame &a = src[idx0];
                        const StereoFrame &b = src[idx1];
                        out_frames[i].left = a.left + (b.left - a.left) * frac;
                        out_frames[i].right = a.right + (b.right - a.right) * frac;

                        cursor_ += step;
                        ++produced;
                    }

                    if (!loop_ && cursor_ >= n_d)
                    {
                        playing_ = false;
                    }
                    return produced;
                }

            private:
                std::shared_ptr<const AudioStreamSampleBuffer> stream_;
                double cursor_ = 0.0;
                bool playing_ = false;
                bool loop_ = false;
                uint64_t loop_count_ = 0;
            };

            //------------------------------------------------------------------
            // Procedural generator playback
            //------------------------------------------------------------------
            class GeneratorPlayback final : public AudioStreamPlayback
            {
            public:
                explicit GeneratorPlayback(std::shared_ptr<const AudioStreamGenerator> stream)
                    : stream_(std::move(stream)),
                      loop_(stream_ ? stream_->defaultLoop() : true)
                {
                }

                void start(double from_seconds) override
                {
                    seek(from_seconds);
                    loop_count_ = 0;
                    playing_ = (stream_ != nullptr);
                }

                void stop() override { playing_ = false; }

                void seek(double seconds) override
                {
                    time_sec_ = std::max(0.0, seconds);
                    if (stream_)
                    {
                        phase_ = std::fmod(time_sec_ * static_cast<double>(stream_->frequencyHz()), 1.0);
                    }
                }

                double playbackPosition() const override { return time_sec_; }
                bool isPlaying() const override { return playing_; }
                void setLoop(bool loop) override { loop_ = loop; }
                bool loop() const override { return loop_; }
                uint64_t loopCount() const override { return loop_count_; }

                uint32_t mix(StereoFrame *out_frames,
                             uint32_t frame_count,
                             uint32_t dst_sample_rate,
                             float pitch_scale) override
                {
                    if (!playing_ || !stream_ || !out_frames || frame_count == 0 || dst_sample_rate == 0)
                        return 0;

                    const double safe_pitch = std::clamp(static_cast<double>(pitch_scale), 0.05, 8.0);
                    const double dt = safe_pitch / static_cast<double>(dst_sample_rate);
                    const double freq = static_cast<double>(stream_->frequencyHz()) * safe_pitch;
                    const double phase_inc = freq / static_cast<double>(dst_sample_rate);
                    const float amp = stream_->amplitude();
                    const double dur = stream_->lengthSeconds();
                    const AudioWaveform wf = stream_->waveform();
                    const auto &cb = stream_->customCallback();

                    uint32_t produced = 0;
                    for (uint32_t i = 0; i < frame_count; ++i)
                    {
                        if (dur > 0.0)
                        {
                            if (loop_)
                            {
                                while (time_sec_ >= dur)
                                {
                                    time_sec_ -= dur;
                                    ++loop_count_;
                                }
                            }
                            else if (time_sec_ >= dur)
                            {
                                playing_ = false;
                                break;
                            }
                        }

                        StereoFrame s{};
                        if (cb)
                        {
                            s = cb(time_sec_, phase_, dst_sample_rate);
                        }
                        else
                        {
                            const double two_pi = 6.28318530717958647692;
                            switch (wf)
                            {
                            case AudioWaveform::Sine:
                            {
                                float v = static_cast<float>(std::sin(two_pi * phase_)) * amp;
                                s = {v, v};
                                break;
                            }
                            case AudioWaveform::Triangle:
                            {
                                double p = phase_ - std::floor(phase_);
                                float v = static_cast<float>(1.0 - 4.0 * std::abs(p - 0.5)) * amp;
                                s = {v, v};
                                break;
                            }
                            case AudioWaveform::Saw:
                            {
                                double p = phase_ - std::floor(phase_);
                                float v = static_cast<float>(2.0 * p - 1.0) * amp;
                                s = {v, v};
                                break;
                            }
                            case AudioWaveform::Square:
                            {
                                double p = phase_ - std::floor(phase_);
                                float v = (p < 0.5 ? 1.0f : -1.0f) * amp;
                                s = {v, v};
                                break;
                            }
                            case AudioWaveform::WhiteNoise:
                            {
                                rng_ = rng_ * 1664525u + 1013904223u;
                                float l = (static_cast<float>((rng_ >> 8) & 0xFFFFu) / 32767.5f - 1.0f) * amp;
                                rng_ = rng_ * 1664525u + 1013904223u;
                                float r = (static_cast<float>((rng_ >> 8) & 0xFFFFu) / 32767.5f - 1.0f) * amp;
                                s = {l, r};
                                break;
                            }
                            case AudioWaveform::SynthChord:
                            {
                                double w1 = std::sin(two_pi * phase_);
                                double w2 = std::sin(two_pi * phase_ * 1.25992105); // Major third
                                double w3 = std::sin(two_pi * phase_ * 1.49830708); // Perfect fifth
                                double w4 = std::sin(two_pi * phase_ * 2.0 + 0.35);
                                float l = static_cast<float>((w1 * 0.42 + w2 * 0.28 + w3 * 0.22 + w4 * 0.12)) * amp;
                                float r = static_cast<float>((w1 * 0.42 + w2 * 0.22 + w3 * 0.28 - w4 * 0.12)) * amp;
                                s = {l, r};
                                break;
                            }
                            }
                        }

                        out_frames[i] = s;
                        phase_ += phase_inc;
                        if (phase_ >= 1024.0) phase_ -= 1024.0;
                        time_sec_ += dt;
                        ++produced;
                    }

                    if (dur > 0.0 && !loop_ && time_sec_ >= dur)
                    {
                        playing_ = false;
                    }
                    return produced;
                }

            private:
                std::shared_ptr<const AudioStreamGenerator> stream_;
                double time_sec_ = 0.0;
                double phase_ = 0.0;
                uint32_t rng_ = 0x9E3779B9u;
                bool playing_ = false;
                bool loop_ = true;
                uint64_t loop_count_ = 0;
            };
        } // namespace

        //======================================================================
        // AudioStreamSampleBuffer
        //======================================================================
        AudioStreamPlaybackPtr AudioStreamSampleBuffer::instantiatePlayback() const
        {
            auto self = std::static_pointer_cast<const AudioStreamSampleBuffer>(shared_from_this());
            return std::make_unique<SampleBufferPlayback>(std::move(self));
        }

        //======================================================================
        // AudioStreamWAV
        //======================================================================
        std::shared_ptr<AudioStreamWAV> AudioStreamWAV::fromFrames(std::vector<StereoFrame> frames,
                                                                   uint32_t sample_rate,
                                                                   uint32_t channels,
                                                                   bool loop)
        {
            auto wav = std::make_shared<AudioStreamWAV>();
            wav->frames_ = std::move(frames);
            wav->sample_rate_ = std::max<uint32_t>(1, sample_rate);
            wav->channels_ = std::clamp<uint32_t>(channels, 1, 2);
            wav->setDefaultLoop(loop);
            return wav;
        }

        std::shared_ptr<AudioStreamWAV> AudioStreamWAV::fromMonoSamples(const std::vector<float> &samples,
                                                                        uint32_t sample_rate,
                                                                        bool loop)
        {
            std::vector<StereoFrame> frames(samples.size());
            for (size_t i = 0; i < samples.size(); ++i)
            {
                frames[i] = {samples[i], samples[i]};
            }
            return fromFrames(std::move(frames), sample_rate, 1, loop);
        }

        std::shared_ptr<AudioStreamWAV> AudioStreamWAV::loadFromFile(const std::string &path, std::string *error)
        {
            std::vector<uint8_t> bytes;
            if (!ResourceIO::readFile(path, bytes))
            {
                if (error) *error = "Failed to read WAV file: " + path;
                return nullptr;
            }
            auto stream = loadFromMemory(bytes.data(), bytes.size(), error);
            if (stream) stream->setSourcePath(path);
            return stream;
        }

        std::shared_ptr<AudioStreamWAV> AudioStreamWAV::loadFromMemory(const uint8_t *data,
                                                                       size_t size,
                                                                       std::string *error)
        {
            if (!data || size < 44 || std::memcmp(data, "RIFF", 4) != 0 || std::memcmp(data + 8, "WAVE", 4) != 0)
            {
                if (error) *error = "Invalid RIFF/WAVE header";
                return nullptr;
            }

            uint16_t audio_format = 0;
            uint16_t num_channels = 0;
            uint32_t sample_rate = 0;
            uint16_t bits_per_sample = 0;
            const uint8_t *pcm_data = nullptr;
            size_t pcm_size = 0;

            size_t offset = 12;
            while (offset + 8 <= size)
            {
                const uint8_t *chunk_hdr = data + offset;
                uint32_t chunk_size = readU32LE(chunk_hdr + 4);
                offset += 8;
                if (offset + chunk_size > size) chunk_size = static_cast<uint32_t>(size - offset);

                if (std::memcmp(chunk_hdr, "fmt ", 4) == 0 && chunk_size >= 16)
                {
                    audio_format = readU16LE(data + offset + 0);
                    num_channels = readU16LE(data + offset + 2);
                    sample_rate = readU32LE(data + offset + 4);
                    bits_per_sample = readU16LE(data + offset + 14);
                    // WAVE_FORMAT_EXTENSIBLE (0xFFFE)
                    if (audio_format == 0xFFFE && chunk_size >= 40)
                    {
                        audio_format = readU16LE(data + offset + 24);
                    }
                }
                else if (std::memcmp(chunk_hdr, "data", 4) == 0)
                {
                    pcm_data = data + offset;
                    pcm_size = chunk_size;
                }

                offset += chunk_size + (chunk_size & 1u);
            }

            if (!pcm_data || pcm_size == 0 || num_channels == 0 || sample_rate == 0)
            {
                if (error) *error = "Incomplete WAV fmt/data chunks";
                return nullptr;
            }

            const size_t bytes_per_sample = bits_per_sample / 8;
            if (bytes_per_sample == 0 || !((audio_format == 1 && (bits_per_sample == 8 || bits_per_sample == 16 ||
                                                                  bits_per_sample == 24 || bits_per_sample == 32)) ||
                                           (audio_format == 3 && (bits_per_sample == 32 || bits_per_sample == 64))))
            {
                if (error) *error = "Unsupported WAV sample encoding";
                return nullptr;
            }

            const size_t frame_stride = bytes_per_sample * num_channels;
            const size_t total_frames = pcm_size / frame_stride;
            if (total_frames == 0)
            {
                if (error) *error = "WAV contains zero PCM frames";
                return nullptr;
            }

            auto readSample = [&](const uint8_t *p) -> float
            {
                if (audio_format == 1)
                {
                    switch (bits_per_sample)
                    {
                    case 8: return (static_cast<int>(p[0]) - 128) / 128.0f;
                    case 16:
                    {
                        int16_t s = static_cast<int16_t>(readU16LE(p));
                        return static_cast<float>(s) / 32768.0f;
                    }
                    case 24:
                    {
                        int32_t s = static_cast<int32_t>(p[0]) |
                                    (static_cast<int32_t>(p[1]) << 8) |
                                    (static_cast<int32_t>(static_cast<int8_t>(p[2])) << 16);
                        return static_cast<float>(s) / 8388608.0f;
                    }
                    case 32:
                    {
                        int32_t s = static_cast<int32_t>(readU32LE(p));
                        return static_cast<float>(static_cast<double>(s) / 2147483648.0);
                    }
                    }
                }
                else if (audio_format == 3)
                {
                    if (bits_per_sample == 32)
                    {
                        float f = 0.0f;
                        std::memcpy(&f, p, sizeof(float));
                        return sanitizeSample(f);
                    }
                    if (bits_per_sample == 64)
                    {
                        double d = 0.0;
                        std::memcpy(&d, p, sizeof(double));
                        return sanitizeSample(static_cast<float>(d));
                    }
                }
                return 0.0f;
            };

            std::vector<StereoFrame> frames(total_frames);
            for (size_t i = 0; i < total_frames; ++i)
            {
                const uint8_t *row = pcm_data + i * frame_stride;
                float l = readSample(row);
                float r = (num_channels >= 2) ? readSample(row + bytes_per_sample) : l;
                frames[i] = {l, r};
            }

            auto wav = std::make_shared<AudioStreamWAV>();
            wav->frames_ = std::move(frames);
            wav->sample_rate_ = sample_rate;
            wav->channels_ = std::min<uint32_t>(num_channels, 2);
            return wav;
        }

        //======================================================================
        // AudioStreamMP3 (minimp3_ex with LAME/Xing gapless trimming)
        //======================================================================
        std::shared_ptr<AudioStreamMP3> AudioStreamMP3::loadFromFile(const std::string &path, std::string *error)
        {
            std::vector<uint8_t> bytes;
            if (!ResourceIO::readFile(path, bytes))
            {
                if (error) *error = "Failed to read MP3 file: " + path;
                return nullptr;
            }
            auto stream = loadFromMemory(bytes.data(), bytes.size(), error);
            if (stream) stream->setSourcePath(path);
            return stream;
        }

        std::shared_ptr<AudioStreamMP3> AudioStreamMP3::loadFromMemory(const uint8_t *data,
                                                                       size_t size,
                                                                       std::string *error)
        {
            if (!data || size < 4)
            {
                if (error) *error = "Empty MP3 buffer";
                return nullptr;
            }

            mp3dec_ex_t dec{};
            if (mp3dec_ex_open_buf(&dec, data, size, MP3D_SEEK_TO_SAMPLE) != 0)
            {
                mp3dec_ex_close(&dec);
                if (error) *error = "minimp3 failed to open MP3 stream";
                return nullptr;
            }

            if (dec.info.channels <= 0 || dec.info.hz <= 0 || dec.samples == 0)
            {
                mp3dec_ex_close(&dec);
                if (error) *error = "MP3 stream contained no valid audio frames";
                return nullptr;
            }

            const int ch = dec.info.channels;
            const int sr = dec.info.hz;
            const size_t total_samples = dec.samples;
            std::vector<mp3d_sample_t> raw(total_samples);
            const size_t got_samples = mp3dec_ex_read(&dec, raw.data(), total_samples);
            mp3dec_ex_close(&dec);

            const size_t frame_count = got_samples / static_cast<size_t>(ch);
            if (frame_count == 0)
            {
                if (error) *error = "MP3 decode yielded 0 PCM frames";
                return nullptr;
            }

            std::vector<StereoFrame> frames(frame_count);
            if (ch == 1)
            {
                for (size_t i = 0; i < frame_count; ++i)
                {
                    float s = sanitizeSample(raw[i]);
                    frames[i] = {s, s};
                }
            }
            else
            {
                for (size_t i = 0; i < frame_count; ++i)
                {
                    frames[i] = {
                        sanitizeSample(raw[i * static_cast<size_t>(ch) + 0]),
                        sanitizeSample(raw[i * static_cast<size_t>(ch) + 1]),
                    };
                }
            }

            auto mp3 = std::make_shared<AudioStreamMP3>();
            mp3->frames_ = std::move(frames);
            mp3->sample_rate_ = static_cast<uint32_t>(sr);
            mp3->channels_ = static_cast<uint32_t>(std::min(ch, 2));
            return mp3;
        }

        //======================================================================
        // AudioStreamGenerator
        //======================================================================
        AudioStreamGenerator::AudioStreamGenerator(AudioWaveform waveform,
                                                   float frequency_hz,
                                                   float amplitude,
                                                   double duration_seconds,
                                                   uint32_t sample_rate)
            : waveform_(waveform),
              frequency_hz_(std::max(1.0f, frequency_hz)),
              amplitude_(Math::clampf(amplitude, 0.0f, 4.0f)),
              duration_seconds_(duration_seconds),
              sample_rate_(std::max<uint32_t>(8000, sample_rate))
        {
            default_loop_ = (duration_seconds <= 0.0);
        }

        AudioStreamPlaybackPtr AudioStreamGenerator::instantiatePlayback() const
        {
            auto self = std::static_pointer_cast<const AudioStreamGenerator>(shared_from_this());
            return std::make_unique<GeneratorPlayback>(std::move(self));
        }

        //======================================================================
        // Unified loaders
        //======================================================================
        AudioStreamPtr loadAudioStreamFromMemory(const uint8_t *data,
                                                 size_t size,
                                                 const std::string &hint_ext,
                                                 std::string *error)
        {
            if (!data || size < 4)
            {
                if (error) *error = "Audio buffer is empty";
                return nullptr;
            }

            // Magic-byte sniff first so misnamed files still load reliably.
            if (size >= 12 && std::memcmp(data, "RIFF", 4) == 0 && std::memcmp(data + 8, "WAVE", 4) == 0)
            {
                return AudioStreamWAV::loadFromMemory(data, size, error);
            }

            std::string ext = lowerExtension(hint_ext);
            if (ext == ".wav")
            {
                if (auto wav = AudioStreamWAV::loadFromMemory(data, size, error)) return wav;
            }

            std::string mp3_err;
            if (auto mp3 = AudioStreamMP3::loadFromMemory(data, size, &mp3_err))
            {
                return mp3;
            }

            std::string wav_err;
            if (auto wav = AudioStreamWAV::loadFromMemory(data, size, &wav_err))
            {
                return wav;
            }

            if (error) *error = !mp3_err.empty() ? mp3_err : wav_err;
            return nullptr;
        }

        AudioStreamPtr loadAudioStream(const std::string &path, std::string *error)
        {
            std::vector<uint8_t> bytes;
            if (!ResourceIO::readFile(path, bytes))
            {
                if (error) *error = "Failed to open audio file: " + path;
                return nullptr;
            }
            auto stream = loadAudioStreamFromMemory(bytes.data(), bytes.size(), path, error);
            if (stream) stream->setSourcePath(path);
            return stream;
        }

    } // namespace Audio
} // namespace Genesis
