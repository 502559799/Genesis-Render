#include "renderer/gpu_particles.hpp"
#include "renderer/render_internal.hpp"
#include "renderer/render_system.hpp"
#include "particles/particle_types.hpp"
#include <cstring>

namespace Genesis::Render
{
    using namespace RHI;

    namespace
    {
        // std430 ParticleCommands, followed by fixed steps and births.
        struct Commands
        {
            uint32_t previous, births, steps, survivors;
            uint32_t colors, sizes, velocities, pad;
            GpuVec4 settings;
            GpuVec4 gradient[8], curves[8], speeds[8];
        };
        static_assert(sizeof(Commands) == 432);
        static_assert(sizeof(ECS::ParticleForces) == 64 && sizeof(ECS::ParticleBirth) == 64);
    }

    bool GpuParticles::initialize(RHIDevice *device)
    {
        if (pipeline_) return true;
        if (!device->info().supports_compute) return false;
        ShaderStageDesc cs;
        if (!detail::fillShaderStage("scene/particle_sim.comp", device->backend(), ShaderStageFlagBits::Compute, cs))
            return false;
        if (!layout_)
        {
            ResourceLayoutDesc desc;
            desc.name = "particles";
            const char *names[] = {"ParticleCommands", "ParticleInput", "ParticleOutput", "ParticleCounter"};
            for (uint32_t i = 0; i < 4; ++i)
            {
                ResourceBinding b;
                b.set = 0;
                b.binding = i;
                b.type = ResourceType::StorageBuffer;
                b.stages = uint32_t(ShaderStageFlagBits::Compute);
                b.read_only = false; // matches Naga's read_write storage declarations
                b.name = names[i];
                desc.bindings.push_back(b);
            }
            layout_ = device->createResourceLayout(desc);
            if (!layout_) return false;
        }
        PipelineDesc pd;
        pd.name = "particles.sim";
        pd.is_compute = true;
        pd.compute_workgroup_x = 64;
        pd.compute_workgroup_y = pd.compute_workgroup_z = 1;
        pd.shaders = {cs};
        pd.resource_layout = layout_->desc();
        pipeline_ = device->createPipeline(pd);
        return pipeline_ != nullptr;
    }

    void GpuParticles::Slot::retire(FrameAllocator &frames)
    {
        for (auto *set : sets) frames.release(set);
        frames.release(commands);
        frames.release(counter);
        *this = {};
    }

    void GpuParticles::Stream::retire(FrameAllocator &frames)
    {
        for (auto &slot : slots) slot.retire(frames);
        for (auto *set : instances) frames.release(set);
        for (auto *buffer : state) frames.release(buffer);
    }

    void GpuParticles::shutdown(RHIDevice *device, FrameAllocator &frames)
    {
        for (auto &entry : streams_) entry.second.retire(frames);
        streams_.clear();
        frames.flushReleases();
        if (pipeline_) device->destroyPipeline(pipeline_);
        if (layout_) device->destroyResourceLayout(layout_);
        pipeline_ = nullptr;
        layout_ = nullptr;
    }

    RHIBuffer *GpuParticles::output(uint64_t id) const
    {
        auto it = streams_.find(id);
        if (it == streams_.end() || !it->second.count) return nullptr;
        return it->second.state[it->second.current];
    }

    RHIDescriptorSet *GpuParticles::meshInstances(uint64_t id, RHIDevice *device, RHIResourceLayout *layout)
    {
        auto *buffer = output(id);
        if (!buffer || !layout) return nullptr;
        auto &stream = streams_.at(id);
        auto &set = stream.instances[stream.current];
        if (!set)
        {
            set = device->createDescriptorSet(layout, 1);
            if (!set) return nullptr;
            DescriptorBufferInfo info{buffer, 0, buffer->size()};
            WriteDescriptorSet write{0, 0, 1, ResourceType::StorageBuffer, &info, nullptr};
            set->write(&write, 1);
        }
        return set;
    }

    void GpuParticles::prepare(ECS::World &world, RHIDevice *device, FrameAllocator &frames,
                               RHICommandBuffer *cmd, RenderStats &stats)
    {
        for (auto &entry : streams_) entry.second.used = false;
        world.each<ECS::ParticleEmitterComponent>([&](ECS::Entity, ECS::ParticleEmitterComponent &e)
        {
            if (e.gpu.id && !e.gpu_failed)
            {
                auto &stream = streams_[e.gpu.id];
                stream.used = simulate(stream, e, device, frames, cmd, stats);
                e.gpu_failed = !stream.used;
                if (stream.used && e.enabled) ++stats.gpu_particle_emitters;
            }
            if (e.enabled && e.gpu_simulation && (!e.gpu.id || e.gpu_failed)) ++stats.particle_fallbacks;
        });
        for (auto it = streams_.begin(); it != streams_.end();)
        {
            if (it->second.used) { ++it; continue; }
            it->second.retire(frames);
            it = streams_.erase(it);
        }
    }

