#include "debug/frame_profile.hpp"
#include "debug/profiler.hpp"

#include <utility>
#ifdef GENESIS_ENABLE_TRACY
#include <algorithm>
#include <cstdio>
#include <deque>
#endif

namespace Genesis::Profile
{
    bool tracyConnected()
    {
#ifdef GENESIS_ENABLE_TRACY
        return TracyIsConnected;
#else
        return false;
#endif
    }

    const char *tracyStatus()
    {
#ifdef GENESIS_ENABLE_TRACY
        return tracyConnected() ? "connected" : "waiting";
#else
        return "not built";
#endif
    }

#ifdef GENESIS_ENABLE_TRACY
    namespace
    {
        // Read completion mailboxes on the recording thread. No Tracy calls on
        // driver threads, no extra GPU queries and no wait for late frames.
        struct TraceQueue
        {
            uint64_t session = 0;
            std::deque<std::shared_ptr<Frame>> pending;
        };
        thread_local TraceQueue queue;

        template<class... Args> void message(const char *format, Args... args)
        {
            char text[512];
            int n = std::snprintf(text, sizeof(text), format, args...);
            if (n > 0) GS_MESSAGE(text, std::min(size_t(n), sizeof(text) - 1));
        }

        void publish(const Frame &f, const GPU *gpu)
        {
            const auto id = static_cast<unsigned long long>(f.index);
            if (gpu && gpu->ms >= 0)
            {
                GS_PLOT("Genesis/GPU source frame", int64_t(f.index));
                GS_PLOT_F("Genesis/GPU ms", gpu->ms);
                message("Genesis GPU frame=%llu gpu_ms=%.6f source=%s", id, gpu->ms, f.gpu_note);
            }
            else
                message("Genesis GPU frame=%llu unavailable=%s", id,
                        f.gpu && !gpu ? "late result" : f.gpu_note);

            for (size_t i = 0; i < f.passes.size(); ++i)
            {
                const auto &pass = f.passes[i];
                char ms[40] = "n/a";
                if (gpu && gpu->passes[i] >= 0) std::snprintf(ms, sizeof(ms), "%.6f", gpu->passes[i]);
                message("Genesis Pass frame=%llu pass=%zu node=%u cpu_ms=%.6f gpu_ms=%s name=%s",
                        id, i, pass.node, pass.ms, ms, pass.name.c_str());
            }
        }

        void emit(const std::shared_ptr<Frame> &frame)
        {
            flushTraceResults();
            GS_PLOT("Genesis/frame", int64_t(frame->index));
            GS_PLOT_F("Engine/frame ms", frame->wall_ms);
            GS_PLOT("Genesis/upload bytes", int64_t(frame->counters[Upload].units));
            GS_PLOT("Genesis/preview copies", int64_t(frame->counters[Preview].calls));
            message("Genesis Frame frame=%llu wall_ms=%.6f workspace=%s passes=%zu",
                    static_cast<unsigned long long>(frame->index), frame->wall_ms,
                    frame->workspace.empty() ? "Runtime" : frame->workspace.c_str(), frame->passes.size());
            if (queue.pending.size() == 16)
            {
                publish(*queue.pending.front(), nullptr);
                queue.pending.pop_front();
            }
            queue.pending.push_back(frame);
            flushTraceResults();
            GS_FRAME_MARK;
        }
    }
#endif

    void flushTraceResults()
    {
#ifdef GENESIS_ENABLE_TRACY
        const auto session = tracy::GetProfiler().ConnectionId();
        if (!tracyConnected() || session != queue.session)
        {
            queue.pending.clear();
            queue.session = session;
            return;
        }
        // Preserve submission order even when the driver completes out of order.
        while (!queue.pending.empty())
        {
            const auto &f = *queue.pending.front();
            const auto *gpu = f.result();
            if (f.gpu && !gpu) break;
            publish(f, gpu);
            queue.pending.pop_front();
        }
#endif
    }

    Capture::Capture(std::shared_ptr<Frame> sample)
    {
        if (current) return;
#ifdef GENESIS_ENABLE_TRACY
        if (tracyConnected())
        {
            session_ = tracy::GetProfiler().ConnectionId();
            if (!sample) sample = std::make_shared<Frame>();
            sample->tracy_connected = true;
        }
        else if (!queue.pending.empty()) queue.pending.clear();
#endif
        if (!sample) return;
        frame_ = std::move(sample);
        current = frame_.get();
        start_ = Clock::now();
    }

    void Capture::finish()
    {
        if (!frame_) return;
        current = nullptr;
        auto frame = std::move(frame_);
        if (!frame->index) return;
        frame->wall_ms = elapsed(start_);
#ifdef GENESIS_ENABLE_TRACY
        if (frame->tracy_connected && tracyConnected() && session_ == tracy::GetProfiler().ConnectionId())
            emit(frame);
#endif
    }
}
