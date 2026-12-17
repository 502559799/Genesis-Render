#pragma once

#include "renderer/frame_resources.hpp"
#include <vector>
#include <unordered_map>

namespace Genesis::ECS { struct SkinnedMeshData; }

namespace Genesis::Render
{
    class GpuSkinning
    {
    public:
        void beginFrame();
        void endFrame(FrameAllocator &frames);
        void shutdown(RHI::RHIDevice *device, FrameAllocator &frames);
        RHI::RHIBuffer *prepare(RHI::RHIDevice *device, FrameAllocator &frames,
                                RHI::RHICommandBuffer *cmd, RHI::RHIBuffer *base, uint32_t count,
                                const ECS::SkinnedMeshData &mesh, uint64_t revision, bool &dispatched);
        RHI::RHIBuffer *output(const ECS::SkinnedMeshData &mesh) const;

    private:
        struct Slot
        {
            RHI::RHIBuffer *palette = nullptr;
            RHI::RHIDescriptorSet *set = nullptr;
        };
        struct Stream
        {
            RHI::RHIBuffer *base = nullptr, *output = nullptr;
            std::vector<Slot> slots;
            uint64_t revision = 0;
            bool used = false;
            void retire(FrameAllocator &frames);
        };
        std::unordered_map<uint64_t, Stream> streams_;
        RHI::RHIResourceLayout *layout_ = nullptr;
        RHI::RHIPipeline *pipeline_ = nullptr;
        bool attempted_ = false;
        bool initialize(RHI::RHIDevice *device);
    };
}
