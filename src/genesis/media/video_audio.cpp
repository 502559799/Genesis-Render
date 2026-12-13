#include "media/video_audio.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>

namespace Genesis::Media
{
    struct VideoAudioStream::Buffer
    {
        // 1 MiB, ~2.73 s. A slot publishes both channels and its ring turn
        // atomically: an overwrite can give the mixer silence, never torn PCM.
        static constexpr int64_t kCapacity = 1 << 17;
        static constexpr int64_t kMaxFrame = int64_t{1} << 47;
        static_assert(std::atomic<uint64_t>::is_always_lock_free && std::atomic<int64_t>::is_always_lock_free);
        struct Slot
        {
            std::atomic<uint64_t> word{0};
        };
        std::array<Slot, kCapacity> ring;

        // Virtual frame numbers never overlap across seeks. Turn zero is empty.
        std::atomic<int64_t> origin{kCapacity};
        std::atomic<int64_t> end{kCapacity};
        std::atomic<int64_t> video_frame{-1};

        static int64_t toFrame(double seconds)
        {
            constexpr double limit = static_cast<double>(kMaxFrame);
            return std::llround(std::clamp(seconds * kRate, -limit, limit));
        }

        Audio::StereoFrame sample(int64_t frame, int64_t limit) const
        {
            if (frame >= limit || frame < limit - kCapacity) return {};
            const uint64_t word = ring[frame % kCapacity].word.load(std::memory_order_relaxed);
            if ((word >> 32) != static_cast<uint64_t>(frame / kCapacity)) return {}; // PTS gap or overwritten
            const uint32_t packed = static_cast<uint32_t>(word);
            int16_t pcm[2];
            std::memcpy(pcm, &packed, sizeof(pcm));
            return {pcm[0] / 32768.0f, pcm[1] / 32768.0f};
        }
    };

    VideoAudioStream::VideoAudioStream() : buffer_(std::make_shared<Buffer>()) {}

    void VideoAudioStream::push(const int16_t *interleaved, uint32_t stereo_frames, double pts_seconds)
    {
        if (!interleaved || !stereo_frames || !std::isfinite(pts_seconds)) return;
        const int64_t origin = buffer_->origin.load(std::memory_order_relaxed);
        const int64_t first = origin + Buffer::toFrame(pts_seconds);
        const int64_t last = first + stereo_frames;
        const int64_t end = std::max(last, buffer_->end.load(std::memory_order_relaxed));

        // Trim pre-roll, oversized packets and stale arrivals before they can
        // overwrite newer audio at the same physical ring indices.
        const int64_t start = std::max({first, origin, end - Buffer::kCapacity});
        if (start >= last) return;
        interleaved += (start - first) * 2;
        for (int64_t frame = start; frame < last; ++frame, interleaved += 2)
        {
            uint32_t pcm;
            std::memcpy(&pcm, interleaved, sizeof(pcm));
            const uint64_t turn = static_cast<uint64_t>(frame / Buffer::kCapacity);
            buffer_->ring[frame % Buffer::kCapacity].word.store((turn << 32) | pcm, std::memory_order_relaxed);
        }
        buffer_->end.store(end, std::memory_order_release);
    }

    void VideoAudioStream::reset(double seconds)
    {
        buffer_->origin.store(0); // invalidate any block straddling the reset
        int64_t origin = buffer_->end.load(std::memory_order_relaxed) + 1;
        // Recycle the 32-bit turn tags only after ~186 years of cumulative PTS.
        if (origin >= 2 * Buffer::kMaxFrame)
        {
            for (auto &slot : buffer_->ring) slot.word.store(0, std::memory_order_relaxed);
            origin = Buffer::kCapacity;
        }
        buffer_->end.store(origin);
        buffer_->video_frame.store(Buffer::toFrame(std::max(0.0, seconds)));
        buffer_->origin.store(origin);
    }

    void VideoAudioStream::sync(double seconds)
    {
        if (std::isfinite(seconds)) buffer_->video_frame.store(Buffer::toFrame(std::max(0.0, seconds)));
    }

    class VideoAudioStream::Playback final : public Audio::AudioStreamPlayback
    {
    public:
        explicit Playback(const std::shared_ptr<Buffer> &buffer) : buffer_(buffer) {}

        void start(double from_seconds) override
        {
            seek(from_seconds);
            if (from_seconds == 0.0 && last_video_frame_ >= 0) cursor_ = static_cast<double>(last_video_frame_);
            playing_ = true;
        }

        void stop() override { playing_ = false; }
        void seek(double seconds) override
        {
            origin_ = buffer_->origin.load();
            last_video_frame_ = buffer_->video_frame.load();
            cursor_ = static_cast<double>(Buffer::toFrame(std::max(0.0, seconds)));
        }

        double playbackPosition() const override { return cursor_ / kRate; }
        bool isPlaying() const override { return playing_; }
        void setLoop(bool loop) override { loop_ = loop; }
        bool loop() const override { return loop_; }
        uint64_t loopCount() const override { return 0; } // Video decoder owns looping and calls reset().

        uint32_t mix(Audio::StereoFrame *out, uint32_t count, uint32_t dst_rate, float pitch) override
        {
            if (!playing_ || !out || !count || !dst_rate) return 0;
            const int64_t origin = buffer_->origin.load();
            if (!origin)
            {
                std::fill_n(out, count, Audio::StereoFrame{});
                return count;
            }

            // Consume each video clock value once, not once per mixer block.
            // A reset always re-anchors, even within the normal ~60 ms jitter allowance.
            const int64_t video = buffer_->video_frame.load();
            if (video >= 0 && (origin != origin_ ||
                               (video != last_video_frame_ && std::abs(cursor_ - video) > 0.060 * kRate)))
                cursor_ = static_cast<double>(video);
            origin_ = origin;
            last_video_frame_ = video;

            const int64_t end = buffer_->end.load(std::memory_order_acquire);
            const double speed = std::isfinite(pitch) ? std::clamp(pitch, 0.05f, 8.0f) : 1.0f;
            const double step = kRate * speed / dst_rate;
            for (uint32_t i = 0; i < count; ++i)
            {
                const auto index = static_cast<int64_t>(cursor_);
                const float fraction = static_cast<float>(cursor_ - index);
                const auto a = buffer_->sample(origin + index, end);
                if (fraction == 0.0f)
                    out[i] = a;
                else
                {
                    const auto b = buffer_->sample(origin + index + 1, end);
                    out[i] = a * (1.0f - fraction) + b * fraction;
                }
                cursor_ += step; // Missing data is silence, never EOF or a stalled clock.
            }
            if (buffer_->origin.load() != origin) std::fill_n(out, count, Audio::StereoFrame{});
            return count;
        }

    private:
        std::shared_ptr<Buffer> buffer_;
        int64_t origin_ = 0;
        int64_t last_video_frame_ = -1;
        double cursor_ = 0.0;
        bool playing_ = false;
        bool loop_ = false;
    };

    Audio::AudioStreamPlaybackPtr VideoAudioStream::instantiatePlayback() const
    {
        return std::make_unique<Playback>(buffer_);
    }
}
