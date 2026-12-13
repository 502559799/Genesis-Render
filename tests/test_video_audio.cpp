#include "test_framework.hpp"

#include "audio/audio_server.hpp"
#include "media/video_audio.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <thread>
#include <vector>

using namespace Genesis::Audio;
using Genesis::Media::VideoAudioStream;

namespace
{
    constexpr double kRate = 48000.0;

    void initOffline(AudioServer &server, uint32_t rate = 48000)
    {
        AudioServerConfig config;
        config.deterministic = true;
        config.open_output_device = false;
        config.sample_rate = rate;
        CHECK(server.initialize(config));
        server.clearBusEffects(0); // compare actual PCM without the master limiter
    }

    bool silent(const std::vector<StereoFrame> &frames)
    {
        return std::all_of(frames.begin(), frames.end(), [](const StereoFrame &f) {
            return f.left == 0.0f && f.right == 0.0f;
        });
    }
}

TEST(VideoAudio, PtsGapsUnderflowAndLatePackets)
{
    AudioServer server;
    initOffline(server);
    auto stream = std::make_shared<VideoAudioStream>();
    CHECK_EQ(stream->sampleRate(), 48000u);
    CHECK_EQ(stream->channels(), 2u);
    const auto voice = server.play(stream);
    CHECK(silent(server.mixFramesToVector(2)));
    CHECK(server.isPlaying(voice));

    const int16_t pcm[] = {16384, -8192, -4096, 8192};
    stream->push(pcm, 2, 4 / kRate);
    StereoFrame out[6];
    server.mixFrames(out, 6);
    CHECK_EQ(out[0].left, 0.0f);
    CHECK_EQ(out[1].right, 0.0f);
    CHECK_NEAR(out[2].left, 0.5f, 1e-6);
    CHECK_NEAR(out[2].right, -0.25f, 1e-6);
    CHECK_NEAR(out[3].left, -0.125f, 1e-6);
    CHECK_EQ(out[4].left, 0.0f);
    CHECK_EQ(out[5].right, 0.0f);
    CHECK_NEAR(server.playbackPosition(voice), 8 / kRate, 1e-9);

    stream->push(pcm, 2, 2 / kRate); // entirely late
    stream->push(pcm, 2, 7 / kRate); // only the second frame is still due
    const auto recovered = server.mixFramesToVector(2);
    CHECK_NEAR(recovered[0].right, 0.25f, 1e-6);
    CHECK_EQ(recovered[1].left, 0.0f);
    CHECK(server.isPlaying(voice));
}

TEST(VideoAudio, PausedVoiceAndMutedBusHaveDifferentClocks)
{
    AudioServer server;
    initOffline(server);
    const int bus = server.addBus("Video");
    auto stream = std::make_shared<VideoAudioStream>();
    std::vector<int16_t> pcm(2 * 512, 16384);
    pcm[2 * 64] = -8192;
    stream->push(pcm.data(), 512, 0.0);
    VoiceParams params;
    params.bus = "Video";
    const auto voice = server.play(stream, params);
    CHECK_NEAR(server.mixFramesToVector(64).front().left, 0.5, 1e-6);
    server.setPaused(voice, true);
    CHECK(silent(server.mixFramesToVector(256)));
    CHECK_NEAR(server.playbackPosition(voice), 64 / kRate, 1e-9);
    server.setPaused(voice, false);
    CHECK_NEAR(server.mixFramesToVector(64).front().left, -0.25, 1e-6);

    server.setBusMute(bus, true);
    CHECK(silent(server.mixFramesToVector(128)));
    CHECK_NEAR(server.playbackPosition(voice), 256 / kRate, 1e-9);
    server.setBusMute(bus, false);
    server.setBusVolumeDb(bus, -6.0206f);
    CHECK_NEAR(server.mixFramesToVector(128).back().left, 0.25, 1e-6);
    server.setVoiceVolumeDb(voice, -6.0206f);
    CHECK_NEAR(server.mixFramesToVector(128).back().right, 0.125, 1e-6);
}

TEST(VideoAudio, ResetInvalidatesOldAudioEvenAtSamePts)
{
    AudioServer server;
    initOffline(server);
    auto stream = std::make_shared<VideoAudioStream>();
    const int16_t pcm[] = {8192, 8192, -16384, -16384};
    stream->reset(3.0);
    stream->push(pcm, 2, 3.0);
    const auto voice = server.play(stream);
    CHECK_NEAR(server.mixFramesToVector(1)[0].left, 0.25, 1e-6);
    stream->reset(3.0);
    stream->push(pcm, 1, 3.0 + 2 / kRate);
    const auto after_seek = server.mixFramesToVector(3);
    CHECK_EQ(after_seek[0].left, 0.0f);
    CHECK_EQ(after_seek[1].left, 0.0f);
    CHECK_NEAR(after_seek[2].left, 0.25, 1e-6);
    CHECK_NEAR(server.playbackPosition(voice), 3.0 + 3 / kRate, 1e-9);

    stream->reset(0.0);
    stream->push(pcm, 2, -1 / kRate); // encoder pre-roll before video start
    CHECK_NEAR(server.mixFramesToVector(1)[0].left, -0.5, 1e-6);
    CHECK_NEAR(server.playbackPosition(voice), 1 / kRate, 1e-9);
}

