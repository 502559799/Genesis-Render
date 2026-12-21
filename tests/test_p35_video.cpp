#if !defined(__EMSCRIPTEN__)
#include "test_framework.hpp"
#include "media/video_audio.hpp"
#include "media/video_queue.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>

namespace
{
    using Genesis::Media::VideoQueue;
    using Bytes = std::vector<uint8_t>;
    using Clock = std::chrono::steady_clock;

    // One baseline JPEG block, DC only. The two one-symbol Huffman tables
    // encode a 7-bit DC amplitude followed by EOB. No encoder dependency.
    Bytes jpeg(uint8_t amplitude)
    {
        Bytes data{0xff, 0xd8, 0xff, 0xdb, 0, 67, 0};
        data.insert(data.end(), 64, 8);
        data.insert(data.end(), {0xff, 0xc0, 0, 11, 8, 0, 4, 0, 8, 1, 1, 0x11, 0,
                                 0xff, 0xc4, 0, 38});
        for (uint8_t table : {0, 16})
        {
            data.insert(data.end(), {table, 1});
            data.insert(data.end(), 15, 0);
            data.push_back(table ? 0 : 7);
        }
        data.insert(data.end(), {0xff, 0xda, 0, 8, 1, 1, 0, 0, 63, 0, amplitude, 0x7f, 0xff, 0xd9});
        return data;
    }

    void put(Bytes &out, size_t offset, uint64_t value, int bytes = 4)
    {
        for (int i = 0; i < bytes; ++i) out[offset + i] = uint8_t(value >> (i * 8));
    }

    Bytes clip(bool audio = false)
    {
        Bytes data{'G', 'V', 'I', 'D', '0', '0', '0', '1'};
        data.resize(32 + 4 * 8);
        put(data, 8, 8);
        put(data, 12, 4);
        put(data, 16, 4);
        put(data, 20, 2);
        put(data, 24, 3);
        size_t offset = 32;
        for (uint8_t amplitude : {63, 64, 96})
        {
            put(data, offset, data.size(), 8);
            offset += 8;
            const auto image = jpeg(amplitude);
            data.insert(data.end(), image.begin(), image.end());
        }
        put(data, offset, data.size(), 8);
        if (audio)
        {
            put(data, 28, 72000);
            const auto start = data.size();
            data.resize(start + 72000 * 4);
            for (int i = 0; i < 72000; ++i)
            {
                const int level = (1 + i / 24000) * 4096;
                put(data, start + i * 4, level, 2);
                put(data, start + i * 4 + 2, uint16_t(-level), 2);
            }
        }
        return data;
    }

    struct Movie
    {
        std::filesystem::path path = std::filesystem::temp_directory_path() /
            ("genesis-p35-" + std::to_string(Clock::now().time_since_epoch().count()) + ".mp4");
        explicit Movie(const Bytes &data)
        {
            std::ofstream out(path, std::ios::binary);
            CHECK(out.write(reinterpret_cast<const char *>(data.data()), data.size()).good());
        }
        ~Movie()
        {
            std::error_code ec;
            std::filesystem::remove(path, ec);
        }
    };

