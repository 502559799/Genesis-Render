#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Genesis::Media
{
    class VideoAudioStream;
    // One worker per animation system. A stream has at most one queued
    // request and one unpublished frame; neither queue grows with frame lag.
    class VideoQueue
    {
    public:
        struct Stream;
        using Handle = std::shared_ptr<Stream>;
        struct Frame
        {
            std::vector<uint8_t> pixels;
            std::shared_ptr<VideoAudioStream> audio;
            int width = 0, height = 0;
            double position = 0, duration = 0, fps = 0;
            bool ended = false, has_audio = false, seeking = false;
            std::string error;
        };

        VideoQueue();
        ~VideoQueue();
        Handle open(const std::string &source, uint32_t max_dimension = 0);
        Frame advance(const Handle &stream, double seconds, bool loop, int64_t seek_frame = -1,
                      bool audio_enabled = false);
        void close(Handle &stream);

    private:
        struct Worker;
        std::unique_ptr<Worker> worker_;
    };
}
