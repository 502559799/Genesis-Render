#pragma once

#include "renderer/frame_resources.hpp"
#include <unordered_map>
#include <vector>

namespace Genesis::ECS { class World; struct ParticleEmitterComponent; }

namespace Genesis::Render
{
    struct RenderStats;

    // The compute pass runs once before all views. The live stream doubles
    // as the instance buffer, including on frames with no simulation tick.
    class GpuParticles
    {
    public:
        void prepare(ECS::World &world, RHI::RHIDevice *device, FrameAllocator &frames,
                     RHI::RHICommandBuffer *cmd, RenderStats &stats);
        void shutdown(RHI::RHIDevice *device, FrameAllocator &frames);
        RHI::RHIBuffer *output(uint64_t id) const;
        RHI::RHIDescriptorSet *meshInstances(uint64_t id, RHI::RHIDevice *device, RHI::RHIResourceLayout *layout);

    private:
        struct Slot
        {
            RHI::RHIBuffer *commands = nullptr, *counter = nullptr;
            RHI::RHIDescriptorSet *sets[2]{};
            void retire(FrameAllocator &frames);
        };
        struct Stream
        {
            RHI::RHIBuffer *state[2]{};
            RHI::RHIDescriptorSet *instances[2]{};
            std::vector<Slot> slots;
            uint32_t current = 0, count = 0;
            bool used = false;
            void retire(FrameAllocator &frames);
        };
        std::unordered_map<uint64_t, Stream> streams_;
        RHI::RHIResourceLayout *layout_ = nullptr;
        RHI::RHIPipeline *pipeline_ = nullptr;
        bool initialize(RHI::RHIDevice *device);
        bool simulate(Stream &stream, ECS::ParticleEmitterComponent &e, RHI::RHIDevice *device,
                      FrameAllocator &frames, RHI::RHICommandBuffer *cmd, RenderStats &stats);
    };
}