    bool GpuParticles::simulate(Stream &s, ECS::ParticleEmitterComponent &e, RHIDevice *device,
                                FrameAllocator &frames, RHICommandBuffer *cmd, RenderStats &stats)
    {
        auto &g = e.gpu;
        if (g.discard_previous)
        {
            s.count = 0;
            g.discard_previous = false;
        }
        if (!e.alive_count)
        {
            g.steps.clear();
            g.births.clear();
            s.count = 0;
            return true;
        }
        const uint32_t count = s.count + uint32_t(g.births.size());
        if (count < e.alive_count || e.alive_count > g.capacity) return false;
        if (g.steps.empty() && g.births.empty()) return s.count == e.alive_count;
        if (!initialize(device)) return false;

        if (!s.state[0])
        {
            s.slots.resize(frames.slotCount());
            BufferDesc desc;
            desc.name = "particles.live";
            desc.usage = uint32_t(BufferUsageFlagBits::Storage) | uint32_t(BufferUsageFlagBits::Vertex) |
                         uint32_t(BufferUsageFlagBits::TransferSrc);
            desc.memory_usage = MemoryUsage::GpuOnly;
            desc.size = uint64_t(g.capacity) * 80;
            for (auto &buffer : s.state)
            {
                buffer = device->createBuffer(desc);
                if (!buffer) return false;
            }
        }

        Commands header{};
        header.previous = s.count;
        header.births = uint32_t(g.births.size());
        header.steps = uint32_t(g.steps.size());
        header.survivors = e.alive_count;
        header.colors = uint32_t(e.color_gradient.size());
        header.sizes = uint32_t(e.size_curve.size());
        header.velocities = uint32_t(e.velocity_curve.size());
        if (header.colors > 8 || header.sizes > 8 || header.velocities > 8) return false;
        header.settings.x = e.base_size;
        for (uint32_t i = 0; i < header.colors; ++i)
        {
            header.gradient[i] = GpuVec4::from(e.color_gradient[i].color);
            header.curves[i].x = e.color_gradient[i].time;
        }
        for (uint32_t i = 0; i < header.sizes; ++i)
        {
            header.curves[i].y = e.size_curve[i].time;
            header.curves[i].z = e.size_curve[i].size;
        }
        for (uint32_t i = 0; i < header.velocities; ++i)
        {
            header.speeds[i].x = e.velocity_curve[i].time;
            header.speeds[i].y = e.velocity_curve[i].size;
        }

        const size_t step_bytes = g.steps.size() * sizeof(ECS::ParticleForces);
        const size_t birth_bytes = g.births.size() * sizeof(ECS::ParticleBirth);
        const size_t bytes = sizeof(header) + step_bytes + birth_bytes;
        auto &slot = s.slots[frames.slot()];
        if (!slot.commands || slot.commands->size() < bytes)
        {
            slot.retire(frames);
            BufferDesc desc;
            desc.name = "particles.commands";
            desc.usage = uint32_t(BufferUsageFlagBits::Storage) | uint32_t(BufferUsageFlagBits::TransferDst);
            desc.memory_usage = MemoryUsage::CpuToGpu;
            desc.size = 1024;
            while (desc.size < bytes) desc.size *= 2;
            slot.commands = device->createBuffer(desc);
            desc.name = "particles.counter";
            desc.size = 16;
            slot.counter = device->createBuffer(desc);
            if (!slot.commands || !slot.counter) return false;
        }
        auto &set = slot.sets[s.current];
        auto *input = s.state[s.current], *output = s.state[s.current ^ 1];
        if (!set)
        {
            set = device->createDescriptorSet(layout_, 0);
            if (!set) return false;
            DescriptorBufferInfo info[] = {{slot.commands, 0, slot.commands->size()}, {input, 0, input->size()},
                                           {output, 0, output->size()}, {slot.counter, 0, slot.counter->size()}};
            WriteDescriptorSet writes[4]{};
            for (uint32_t i = 0; i < 4; ++i)
            {
                writes[i].binding = i;
                writes[i].type = ResourceType::StorageBuffer;
                writes[i].buffer_info = &info[i];
            }
            set->write(writes, 4);
        }

        thread_local std::vector<uint8_t> packed;
        packed.resize(bytes);
        std::memcpy(packed.data(), &header, sizeof(header));
        auto *dst = packed.data() + sizeof(header);
        if (step_bytes) std::memcpy(dst, g.steps.data(), step_bytes);
        if (birth_bytes) std::memcpy(dst + step_bytes, g.births.data(), birth_bytes);
        device->writeBuffer(slot.commands, packed.data(), bytes, 0);
        const uint32_t zero = 0;
        if (count != e.alive_count) device->writeBuffer(slot.counter, &zero, sizeof(zero), 0);

        // Previous dispatch reads the stream being reused, while all views
        // may still have vertex fetches in flight from its last draw.
        cmd->bufferBarrier(output, BufferAccess::VertexAttributeRead, BufferAccess::ShaderWrite);
        cmd->bufferBarrier(output, BufferAccess::ShaderRead, BufferAccess::ShaderWrite);
        cmd->bindPipeline(pipeline_);
        cmd->bindDescriptorSets(pipeline_, &set, 1, nullptr, 0);
        cmd->dispatch((count + 63) / 64, 1, 1);
        cmd->bufferBarrier(output, BufferAccess::ShaderWrite, BufferAccess::ShaderRead);
        cmd->bufferBarrier(output, BufferAccess::ShaderWrite, BufferAccess::VertexAttributeRead);
        s.current ^= 1;
        s.count = e.alive_count;
        g.steps.clear();
        g.births.clear();
        ++stats.particle_dispatches;
        stats.particle_upload_bytes += bytes + (count != e.alive_count ? sizeof(zero) : 0);
        return true;
    }
}
