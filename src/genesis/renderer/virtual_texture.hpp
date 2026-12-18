#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Genesis::RHI
{
    class RHIDevice;
    class RHICommandBuffer;
} // namespace Genesis::RHI
namespace Genesis::Render
{
    struct CameraState;
    struct RenderItem;
    struct GpuTexture;
    class FrameAllocator;

    struct StreamingStats
    {
        uint32_t textures = 0, resident = 0, capacity = 0, wanted = 0, pending = 0;
        uint32_t uploaded = 0, upload_bytes = 0, mip = 0, failed = 0;
        uint64_t evicted = 0;
    };

    bool openVirtualTexture(const std::string &path, RHI::RHIDevice &device, GpuTexture &out);

    // One worker and one bounded batch shared by all visible atlases of a renderer.
    class VirtualStreamer
    {
      public:
        VirtualStreamer();
        ~VirtualStreamer();
        void update(RHI::RHIDevice &device, FrameAllocator &frames, RHI::RHICommandBuffer &cmd,
                    const CameraState &camera, uint32_t width, uint32_t height, const std::vector<RenderItem> &opaque,
                    const std::vector<RenderItem> &transparent, uint32_t budget, bool borders, StreamingStats &stats);

      private:
        struct Worker;
        std::unique_ptr<Worker> worker_;
    };
} // namespace Genesis::Render
