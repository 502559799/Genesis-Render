#include "media/video_queue.hpp"
#include "media/media_player.hpp"

#if !defined(__EMSCRIPTEN__)
#include "media/offline_video.hpp"
#include "media/video_audio.hpp"
#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

namespace Genesis::Media
{
    struct VideoQueue::Stream
    {
        std::string source;
        uint32_t max_dimension = 0;
        std::shared_ptr<VideoAudioStream> audio; // worker only
        std::unique_ptr<MediaPlayer> player; // worker only
        std::unique_ptr<OfflineVideo> offline; // worker only
        Frame result;
        double elapsed = 0;
        int64_t seek_frame = -1;
        uint64_t revision = 0;
        bool audio_enabled = false;
        bool started = false, queued = false, closing = false, loop = false;
    };

    struct VideoQueue::Worker
    {
        std::mutex mutex;
        std::condition_variable wake;
        std::deque<Handle> pending;
        bool stopping = false;
        std::thread thread{[this] { run(); }};

        ~Worker()
        {
            {
                std::lock_guard lock(mutex);
                stopping = true;
            }
            wake.notify_one();
            thread.join();
        }

        void enqueue(const Handle &s)
        {
            if (s->queued) return;
            s->queued = true;
            pending.push_back(s);
            wake.notify_one();
        }

        static Frame decode(Stream &s, double elapsed, bool loop, int64_t seek, bool audio_enabled)
        {
            Frame frame;
            // Probe on the worker and keep the original extension. A recognized
            // but malformed GVID must never fall through to another demuxer.
            if (!s.player && !s.offline)
            {
                s.offline = OfflineVideo::open(s.source, s.max_dimension, frame.error);
                if (!frame.error.empty()) return frame;
            }
            if (s.offline) return s.offline->advance(elapsed, loop, seek, audio_enabled);
            if (!s.player)
            {
                s.player = std::make_unique<MediaPlayer>();
                if (audio_enabled) s.audio = std::make_shared<VideoAudioStream>();
                if (!s.player->open(s.source, false, &frame.error, true, s.max_dimension, s.audio.get()) ||
                    !s.player->hasVideo())
                {
                    s.player.reset();
                    s.audio.reset();
                    if (frame.error.empty()) frame.error = "No video stream";
                    return frame;
                }
                if (!s.player->hasAudio()) s.audio.reset();
            }
            auto &player = *s.player;
            frame.duration = player.duration();
            frame.fps = player.info().fps;
            frame.has_audio = player.hasAudio();
            if (frame.has_audio && audio_enabled != bool(s.audio))
            {
                if (audio_enabled)
                {
                    auto sink = std::make_shared<VideoAudioStream>();
                    if (player.setVideoAudioOutput(sink.get())) s.audio = std::move(sink);
                }
                else
                {
                    player.setVideoAudioOutput(nullptr);
                    s.audio.reset();
                }
            }
            if (frame.has_audio) frame.audio = s.audio;
            if (seek >= 0)
            {
                double t = seek / (frame.fps > 0 ? frame.fps : 30.);
                if (frame.duration > 0) t = std::min(t, std::max(0., frame.duration - 1.e-6));
                if (!(t == 0 && player.position() == 0 && player.videoPixels()) && !player.seek(t))
                {
                    frame.error = "Cannot seek video";
                    return frame;
                }
            }
            if (elapsed > 0)
            {
                const double target = player.position() + elapsed;
                if (loop && frame.duration > 0 && target >= frame.duration)
                {
                    if (!player.seek(std::fmod(target, frame.duration))) frame.error = "Cannot loop video";
                    elapsed = 0;
                }
                player.play();
                player.update(elapsed);
                frame.ended = !player.playing();
                if (frame.ended && loop && frame.duration <= 0 && player.seek(0))
                    frame.ended = false;
            }
            frame.position = player.position();
            frame.width = player.videoWidth();
            frame.height = player.videoHeight();
            frame.pixels = player.takeVideoFrame();
            return frame;
        }

        void run()
        {
            for (;;)
            {
                std::unique_lock lock(mutex);
                wake.wait(lock, [&] { return stopping || !pending.empty(); });
                if (stopping)
                {
                    lock.unlock();
                    pending.clear(); // release pending closes here, not on the caller joining us
                    return;
                }
                Handle s = std::move(pending.front());
                pending.pop_front();
                s->queued = false;
                const bool closing = s->closing || (s->result.ended && s->seek_frame < 0) || !s->result.error.empty();
                const bool loop = s->loop, audio = s->audio_enabled;
                const auto revision = s->revision;
                const auto seek = s->seek_frame;
                s->seek_frame = -1;
                const double elapsed = s->elapsed;
                s->elapsed = 0;
                lock.unlock();
                if (closing) continue; // last reference destroys decoder on worker

                Frame next;
                try { next = decode(*s, elapsed, loop, seek, audio); }
                catch (const std::exception &e) { next.error = e.what(); }
                lock.lock();
                if (!s->closing && revision == s->revision)
                {
                    if (next.pixels.empty()) next.pixels.swap(s->result.pixels);
                    std::swap(next, s->result);
                }
                lock.unlock(); // reclaim superseded pixels outside the mutex
            }
        }
    };

    VideoQueue::VideoQueue() : worker_(std::make_unique<Worker>()) {}
    VideoQueue::~VideoQueue() = default;

    VideoQueue::Handle VideoQueue::open(const std::string &source, uint32_t max_dimension)
    {
        auto s = std::make_shared<Stream>();
        s->source = source;
        s->max_dimension = max_dimension;
        return s;
    }

    VideoQueue::Frame VideoQueue::advance(const Handle &s, double seconds, bool loop, int64_t seek, bool audio)
    {
        std::vector<uint8_t> stale;
        std::lock_guard lock(worker_->mutex);
        auto &r = s->result;
        if (seek >= 0)
        {
            ++s->revision;
            s->seek_frame = seek;
            s->elapsed = 0;
            r.ended = false;
            r.seeking = true;
            stale.swap(r.pixels);
        }
        Frame frame;
        frame.pixels.swap(r.pixels);
        frame.audio = r.audio;
        frame.fps = r.fps;
        frame.has_audio = r.has_audio;
        frame.seeking = r.seeking;
        frame.width = r.width;
        frame.height = r.height;
        frame.position = r.position;
        frame.duration = r.duration;
        frame.ended = r.ended;
        frame.error = r.error;
        if (!r.ended && r.error.empty() && (seek >= 0 || seconds > 0 || !s->started || audio != s->audio_enabled))
        {
            s->audio_enabled = audio;
            if (seconds > 0 && std::isfinite(s->elapsed + seconds)) s->elapsed += seconds;
            s->started = true;
            s->loop = loop;
            worker_->enqueue(s);
        }
        return frame;
    }

    void VideoQueue::close(Handle &s)
    {
        if (!s) return;
        std::lock_guard lock(worker_->mutex);
        s->closing = true;
        worker_->enqueue(s);
        s.reset();
    }
}
#else
namespace Genesis::Media
{
    struct VideoQueue::Worker {};
    VideoQueue::VideoQueue() = default;
    VideoQueue::~VideoQueue() = default;
    VideoQueue::Handle VideoQueue::open(const std::string &, uint32_t) { return {}; }
    VideoQueue::Frame VideoQueue::advance(const Handle &, double, bool, int64_t, bool)
    {
        Frame frame;
        frame.error = "Video decoding unavailable in this build";
        return frame;
    }
    void VideoQueue::close(Handle &) {}
}
#endif
