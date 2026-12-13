// Opt-in real-time benchmark; the ordinary test uses the bundled clip and
// verifies the no-audio-device path without a real-time wait.
#include "test_framework.hpp"
#include "test_gpu_utils.hpp"
#include "media/media_player.hpp"
#include "media/video_queue.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <thread>

#if GENESIS_ENABLE_FFMPEG
TEST(video_decode_cost, device_free_progress)
{
    using namespace Genesis::Media;
    using Clock = std::chrono::steady_clock;
    const char *file = std::getenv("GENESIS_BENCH_VIDEO");
    if (!file || !*file)
    {
        MediaPlayer player;
        CHECK(player.open(gpu_test::assetPath("media/sample.mp4"), false));
        CHECK(player.hasAudio() && !player.audioDeviceOpen());
        player.play();
        for (int i = 0; i < 90; ++i) player.update(1. / 60.);
        const auto serial = player.videoSerial();
        for (int i = 0; i < 60; ++i) player.update(1. / 60.);
        CHECK(player.videoSerial() >= serial + 25);
        CHECK(player.queuedAudioSamples() > 0);
        return;
    }

    for (const auto mode : {0, 1, 2})
    {
        MediaPlayer player;
        VideoQueue queue;
        VideoQueue::Handle stream;
        std::vector<double> times;
        constexpr int calls = 174;
        times.reserve(calls);
        uint64_t serial = 0;
        int frames = 0, late = 0;
        double first_ms = 0;
        const auto begin = Clock::now();
        if (mode == 0)
        {
            CHECK(player.open(file, false, nullptr, true));
            player.play();
        }
        else stream = queue.open(file);
        const auto start = Clock::now();
        for (int i = 0; i < calls; ++i)
        {
            const auto before = Clock::now();
            bool changed;
            VideoQueue::Frame result;
            if (mode == 0)
            {
                player.update(1. / 60.);
                changed = player.videoSerial() != serial;
                serial = player.videoSerial();
            }
            else
            {
                result = queue.advance(stream, 1. / 60., false, -1, mode == 2);
                changed = !result.pixels.empty();
            }
            const auto now = Clock::now();
            times.push_back(std::chrono::duration<double, std::micro>(now - before).count());
            if (!result.error.empty()) { CHECK_MSG(false, result.error); break; }
            if (changed)
            {
                if (!frames++) first_ms = std::chrono::duration<double, std::milli>(now - begin).count();
                if (i >= 90) ++late;
            }
            std::this_thread::sleep_until(start + std::chrono::microseconds((i + 1) * 1000000 / 60));
        }
        if (stream) queue.close(stream);
        std::sort(times.begin(), times.end());
        std::printf("[VideoBench] mode=%s first_ms=%.3f main_p95_us=%.3f main_max_us=%.3f frames=%d after_1.5s=%d\n",
                    mode == 0 ? "sync" : (mode == 1 ? "async" : "async_pcm"), first_ms,
                    times[(times.size() * 95 - 1) / 100], times.back(), frames, late);
        CHECK(frames > 0 && late > 0);
    }
}
#endif