    template <class Ready>
    VideoQueue::Frame waitFor(VideoQueue &queue, const VideoQueue::Handle &stream, bool audio, Ready ready)
    {
        const auto deadline = Clock::now() + std::chrono::seconds(3);
        while (Clock::now() < deadline)
        {
            auto frame = queue.advance(stream, 0, false, -1, audio);
            if (!frame.error.empty() || (!frame.seeking && ready(frame))) return frame;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK_MSG(false, "VideoQueue timeout");
        return {};
    }

    bool pixels(const VideoQueue::Frame &frame) { return !frame.pixels.empty(); }

    void checkImage(const VideoQueue::Frame &frame, int gray)
    {
        CHECK_MSG(frame.error.empty(), frame.error);
        CHECK(frame.pixels.size() == size_t(frame.width * frame.height * 4));
        CHECK(frame.pixels.size() >= 4 && frame.pixels[0] == gray && frame.pixels[3] == 255);
    }
}

TEST(p35_video, paused_first_frame_seek_loop_and_end)
{
    Movie movie(clip());
    VideoQueue queue;
    auto stream = queue.open(movie.path.string(), 4);
    auto frame = waitFor(queue, stream, false, pixels);
    checkImage(frame, 64);
    CHECK(frame.width == 4 && frame.height == 2 && !frame.has_audio && !frame.audio);
    CHECK(frame.position == 0 && frame.fps == 2 && frame.duration == 1.5);
    CHECK(queue.advance(stream, 0, false).pixels.empty());
    queue.advance(stream, .25, false);
    frame = waitFor(queue, stream, false, [](const auto &f) { return f.position == .25; });
    CHECK(frame.pixels.empty() && frame.error.empty());
    queue.advance(stream, .25, false);
    checkImage(waitFor(queue, stream, false, pixels), 192);
    CHECK(queue.advance(stream, 0, false, 0).seeking);
    CHECK(queue.advance(stream, 0, false, INT64_MAX).seeking);
    frame = waitFor(queue, stream, false, pixels);
    checkImage(frame, 224);
    CHECK(frame.position == 1 && !frame.ended);
    queue.advance(stream, 3.625, true);
    frame = waitFor(queue, stream, false, pixels);
    checkImage(frame, 64);
    CHECK(frame.position == .125 && !frame.ended);
    queue.advance(stream, 3, false);
    frame = waitFor(queue, stream, false, [](const auto &f) { return f.ended; });
    checkImage(frame, 224);
    CHECK(frame.position == frame.duration);
    queue.advance(stream, 0, false, 0);
    checkImage(waitFor(queue, stream, false, pixels), 64);
    queue.close(stream);
    CHECK(!stream);
}

TEST(p35_video, stereo_clock_seek_loop_and_toggle)
{
    Movie movie(clip(true));
    VideoQueue queue;
    auto stream = queue.open(movie.path.string());
    queue.advance(stream, 0, false, 1, true);
    auto frame = waitFor(queue, stream, true, pixels);
    checkImage(frame, 192);
    CHECK(frame.has_audio && frame.audio && frame.position == .5);
    if (!frame.audio) return;
    auto voice = frame.audio->instantiatePlayback();
    voice->start();
    auto mix = [&](double level) {
        frame.audio->sync(frame.position);
        Genesis::Audio::StereoFrame out;
        CHECK_EQ(voice->mix(&out, 1, 48000), 1u);
        CHECK_NEAR(out.left, level, 1.e-6);
        CHECK_NEAR(out.right, -level, 1.e-6);
        CHECK_NEAR(voice->playbackPosition(), frame.position + 1. / 48000, 1.e-8);
    };
    mix(.25);
    queue.advance(stream, .5, false, -1, true);
    frame = waitFor(queue, stream, true, pixels);
    checkImage(frame, 224);
    if (!frame.audio) { CHECK(false); return; }
    mix(.375);
    queue.advance(stream, .5, true, -1, true);
    frame = waitFor(queue, stream, true, pixels);
    checkImage(frame, 64);
    if (!frame.audio) { CHECK(false); return; }
    mix(.125);
    queue.advance(stream, 0, false, 2, true);
    frame = waitFor(queue, stream, true, pixels);
    CHECK(frame.audio && frame.position == 1);
    if (!frame.audio) return;
    mix(.375);
    frame = waitFor(queue, stream, false, [](const auto &f) { return !f.audio; });
    CHECK(frame.has_audio && frame.position == 1 && frame.pixels.empty());
    frame = waitFor(queue, stream, true, [](const auto &f) { return bool(f.audio); });
    CHECK(frame.audio && frame.position == 1 && frame.pixels.empty());
    if (!frame.audio) return;
    voice = frame.audio->instantiatePlayback();
    voice->start();
    mix(.375);
    queue.close(stream);
}

TEST(p35_video, fractional_rate_and_short_audio)
{
    auto data = clip(true);
    put(data, 16, 5);
    put(data, 20, 3);
    put(data, 28, 1);
    data.resize(data.size() - (72000 - 1) * 4);
    Movie movie(data);
    VideoQueue queue;
    auto stream = queue.open(movie.path.string());
    queue.advance(stream, 0, false, 2, true);
    auto frame = waitFor(queue, stream, true, pixels);
    checkImage(frame, 224);
    CHECK_NEAR(frame.fps, 5. / 3, 1.e-12);
    CHECK_NEAR(frame.position, 1.2, 1.e-12);
    CHECK_NEAR(frame.duration, 1.8, 1.e-12);
    CHECK(frame.audio);
    if (!frame.audio) return;
    auto voice = frame.audio->instantiatePlayback();
    voice->start();
    Genesis::Audio::StereoFrame out[2];
    CHECK_EQ(voice->mix(out, 2, 48000), 2u);
    CHECK(out[0].left == 0 && out[0].right == 0);
    queue.advance(stream, .6, true, -1, true);
    frame = waitFor(queue, stream, true, pixels);
    checkImage(frame, 64);
    CHECK(!frame.ended && frame.position == 0);
    CHECK_EQ(voice->mix(out, 2, 48000), 2u);
    CHECK(out[0].left == .125 && out[0].right == -.125);
    CHECK(out[1].left == 0 && out[1].right == 0);
    queue.close(stream);
}

TEST(p35_video, rejects_malformed_header_offsets_jpeg_and_pcm)
{
    auto reject = [](const Bytes &data) {
        Movie movie(data);
        VideoQueue queue;
        auto stream = queue.open(movie.path.string());
        const auto frame = waitFor(queue, stream, true, pixels);
        CHECK(frame.error.find("GVID") != std::string::npos && frame.pixels.empty() && !frame.audio);
        queue.close(stream);
    };
    for (auto [offset, value] : std::vector<std::pair<size_t, uint32_t>>{
             {8, 1281}, {12, 0}, {16, 121}, {20, 0}, {20, 161}, {24, 0}, {24, 7201},
             {28, UINT32_MAX}, {32, 63}, {40, 64}, {44, 1}, {48, 65}, {56, UINT32_MAX},
             {8, 7}, // valid dimensions, but not the JPEG's actual size
             {64, 0}})
    {
        auto data = clip();
        put(data, offset, value);
        reject(data);
    }
    auto data = clip(true);
    data.pop_back();
    reject(data);
    data.resize(12);
    reject(data);
}

TEST(p35_video, skips_late_frames_and_closes_pending_requests)
{
    auto data = clip();
    data[64 + jpeg(63).size()] = 0; // only frame 1 is corrupt
    Movie movie(data);
    VideoQueue queue;
    for (int i = 0; i < 16; ++i)
    {
        auto pending = queue.open(movie.path.string());
        queue.advance(pending, 0, false, 0);
        queue.close(pending);
    }
    auto stream = queue.open(movie.path.string());
    checkImage(waitFor(queue, stream, false, pixels), 64);
    queue.advance(stream, 1.125, false);
    checkImage(waitFor(queue, stream, false, pixels), 224);
    queue.advance(stream, 0, false, 1);
    const auto frame = waitFor(queue, stream, false, pixels);
    CHECK(frame.error.find("GVID JPEG") != std::string::npos && frame.pixels.empty());
    queue.close(stream);
}
#endif