TEST(VideoAudio, ClockToleratesJitterAndReanchorsInBothDirections)
{
    AudioServer server;
    initOffline(server);
    auto stream = std::make_shared<VideoAudioStream>();
    const auto voice = server.play(stream);
    const int16_t pcm[] = {8192, 0, -16384, 0};
    stream->push(pcm, 1, 0.0);
    stream->push(pcm + 2, 1, 0.5);
    stream->sync(0.04);
    CHECK_NEAR(server.mixFramesToVector(1)[0].left, 0.25, 1e-6);
    stream->sync(0.5);
    const auto advanced = server.mixFramesToVector(4800);
    CHECK_NEAR(advanced.front().left, -0.5, 1e-6);
    CHECK_NEAR(server.playbackPosition(voice), 0.6, 1e-9); // don't reuse a stale sync each block
    stream->sync(0.0);
    CHECK_NEAR(server.mixFramesToVector(1)[0].left, 0.25, 1e-6);
}

TEST(VideoAudio, ResamplingPitchAndGlobalSpeed)
{
    AudioServer server;
    initOffline(server, 32000);
    auto stream = std::make_shared<VideoAudioStream>();
    int16_t ramp[32];
    for (int i = 0; i < 16; ++i) ramp[2 * i] = ramp[2 * i + 1] = static_cast<int16_t>(i * 1024);
    stream->push(ramp, 16, 0.0);
    const auto voice = server.play(stream);
    const auto normal = server.mixFramesToVector(2); // source frames 0 and 1.5
    CHECK_NEAR(normal[1].left, 1.5 / 32, 1e-6);
    server.setVoicePitchScale(voice, 2.0f);
    const auto fast = server.mixFramesToVector(2); // 3 and 6
    CHECK_NEAR(fast[1].left, 6.0 / 32, 1e-6);
    server.setPlaybackSpeedScale(0.5f);
    const auto scaled = server.mixFramesToVector(2); // 9 and 10.5
    CHECK_NEAR(scaled[1].right, 10.5 / 32, 1e-6);
    CHECK_NEAR(server.playbackPosition(voice), 12 / kRate, 1e-9);
    server.seek(voice, 1 / kRate);
    CHECK_NEAR(server.mixFramesToVector(1)[0].left, 1.0 / 32, 1e-6);
}

TEST(VideoAudio, OverflowRetainsNewestPtsAndRejectsStaleOverwrite)
{
    AudioServer server;
    initOffline(server);
    auto stream = std::make_shared<VideoAudioStream>();
    constexpr uint32_t capacity = 1 << 17;
    std::vector<int16_t> pcm(2 * (capacity + 2), 8192);
    stream->push(pcm.data(), capacity + 2, 0.0);
    const int16_t late[] = {-16384, -16384};
    stream->push(late, 1, 0.0); // same physical slot as the first frame after wrap
    server.play(stream);
    const auto start = server.mixFramesToVector(3);
    CHECK_EQ(start[0].left, 0.0f);
    CHECK_EQ(start[1].right, 0.0f);
    CHECK_NEAR(start[2].left, 0.25, 1e-6);
    stream->sync(capacity / kRate);
    const auto wrapped = server.mixFramesToVector(3);
    CHECK_NEAR(wrapped[0].left, 0.25, 1e-6);
    CHECK_NEAR(wrapped[1].right, 0.25, 1e-6);
    CHECK_EQ(wrapped[2].left, 0.0f);
}

TEST(VideoAudio, ConcurrentWorkerResetsNeverTearStereoPairs)
{
    AudioServer server;
    initOffline(server);
    auto stream = std::make_shared<VideoAudioStream>();
    const auto voice = server.play(stream);
    std::thread worker([&] {
        int16_t pcm[2 * 512];
        for (int i = 0; i < 512; ++i)
        {
            for (int f = 0; f < 512; ++f)
            {
                pcm[2 * f] = static_cast<int16_t>(i * 32);
                pcm[2 * f + 1] = -pcm[2 * f];
            }
            stream->reset(0.0);
            stream->push(pcm, 512, 0.0);
        }
    });
    for (int i = 0; i < 128; ++i)
    {
        stream->sync(0.0);
        const auto block = server.mixFramesToVector(64);
        CHECK(std::all_of(block.begin(), block.end(), [](const StereoFrame &f) {
            return std::abs(f.left + f.right) < 1e-6f;
        }));
    }
    worker.join();
    server.seek(voice, 0.0);
    const auto latest = server.mixFramesToVector(1);
    CHECK_NEAR(latest.front().left, 511.0 / 1024, 1e-6);
    CHECK_NEAR(latest.front().right, -511.0 / 1024, 1e-6);
}
