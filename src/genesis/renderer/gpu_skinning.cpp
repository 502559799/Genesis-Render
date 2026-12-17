#include "renderer/gpu_skinning.hpp"
#include "animation/skeleton.hpp"
#include "renderer/render_internal.hpp"
#include <cstring>

namespace Genesis::Render
{
    using namespace RHI;

    bool GpuSkinning::initialize(RHIDevice *device)
    {
        if (attempted_) return pipeline_ != nullptr;
        attempted_ = true;
        if (!device->info().supports_compute) return false;
        ShaderStageDesc cs;
        if (!detail::fillShaderStage("anim/skinning.comp", device->backend(), ShaderStageFlagBits::Compute, cs))
            return false;
        ResourceLayoutDesc desc;
        desc.name = "skin";
        const char *names[] = {"BindPose", "Skinned", "Palette"};
        for (uint32_t i = 0; i < 3; ++i)
        {
            ResourceBinding b;
            b.set = 0;
            b.binding = i;
            b.type = ResourceType::StorageBuffer;
            b.stages = uint32_t(ShaderStageFlagBits::Compute);
            // Match Naga's compute storage layout (member-level NonWritable
            // in glslang SPIR-V still produces read_write WGSL bindings).
            b.read_only = false;
            b.name = names[i];
            desc.bindings.push_back(b);
        }
        layout_ = device->createResourceLayout(desc);
        if (!layout_) return false;
        PipelineDesc pd;
        pd.name = "anim.skinning";
        pd.is_compute = true;
        pd.compute_workgroup_x = 64;
        pd.compute_workgroup_y = pd.compute_workgroup_z = 1;
        pd.shaders = {cs};
        pd.resource_layout = layout_->desc();
        pipeline_ = device->createPipeline(pd);
        return pipeline_ != nullptr;
    }

    void GpuSkinning::Stream::retire(FrameAllocator &frames)
    {
        for (auto &slot : slots)
        {
            frames.release(slot.set);
            frames.release(slot.palette);
        }
        frames.release(output);
        *this = {};
    }

    void GpuSkinning::beginFrame()
    {
        for (auto &entry : streams_) entry.second.used = false;
    }

    void GpuSkinning::endFrame(FrameAllocator &frames)
    {
        for (auto it = streams_.begin(); it != streams_.end();)
        {
            if (it->second.used) { ++it; continue; }
            it->second.retire(frames);
            it = streams_.erase(it);
        }
    }

    void GpuSkinning::shutdown(RHIDevice *device, FrameAllocator &frames)
    {
        for (auto &entry : streams_) entry.second.retire(frames);
        streams_.clear();
        frames.flushReleases();
        if (pipeline_) device->destroyPipeline(pipeline_);
        if (layout_) device->destroyResourceLayout(layout_);
        pipeline_ = nullptr;
        layout_ = nullptr;
        attempted_ = false;
    }

    RHIBuffer *GpuSkinning::output(const ECS::SkinnedMeshData &mesh) const
    {
        auto it = streams_.find(mesh.stream_id.value);
        return it != streams_.end() && it->second.used ? it->second.output : nullptr;
    }

    RHIBuffer *GpuSkinning::prepare(RHIDevice *device, FrameAllocator &frames, RHICommandBuffer *cmd,
                                    RHIBuffer *base, uint32_t count, const ECS::SkinnedMeshData &mesh,
                                    uint64_t revision, bool &dispatched)
    {
        if (!base || !count || count > 65535u * 64u || mesh.palette.empty() ||
            base->size() < uint64_t(count) * sizeof(Vertex) || !initialize(device)) return nullptr;
        auto &stream = streams_[mesh.stream_id.value];
        if (stream.base != base)
        {
            stream.retire(frames);
            stream.base = base;
            stream.slots.resize(frames.slotCount());
            BufferDesc desc;
            desc.name = "skin.vertices";
            desc.usage = uint32_t(BufferUsageFlagBits::Storage) | uint32_t(BufferUsageFlagBits::Vertex) |
                         uint32_t(BufferUsageFlagBits::TransferSrc);
            desc.memory_usage = MemoryUsage::GpuOnly;
            desc.size = uint64_t(count) * sizeof(Vertex);
            stream.output = device->createBuffer(desc);
        }
        if (!stream.output) return nullptr;
        if (stream.revision == revision)
        {
            stream.used = true;
            return stream.output;
        }

        // The animation system owns the pose. Only its small palette is
        // written by the host, separately for each in-flight frame.
        static_assert(sizeof(Math::Mat4) == 64);
        const uint64_t size = 16 + mesh.palette.size() * 2 * sizeof(Math::Mat4);
        auto &slot = stream.slots[frames.slot()];
        if (!slot.set)
        {
            BufferDesc desc;
            desc.name = "skin.palette";
            desc.usage = uint32_t(BufferUsageFlagBits::Storage) | uint32_t(BufferUsageFlagBits::TransferDst);
            desc.memory_usage = MemoryUsage::CpuToGpu;
            desc.size = size;
            slot.palette = device->createBuffer(desc);
            if (!slot.palette) return nullptr;
            slot.set = device->createDescriptorSet(layout_, 0);
            if (!slot.set) return nullptr;
            DescriptorBufferInfo info[] = {{base, 0, base->size()}, {stream.output, 0, stream.output->size()},
                                           {slot.palette, 0, size}};
            WriteDescriptorSet writes[3]{};
            for (uint32_t i = 0; i < 3; ++i)
            {
                writes[i].binding = i;
                writes[i].type = ResourceType::StorageBuffer;
                writes[i].buffer_info = &info[i];
            }
            slot.set->write(writes, 3);
        }
        if (slot.palette->size() < size) return nullptr;
        thread_local std::vector<uint8_t> bytes;
        bytes.resize(size);
        const uint32_t header[] = {count, uint32_t(mesh.palette.size()), 0, 0};
        std::memcpy(bytes.data(), header, 16);
        auto *dst = bytes.data() + 16;
        for (const auto &joint : mesh.palette)
        {
            const Math::Mat4 normal = joint.normalMatrix();
            std::memcpy(dst, joint.m, 64);
            std::memcpy(dst + 64, normal.m, 64);
            dst += 128;
        }
        device->writeBuffer(slot.palette, bytes.data(), size, 0);
        // A single GPU-only output is reused across all cameras, shadows and
        // held LOD frames. Order its next write after the previous vertex fetch.
        if (stream.revision)
            cmd->bufferBarrier(stream.output, BufferAccess::VertexAttributeRead, BufferAccess::ShaderWrite);
        cmd->bindPipeline(pipeline_);
        cmd->bindDescriptorSets(pipeline_, &slot.set, 1, nullptr, 0);
        cmd->dispatch((count + 63) / 64, 1, 1);
        cmd->bufferBarrier(stream.output, BufferAccess::ShaderWrite, BufferAccess::VertexAttributeRead);
        stream.revision = revision;
        stream.used = dispatched = true;
        return stream.output;
    }
}
