#pragma once

#include "media/video_queue.hpp"

#include <fstream>

namespace Genesis::Media
{
    // Worker-only GVID0001 reader. The index is resident; JPEGs and PCM are not.
    class OfflineVideo
    {
    public:
        // A null result without an error means the file is not GVID.
        static std::unique_ptr<OfflineVideo> open(const std::string &path, uint32_t max_dimension,
                                                  std::string &error);
        VideoQueue::Frame advance(double elapsed, bool loop, int64_t seek, bool audio_enabled);

    private:
        bool readIndex(uint32_t max_dimension);
        bool decodeFrame(uint32_t index, std::vector<uint8_t> &pixels);
        bool bufferAudio(bool reset);

        std::ifstream file_;
        std::vector<uint64_t> offsets_;
        std::vector<uint8_t> jpeg_;
        int width_ = 0, height_ = 0, output_width_ = 0, output_height_ = 0;
        uint32_t frame_count_ = 0, pcm_count_ = 0, pcm_next_ = 0;
        double fps_ = 0, duration_ = 0, position_ = 0;
        int64_t presented_ = -1;
        std::shared_ptr<VideoAudioStream> audio_;
    };
}
