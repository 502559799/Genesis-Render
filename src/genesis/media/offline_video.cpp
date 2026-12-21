#if !defined(__EMSCRIPTEN__)
#include "media/offline_video.hpp"
#include "media/video_audio.hpp"
#include "external/stb_image.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Genesis::Media
{
    namespace
    {
        constexpr uint32_t kRate = 48000;
        constexpr uint64_t kMaxFile = 128ull << 20;
        constexpr uint64_t kMaxJpeg = 8ull << 20;

        template <typename T>
        T littleEndian(const uint8_t *bytes)
        {
            T value = 0;
            for (size_t i = 0; i < sizeof(T); ++i) value |= T(bytes[i]) << (8 * i);
            return value;
        }
    }

    std::unique_ptr<OfflineVideo> OfflineVideo::open(const std::string &path, uint32_t max_dimension,
                                                     std::string &error)
    {
        auto video = std::make_unique<OfflineVideo>();
        video->file_.open(path, std::ios::binary);
        char magic[8];
        if (!video->file_.read(magic, sizeof(magic)) || std::memcmp(magic, "GVID0001", 8) != 0)
            return nullptr;
        if (!video->readIndex(max_dimension))
        {
            error = "Invalid GVID header, file size or frame index";
            return nullptr;
        }
        return video;
    }

    bool OfflineVideo::readIndex(uint32_t max_dimension)
    {
        uint8_t header[24];
        if (!file_.read(reinterpret_cast<char *>(header), sizeof(header))) return false;
        const auto w = littleEndian<uint32_t>(header);
        const auto h = littleEndian<uint32_t>(header + 4);
        const auto num = littleEndian<uint32_t>(header + 8);
        const auto den = littleEndian<uint32_t>(header + 12);
        frame_count_ = littleEndian<uint32_t>(header + 16);
        pcm_count_ = littleEndian<uint32_t>(header + 20);
        if (!w || !h || w > 1280 || h > 1280 || !num || !den || num > 60ull * den ||
            !frame_count_ || frame_count_ > 7200 || uint64_t(frame_count_) * den > 120ull * num ||
            pcm_count_ > 120 * kRate)
            return false;

        file_.seekg(0, std::ios::end);
        const std::streamoff size = file_.tellg();
        const uint64_t first = 32 + 8 * (frame_count_ + 1);
        if (size < 0 || uint64_t(size) > kMaxFile || uint64_t(size) < first + 4ull * pcm_count_) return false;
        const uint64_t pcm_start = uint64_t(size) - 4ull * pcm_count_;
        file_.seekg(32);
        offsets_.resize(frame_count_ + 1);
        for (uint32_t i = 0; i <= frame_count_; ++i)
        {
            uint8_t bytes[8];
            if (!file_.read(reinterpret_cast<char *>(bytes), sizeof(bytes))) return false;
            const auto offset = offsets_[i] = littleEndian<uint64_t>(bytes);
            if (offset > pcm_start || (!i && offset != first)) return false;
            if (i && (offset <= offsets_[i - 1] || offset - offsets_[i - 1] > kMaxJpeg)) return false;
        }
        if (offsets_.back() != pcm_start) return false;

        fps_ = double(num) / den;
        duration_ = double(frame_count_) * den / num;
        width_ = int(w);
        height_ = int(h);
        const auto edge = std::max(w, h);
        const double scale = max_dimension && max_dimension < edge ? double(max_dimension) / edge : 1.;
        output_width_ = std::max(1, int(std::lround(w * scale)));
        output_height_ = std::max(1, int(std::lround(h * scale)));
        return true;
    }

    bool OfflineVideo::decodeFrame(uint32_t index, std::vector<uint8_t> &pixels)
    {
        const int size = int(offsets_[index + 1] - offsets_[index]);
        jpeg_.resize(size);
        file_.seekg(offsets_[index]);
        if (size < 4 || !file_.read(reinterpret_cast<char *>(jpeg_.data()), size) ||
            jpeg_[0] != 0xff || jpeg_[1] != 0xd8 || jpeg_[size - 2] != 0xff || jpeg_.back() != 0xd9)
            return false;

        // Check the SOF dimensions before allowing stb to allocate the decoded image.
        int w, h, channels;
        if (!stbi_info_from_memory(jpeg_.data(), size, &w, &h, &channels) || w != width_ || h != height_)
            return false;
        std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> rgba(
            stbi_load_from_memory(jpeg_.data(), size, &w, &h, &channels, 4), stbi_image_free);
        if (!rgba || w != width_ || h != height_) return false;
        pixels.resize(size_t(output_width_) * output_height_ * 4);
        if (w == output_width_ && h == output_height_)
            std::memcpy(pixels.data(), rgba.get(), pixels.size());
        else
        {
            for (int y = 0; y < output_height_; ++y)
            {
                const int sy = (2 * y + 1) * h / (2 * output_height_);
                for (int x = 0; x < output_width_; ++x)
                {
                    const int sx = (2 * x + 1) * w / (2 * output_width_);
                    std::memcpy(&pixels[4 * (y * output_width_ + x)], rgba.get() + 4 * (sy * w + sx), 4);
                }
            }
        }
        return true;
    }

    bool OfflineVideo::bufferAudio(bool reset)
    {
        const auto current = uint32_t(std::llround(position_ * kRate));
        if (!audio_ || reset || (current > pcm_next_ && pcm_next_ < pcm_count_))
        {
            if (!audio_) audio_ = std::make_shared<VideoAudioStream>();
            audio_->reset(position_);
            pcm_next_ = current;
        }
        // Refill at 250 ms, staying well inside the shared stream's 2.73 s ring.
        if (pcm_next_ >= pcm_count_ || pcm_next_ >= current + kRate / 4) return true;
        const auto end = std::min(pcm_count_, current + kRate / 2);
        file_.seekg(offsets_.back() + 4ull * pcm_next_);
        while (pcm_next_ < end)
        {
            constexpr uint32_t chunk = 2048;
            uint8_t bytes[chunk * 4];
            int16_t pcm[chunk * 2];
            const auto count = std::min(chunk, end - pcm_next_);
            if (!file_.read(reinterpret_cast<char *>(bytes), 4 * count)) return false;
            for (uint32_t i = 0; i < 2 * count; ++i)
                pcm[i] = static_cast<int16_t>(littleEndian<uint16_t>(bytes + 2 * i));
            audio_->push(pcm, count, double(pcm_next_) / kRate);
            pcm_next_ += count;
        }
        return true;
    }

    VideoQueue::Frame OfflineVideo::advance(double elapsed, bool loop, int64_t seek, bool audio_enabled)
    {
        VideoQueue::Frame frame;
        frame.duration = duration_;
        frame.fps = fps_;
        frame.width = output_width_;
        frame.height = output_height_;
        frame.has_audio = pcm_count_ != 0;
        if (seek >= 0) position_ = std::min<int64_t>(seek, frame_count_ - 1) / fps_;
        position_ += elapsed;
        // A rational seek plus one frame may fall a few ulps short of EOF.
        constexpr double epsilon = 1.e-9;
        const bool at_end = position_ + epsilon >= duration_;
        const bool wrapped = loop && at_end;
        if (wrapped)
        {
            position_ = std::fmod(position_, duration_);
            if (position_ + epsilon >= duration_ || position_ < epsilon) position_ = 0;
        }
        else if (at_end) position_ = duration_;
        frame.ended = at_end && !loop;
        frame.position = position_;

        // Frames are independent: skip directly to the presentation time even
        // if multiple render ticks accumulated while the worker was busy.
        const auto index = std::min(frame_count_ - 1, uint32_t(position_ * fps_ + 1.e-7));
        if (index != presented_ || seek >= 0 || wrapped)
        {
            if (!decodeFrame(index, frame.pixels))
            {
                frame.error = "Invalid GVID JPEG at frame " + std::to_string(index);
                return frame;
            }
            presented_ = index;
        }
        if (!audio_enabled || !frame.has_audio) audio_.reset();
        else if (!bufferAudio(seek >= 0 || wrapped)) frame.error = "Cannot read GVID PCM";
        frame.audio = audio_;
        return frame;
    }
}
#endif
