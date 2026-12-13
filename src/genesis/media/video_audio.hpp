#pragma once

#include "audio/audio_stream.hpp"

#include <cstdint>
#include <memory>

namespace Genesis::Media
{
    // One decoder worker and one AudioServer voice per video instance.
    class VideoAudioStream final : public Audio::AudioStream
    {
    public:
        VideoAudioStream();

        // Worker: interleaved L/R S16, PTS of the first frame relative to video start.
        void push(const int16_t *interleaved, uint32_t stereo_frames, double pts_seconds);
        void reset(double seconds);

        // Main thread: publish the video clock, independently of decoder progress.
        void sync(double seconds);

        Audio::AudioStreamPlaybackPtr instantiatePlayback() const override;
        uint32_t sampleRate() const override { return kRate; }
        uint32_t channels() const override { return 2; }
        uint64_t frameCount() const override { return 0; }
        double lengthSeconds() const override { return 0.0; }
        const char *formatName() const override { return "VideoAudio"; }
        bool isProcedural() const override { return true; }

    private:
        static constexpr uint32_t kRate = 48000;
        struct Buffer;
        class Playback;
        std::shared_ptr<Buffer> buffer_;
    };
}
