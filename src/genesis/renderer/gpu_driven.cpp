/*
 * Genesis Render - P1-5 GPU Driven indirect rendering and GPU frustum culling.
 */
#include "renderer/gpu_driven.hpp"
#include "renderer/render_internal.hpp"
#include "foundation_layer/genesis_log.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>

namespace Genesis
{
    namespace Render
    {
        namespace
        {
            struct BatchKey
            {
                GpuMesh *mesh = nullptr;
                Material *material = nullptr;
                bool operator==(const BatchKey &o) const { return mesh == o.mesh && material == o.material; }
            };

            struct BatchKeyHash
            {
                size_t operator()(const BatchKey &k) const
                {
                    const uint64_t a = (uint64_t)(uintptr_t)k.mesh;
                    const uint64_t b = (uint64_t)(uintptr_t)k.material;
                    return (size_t)(a ^ (b * 0x9e3779b97f4a7c15ull + 0x9e3779b9ull + (a << 6) + (a >> 2)));
                }
            };

            uint32_t nextPow2(uint32_t v, uint32_t min_v)
            {
                uint32_t cap = std::max(min_v, 1u);
                while (cap < v && cap < (1u << 28)) cap <<= 1u;
                return std::max(cap, v);
            }

            struct InstancedPushPC
            {
                uint32_t batch_params[4] = {0, 0, 0, 0};
            };
            static_assert(sizeof(InstancedPushPC) == 16, "InstancedPushPC must be 16 bytes");

            struct ShadowInstancedPushPC
            {
                float shadow_vp[16];
                uint32_t batch_params[4];
            };
            static_assert(sizeof(ShadowInstancedPushPC) == 80, "ShadowInstancedPushPC must be 80 bytes");
        } // namespace

        //==================================================================
        // Pure CPU culling & frustum helpers
        //==================================================================
        bool sphereIntersectsCullVolume(const Math::Frustum &frustum, const Math::Vec3 &center, float radius,
                                        const Math::Vec3 &camera_pos, float max_distance)
        {
            if (radius <= 0.0f) return true;
            if (!frustum.intersectsSphere(center, radius)) return false;
            if (max_distance > 0.0f)
            {
                const Math::Vec3 d = center - camera_pos;
                const float max_d = max_distance + radius;
                if (Math::lengthSquared(d) > max_d * max_d) return false;
            }
            return true;
        }

        void computeFrustumCorners(const Math::Mat4 &inv_view_projection, bool depth_zero_to_one,
                                   Math::Vec3 out_corners[8])
        {
            const float z_near = depth_zero_to_one ? 0.0f : -1.0f;
            const float z_far = 1.0f;
            const float ndc[8][3] = {
                {-1.0f, -1.0f, z_near},
                { 1.0f, -1.0f, z_near},
                { 1.0f,  1.0f, z_near},
                {-1.0f,  1.0f, z_near},
                {-1.0f, -1.0f, z_far},
                { 1.0f, -1.0f, z_far},
                { 1.0f,  1.0f, z_far},
                {-1.0f,  1.0f, z_far},
            };
            for (int i = 0; i < 8; ++i)
            {
                const Math::Vec4 p = inv_view_projection * Math::Vec4(ndc[i][0], ndc[i][1], ndc[i][2], 1.0f);
                const float inv_w = (std::fabs(p.w) > 1e-6f) ? (1.0f / p.w) : 1.0f;
                out_corners[i] = Math::Vec3(p.x * inv_w, p.y * inv_w, p.z * inv_w);
            }
        }

        //==================================================================
        // GpuDrivenPlan::build
        //==================================================================
        bool GpuDrivenPlan::eligible(const RenderItem &it)
        {
            if (!it.mesh || !it.material) return false;
            if (!it.mesh->vertex_buffer || !it.mesh->index_buffer || it.mesh->index_count == 0) return false;
            if (it.material->isTransparent() || it.material->usesPhysicalLayout()) return false;
            if (it.cpu_vertices && it.cpu_vertex_count > 0) return false;
            if (it.vertex_buffer_override != nullptr) return false;
            if (it.mesh->use_animated_vertex_buffer && it.mesh->animated_vertex_buffer) return false;
            return true;
        }

        GpuDrivenPlan GpuDrivenPlan::build(const std::vector<RenderItem> &opaque_items,
                                           uint32_t min_batch_size,
                                           const std::function<bool(const Material &)> &skip_material)
        {
            GpuDrivenPlan plan;
            if (opaque_items.empty()) return plan;
            const uint32_t threshold = std::max(1u, min_batch_size);

            struct Group
            {
                BatchKey key;
                std::vector<size_t> item_indices;
            };
            std::vector<Group> groups;
            std::unordered_map<BatchKey, size_t, BatchKeyHash> key_to_group;
            key_to_group.reserve(64);

            for (size_t i = 0; i < opaque_items.size(); ++i)
            {
                const RenderItem &it = opaque_items[i];
                if (!eligible(it) || (skip_material && skip_material(*it.material)))
                {
                    plan.fallback_items.push_back(it);
                    continue;
                }
                const BatchKey key{it.mesh, it.material};
                auto found = key_to_group.find(key);
                if (found == key_to_group.end())
                {
                    const size_t gid = groups.size();
                    key_to_group.emplace(key, gid);
                    groups.push_back(Group{key, {i}});
                }
                else
                {
                    groups[found->second].item_indices.push_back(i);
                }
            }

            uint32_t running_vis_offset = 0;
            for (const Group &g : groups)
            {
                if (g.item_indices.size() < threshold)
                {
                    for (size_t idx : g.item_indices)
                        plan.fallback_items.push_back(opaque_items[idx]);
                    continue;
                }
                const uint32_t batch_id = (uint32_t)plan.batches.size();
                GpuDrivenBatch b;
                b.mesh = g.key.mesh;
                b.material = g.key.material;
                b.batch_id = batch_id;
                b.first_visible_offset = running_vis_offset;
                b.instance_count = (uint32_t)g.item_indices.size();
                b.index_count = g.key.mesh->index_count;
                b.index_type = g.key.mesh->index_type;
                plan.batches.push_back(b);

                GpuBatchInfo info;
                info.first_visible_offset = running_vis_offset;
                info.max_instances = b.instance_count;
                plan.batch_infos.push_back(info);
                running_vis_offset += b.instance_count;

                for (size_t idx : g.item_indices)
                {
                    const RenderItem &it = opaque_items[idx];
                    GpuInstanceData inst;
                    inst.model = GpuMat4::from(it.model);
                    inst.normal_matrix = GpuMat4::from(it.normal_matrix);
                    if (it.world_bounds.valid)
                    {
                        const Math::Vec3 c = it.world_bounds.center();
                        const Math::Vec3 e = it.world_bounds.extent();
                        const float r = Math::length(e);
                        inst.bounds_sphere = GpuVec4(c.x, c.y, c.z, std::max(r, 1e-4f));
                    }
                    else
                    {
                        inst.bounds_sphere = GpuVec4(0.0f, 0.0f, 0.0f, 0.0f);
                    }
                    inst.batch_id = batch_id;
                    inst.pick_id = it.pick_id;
                    inst.flags = 0;
                    inst.pad = 0;
                    plan.instances.push_back(inst);
                }
            }
            return plan;
        }

        //==================================================================
        // GpuDrivenRenderer
        //==================================================================
        GpuDrivenRenderer::~GpuDrivenRenderer()
        {
            shutdown();
        }

        bool GpuDrivenRenderer::initialize(RHI::RHIDevice *device, FrameAllocator *frames, PipelineCache *pipelines,
                                           RHI::RHIResourceLayout *mesh_layout)
        {
            shutdown();
            if (!device || !frames || !pipelines || !mesh_layout) return false;
            device_ = device;
            frames_ = frames;
            pipelines_ = pipelines;

            const RHI::DeviceInfo &info = device_->info();
            if (!info.supports_indirect_draw)
            {
                GEN_LOG_WARN("[GpuDriven] backend does not expose indirect draw; GPU Driven disabled");
                return false;
            }
            compute_path_ = info.supports_compute;
            const uint32_t slot_count = std::max(1u, frames_->slotCount());
            slots_.resize(slot_count);

            // ---- Build instanced mesh layout (compatible with mesh_layout set 0 & set 1) ----
            RHI::ResourceLayoutDesc mesh_desc;
            mesh_desc.name = compute_path_ ? "mesh.instanced.gpu" : "mesh.instanced.gl";
            for (const RHI::ResourceBinding &b : mesh_layout->desc().bindings)
            {
                if (b.set == 0 || b.set == 1)
                    mesh_desc.bindings.push_back(b);
            }
            if (compute_path_)
            {
                RHI::ResourceBinding b_inst;
                b_inst.set = 2;
                b_inst.binding = 1;
                b_inst.type = RHI::ResourceType::StorageBuffer;
                b_inst.stages = (uint32_t)RHI::ShaderStageFlagBits::Vertex;
                b_inst.name = "GpuInstances";
                b_inst.read_only = true;

                RHI::ResourceBinding b_vis;
                b_vis.set = 2;
                b_vis.binding = 2;
                b_vis.type = RHI::ResourceType::StorageBuffer;
                b_vis.stages = (uint32_t)RHI::ShaderStageFlagBits::Vertex;
                b_vis.name = "GpuVisibleIndices";
                b_vis.read_only = true;

                mesh_desc.bindings.push_back(b_inst);
                mesh_desc.bindings.push_back(b_vis);
                mesh_desc.push_constant_size = sizeof(InstancedPushPC);
                mesh_desc.push_constant_stages = (uint32_t)RHI::ShaderStageFlagBits::Vertex;
            }
            else
            {
                RHI::ResourceBinding b_chunk;
                b_chunk.set = 2;
                b_chunk.binding = 1;
                b_chunk.type = RHI::ResourceType::UniformBufferDynamic;
                b_chunk.stages = (uint32_t)RHI::ShaderStageFlagBits::Vertex;
                b_chunk.name = "GpuInstancedChunk";
                mesh_desc.bindings.push_back(b_chunk);
            }
            mesh_instanced_layout_ = device_->createResourceLayout(mesh_desc);

            // ---- Build instanced shadow depth layout ----
            RHI::ResourceLayoutDesc sh_desc;
            sh_desc.name = compute_path_ ? "shadow.instanced.gpu" : "shadow.instanced.gl";
            sh_desc.push_constant_size = sizeof(ShadowInstancedPushPC);
            sh_desc.push_constant_stages = (uint32_t)RHI::ShaderStageFlagBits::Vertex;
            if (compute_path_)
            {
                RHI::ResourceBinding b_inst;
                b_inst.set = 0;
                b_inst.binding = 0;
                b_inst.type = RHI::ResourceType::StorageBuffer;
                b_inst.stages = (uint32_t)RHI::ShaderStageFlagBits::Vertex;
                b_inst.name = "GpuInstances";
                b_inst.read_only = true;

                RHI::ResourceBinding b_vis;
                b_vis.set = 0;
                b_vis.binding = 1;
                b_vis.type = RHI::ResourceType::StorageBuffer;
                b_vis.stages = (uint32_t)RHI::ShaderStageFlagBits::Vertex;
                b_vis.name = "GpuVisibleIndices";
                b_vis.read_only = true;

                sh_desc.bindings = {b_inst, b_vis};
            }
            else
            {
                RHI::ResourceBinding b_chunk;
                b_chunk.set = 0;
                b_chunk.binding = 0;
                b_chunk.type = RHI::ResourceType::UniformBufferDynamic;
                b_chunk.stages = (uint32_t)RHI::ShaderStageFlagBits::Vertex;
                b_chunk.name = "GpuInstancedChunk";
                sh_desc.bindings = {b_chunk};
            }
            shadow_instanced_layout_ = device_->createResourceLayout(sh_desc);

            if (!mesh_instanced_layout_ || !shadow_instanced_layout_)
            {
                GEN_LOG_ERROR("[GpuDriven] failed to create instanced layouts");
                shutdown();
                return false;
            }

            if (compute_path_)
            {
                // ---- Compute cull layout & pipeline ----
                RHI::ResourceLayoutDesc cull_desc;
                cull_desc.name = "gpu.cull";
                auto mk = [](uint32_t binding, RHI::ResourceType type, const char *name, bool ro) {
                    RHI::ResourceBinding b;
                    b.set = 0;
                    b.binding = binding;
                    b.type = type;
                    b.stages = (uint32_t)RHI::ShaderStageFlagBits::Compute;
                    b.name = name;
                    b.read_only = ro;
                    return b;
                };
                cull_desc.bindings = {
                    mk(0, RHI::ResourceType::UniformBufferDynamic, "GpuCullParams", false),
                    mk(1, RHI::ResourceType::StorageBuffer, "GpuInstances", false),
                    mk(2, RHI::ResourceType::StorageBuffer, "GpuBatches", false),
                    mk(3, RHI::ResourceType::StorageBuffer, "GpuIndirectCommands", false),
                    mk(4, RHI::ResourceType::StorageBuffer, "GpuVisibleIndices", false),
                };
                cull_layout_ = device_->createResourceLayout(cull_desc);
                if (!cull_layout_)
                {
                    GEN_LOG_ERROR("[GpuDriven] failed to create compute cull layout");
                    shutdown();
                    return false;
                }

                RHI::ShaderStageDesc cs;
                if (!detail::fillShaderStage("scene/gpu_cull.comp", device_->backend(),
                                             RHI::ShaderStageFlagBits::Compute, cs))
                {
                    GEN_LOG_ERROR("[GpuDriven] missing compute shader scene/gpu_cull.comp");
                    shutdown();
                    return false;
                }
                RHI::PipelineDesc pd;
                pd.name = "gpu.cull";
                pd.is_compute = true;
                pd.compute_workgroup_x = 64;
                pd.compute_workgroup_y = 1;
                pd.compute_workgroup_z = 1;
                pd.shaders = {cs};
                pd.resource_layout = cull_layout_->desc();
                cull_pipeline_ = device_->createPipeline(pd);
                if (!cull_pipeline_)
                {
                    GEN_LOG_ERROR("[GpuDriven] failed to create compute cull pipeline");
                    shutdown();
                    return false;
                }
            }
            else
            {
                // OpenGL 4.1 fallback: immutable descriptor sets backed by FrameAllocator uniform ring.
                gl_mesh_chunk_set_ = device_->createDescriptorSet(mesh_instanced_layout_, 2);
                gl_shadow_chunk_set_ = device_->createDescriptorSet(shadow_instanced_layout_, 0);
                if (!gl_mesh_chunk_set_ || !gl_shadow_chunk_set_)
                {
                    GEN_LOG_ERROR("[GpuDriven] failed to create OpenGL chunk descriptor sets");
                    shutdown();
                    return false;
                }
                RHI::DescriptorBufferInfo bi;
                bi.buffer = frames_->uniformBuffer();
                bi.offset = 0;
                bi.range = sizeof(GpuInstancedChunkUBO);
                RHI::WriteDescriptorSet wm{};
                wm.binding = 1;
                wm.type = RHI::ResourceType::UniformBufferDynamic;
                wm.buffer_info = &bi;
                gl_mesh_chunk_set_->write(&wm, 1);

                RHI::WriteDescriptorSet ws{};
                ws.binding = 0;
                ws.type = RHI::ResourceType::UniformBufferDynamic;
                ws.buffer_info = &bi;
                gl_shadow_chunk_set_->write(&ws, 1);
            }

            initialized_ = true;
            GEN_LOG_INFO("[GpuDriven] initialized (%s, slots=%u)", pathName(), slot_count);
            return true;
        }

        void GpuDrivenRenderer::releaseSlot(FlightSlot &s, bool defer)
        {
            auto dropBuf = [&](RHI::RHIBuffer *&b) {
                if (!b) return;
                if (defer && frames_) frames_->release(b);
                else if (device_) device_->destroyBuffer(b);
                b = nullptr;
            };
            auto dropSet = [&](RHI::RHIDescriptorSet *&ds) {
                if (!ds) return;
                if (defer && frames_) frames_->release(ds);
                else if (device_) device_->destroyDescriptorSet(ds);
                ds = nullptr;
            };
            dropSet(s.cull_set);
            dropSet(s.mesh_draw_set);
            dropSet(s.shadow_draw_set);
            dropBuf(s.params_buf);
            dropBuf(s.instance_buf);
            dropBuf(s.batch_buf);
            dropBuf(s.indirect_buf);
            dropBuf(s.visible_buf);
            s.instance_capacity = 0;
            s.batch_capacity = 0;
            s.gl_indirect_capacity = 0;
        }

        void GpuDrivenRenderer::shutdown()
        {
            if (device_)
            {
                for (FlightSlot &s : slots_) releaseSlot(s, false);
                if (gl_mesh_chunk_set_) device_->destroyDescriptorSet(gl_mesh_chunk_set_);
                if (gl_shadow_chunk_set_) device_->destroyDescriptorSet(gl_shadow_chunk_set_);
                if (cull_pipeline_) device_->destroyPipeline(cull_pipeline_);
                if (cull_layout_) device_->destroyResourceLayout(cull_layout_);
                if (mesh_instanced_layout_) device_->destroyResourceLayout(mesh_instanced_layout_);
                if (shadow_instanced_layout_) device_->destroyResourceLayout(shadow_instanced_layout_);
            }
            slots_.clear();
            gl_mesh_chunk_set_ = nullptr;
            gl_shadow_chunk_set_ = nullptr;
            cull_pipeline_ = nullptr;
            cull_layout_ = nullptr;
            mesh_instanced_layout_ = nullptr;
            shadow_instanced_layout_ = nullptr;
            device_ = nullptr;
            frames_ = nullptr;
            pipelines_ = nullptr;
            initialized_ = false;
            compute_path_ = false;
            active_slot_ = 0;
            next_view_slot_ = 0;
            gl_indirect_cursor_ = 0;
            pending_count_ = flushed_views_ = 0;
            queue_stats_ = {};
        }

        void GpuDrivenRenderer::beginFrame(uint32_t slot, bool request_async)
        {
            if (slots_.empty()) return;
            request_async_ = request_async;
            active_slot_ = slot % (uint32_t)slots_.size();
            next_view_slot_ = 0;
            gl_indirect_cursor_ = 0;
            pending_count_ = flushed_views_ = 0;
            queue_stats_ = {};
        }

        bool GpuDrivenRenderer::ensureComputeCapacity(FlightSlot &s, uint32_t instances, uint32_t batches)
        {
            if (s.instance_capacity >= instances && s.batch_capacity >= batches &&
                s.params_buf && s.instance_buf && s.batch_buf && s.indirect_buf && s.visible_buf &&
                s.cull_set && s.mesh_draw_set && s.shadow_draw_set)
                return true;

            const uint32_t new_inst_cap = nextPow2(instances, std::max(256u, s.instance_capacity));
            // Editor and game views may overlap in flight. A non-coherent
            // flush of the next view must not touch the previous view's atom.
            const auto &info = device_->info();
            const auto atom = info.non_coherent_atom_size;
            // An indirect command is five words, and Vulkan atom sizes are powers of two.
            const uint32_t min_batch_cap = std::max(32u, uint32_t(atom / sizeof(uint32_t)));
            const uint32_t new_batch_cap = nextPow2(batches, std::max(min_batch_cap, s.batch_capacity));
            releaseSlot(s, true);

            // Keep the general-purpose frame uniform ring graphics-exclusive.
            s.params_stride = uint32_t(RHI::alignUp(sizeof(GpuCullParamsUBO),
                std::max(info.min_uniform_buffer_offset_alignment, atom)));
            RHI::BufferDesc params;
            params.name = "gpu_driven.cull_params";
            params.size = uint64_t(s.params_stride) * kGpuDrivenMaxViewsPerFrame;
            params.usage = uint32_t(RHI::BufferUsageFlagBits::Uniform) | uint32_t(RHI::BufferUsageFlagBits::TransferDst);
            params.memory_usage = RHI::MemoryUsage::CpuToGpu;
            params.allow_async_compute = true;
            s.params_buf = device_->createBuffer(params);

            RHI::BufferDesc inst_d;
            inst_d.size = (uint64_t)new_inst_cap * sizeof(GpuInstanceData);
            inst_d.usage = (uint32_t)RHI::BufferUsageFlagBits::Storage |
                           (uint32_t)RHI::BufferUsageFlagBits::TransferDst;
            inst_d.memory_usage = RHI::MemoryUsage::CpuToGpu;
            inst_d.allow_async_compute = true;
            inst_d.name = "gpu_driven.instances";
            s.instance_buf = device_->createBuffer(inst_d);

            RHI::BufferDesc batch_d;
            batch_d.size = (uint64_t)new_batch_cap * sizeof(GpuBatchInfo);
            batch_d.usage = (uint32_t)RHI::BufferUsageFlagBits::Storage |
                            (uint32_t)RHI::BufferUsageFlagBits::TransferDst;
            batch_d.memory_usage = RHI::MemoryUsage::CpuToGpu;
            batch_d.allow_async_compute = true;
            batch_d.name = "gpu_driven.batches";
            s.batch_buf = device_->createBuffer(batch_d);

            RHI::BufferDesc ind_d;
            ind_d.size = (uint64_t)new_batch_cap * kGpuDrivenMaxViewsPerFrame * sizeof(RHI::DrawIndexedIndirectCommand);
            ind_d.usage = (uint32_t)RHI::BufferUsageFlagBits::Storage |
                          (uint32_t)RHI::BufferUsageFlagBits::Indirect |
                          (uint32_t)RHI::BufferUsageFlagBits::TransferDst |
                          (uint32_t)RHI::BufferUsageFlagBits::TransferSrc;
            ind_d.memory_usage = RHI::MemoryUsage::CpuToGpu;
            ind_d.allow_async_compute = true;
            ind_d.name = "gpu_driven.indirect";
            s.indirect_buf = device_->createBuffer(ind_d);

            RHI::BufferDesc vis_d;
            vis_d.size = (uint64_t)new_inst_cap * kGpuDrivenMaxViewsPerFrame * sizeof(uint32_t);
            vis_d.usage = (uint32_t)RHI::BufferUsageFlagBits::Storage |
                          (uint32_t)RHI::BufferUsageFlagBits::TransferDst |
                          (uint32_t)RHI::BufferUsageFlagBits::TransferSrc;
            vis_d.memory_usage = RHI::MemoryUsage::GpuOnly;
            vis_d.allow_async_compute = true;
            vis_d.name = "gpu_driven.visible";
            s.visible_buf = device_->createBuffer(vis_d);

            s.cull_set = device_->createDescriptorSet(cull_layout_, 0);
            s.mesh_draw_set = device_->createDescriptorSet(mesh_instanced_layout_, 2);
            s.shadow_draw_set = device_->createDescriptorSet(shadow_instanced_layout_, 0);

            if (!s.params_buf || !s.instance_buf || !s.batch_buf || !s.indirect_buf || !s.visible_buf ||
                !s.cull_set || !s.mesh_draw_set || !s.shadow_draw_set)
            {
                releaseSlot(s, true);
                return false;
            }

            RHI::DescriptorBufferInfo bi_params{s.params_buf, 0, sizeof(GpuCullParamsUBO)};
            RHI::DescriptorBufferInfo bi_inst{s.instance_buf, 0, s.instance_buf->size()};
            RHI::DescriptorBufferInfo bi_batch{s.batch_buf, 0, s.batch_buf->size()};
            RHI::DescriptorBufferInfo bi_ind{s.indirect_buf, 0, s.indirect_buf->size()};
            RHI::DescriptorBufferInfo bi_vis{s.visible_buf, 0, s.visible_buf->size()};

            RHI::WriteDescriptorSet cull_w[5]{};
            cull_w[0].binding = 0; cull_w[0].type = RHI::ResourceType::UniformBufferDynamic; cull_w[0].buffer_info = &bi_params;
            cull_w[1].binding = 1; cull_w[1].type = RHI::ResourceType::StorageBuffer; cull_w[1].buffer_info = &bi_inst;
            cull_w[2].binding = 2; cull_w[2].type = RHI::ResourceType::StorageBuffer; cull_w[2].buffer_info = &bi_batch;
            cull_w[3].binding = 3; cull_w[3].type = RHI::ResourceType::StorageBuffer; cull_w[3].buffer_info = &bi_ind;
            cull_w[4].binding = 4; cull_w[4].type = RHI::ResourceType::StorageBuffer; cull_w[4].buffer_info = &bi_vis;
            s.cull_set->write(cull_w, 5);

            RHI::WriteDescriptorSet mesh_w[2]{};
            mesh_w[0].binding = 1; mesh_w[0].type = RHI::ResourceType::StorageBuffer; mesh_w[0].buffer_info = &bi_inst;
            mesh_w[1].binding = 2; mesh_w[1].type = RHI::ResourceType::StorageBuffer; mesh_w[1].buffer_info = &bi_vis;
            s.mesh_draw_set->write(mesh_w, 2);

            RHI::WriteDescriptorSet sh_w[2]{};
            sh_w[0].binding = 0; sh_w[0].type = RHI::ResourceType::StorageBuffer; sh_w[0].buffer_info = &bi_inst;
            sh_w[1].binding = 1; sh_w[1].type = RHI::ResourceType::StorageBuffer; sh_w[1].buffer_info = &bi_vis;
            s.shadow_draw_set->write(sh_w, 2);

            s.instance_capacity = new_inst_cap;
            s.batch_capacity = new_batch_cap;
            return true;
        }

        bool GpuDrivenRenderer::ensureGlIndirectCapacity(FlightSlot &s, uint32_t needed_cmds)
        {
            if (s.gl_indirect_capacity >= needed_cmds && s.indirect_buf) return true;
            const uint32_t new_cap = nextPow2(needed_cmds, std::max(128u, s.gl_indirect_capacity));
            if (s.indirect_buf)
            {
                frames_->release(s.indirect_buf);
                s.indirect_buf = nullptr;
            }
            RHI::BufferDesc d;
            d.size = (uint64_t)new_cap * sizeof(RHI::DrawIndexedIndirectCommand);
            d.usage = (uint32_t)RHI::BufferUsageFlagBits::Indirect |
                      (uint32_t)RHI::BufferUsageFlagBits::TransferDst;
            d.memory_usage = RHI::MemoryUsage::CpuToGpu;
            d.name = "gpu_driven.gl_indirect";
            s.indirect_buf = device_->createBuffer(d);
            if (!s.indirect_buf)
            {
                s.gl_indirect_capacity = 0;
                return false;
            }
            s.gl_indirect_capacity = new_cap;
            return true;
        }

        bool GpuDrivenRenderer::uploadPlan(const GpuDrivenPlan &plan)
        {
            if (!initialized_ || !plan.hasBatches() || slots_.empty()) return false;
            if (!compute_path_) return true; // GL fallback uploads culled chunks per view.
            FlightSlot &s = slots_[active_slot_];
            if (!ensureComputeCapacity(s, (uint32_t)plan.instances.size(), (uint32_t)plan.batches.size()))
                return false;
            device_->writeBuffer(s.instance_buf, plan.instances.data(),
                                 plan.instances.size() * sizeof(GpuInstanceData), 0);
            device_->writeBuffer(s.batch_buf, plan.batch_infos.data(),
                                 plan.batch_infos.size() * sizeof(GpuBatchInfo), 0);
            return true;
        }

        GpuCullViewResult GpuDrivenRenderer::cullView(RHI::RHICommandBuffer *cmd, const GpuDrivenPlan &plan,
                                                      const Math::Frustum &frustum, const Math::Vec3 &camera_pos,
                                                      bool cull_enabled, float max_distance)
        {
            GpuCullViewResult res;
            if (!initialized_ || !cmd || !plan.hasBatches() || slots_.empty()) return res;
            if (next_view_slot_ >= kGpuDrivenMaxViewsPerFrame) return res;

            FlightSlot &s = slots_[active_slot_];
            const uint32_t view_slot = next_view_slot_++;
            res.view_slot = view_slot;
            res.submitted_instances = (uint32_t)plan.instances.size();

            if (compute_path_)
            {
                const uint32_t inst_count = (uint32_t)plan.instances.size();
                const uint32_t batch_count = (uint32_t)plan.batches.size();
                if (s.instance_capacity < inst_count || s.batch_capacity < batch_count || !s.indirect_buf)
                    return res;

                const uint32_t cmd_base = view_slot * s.batch_capacity;
                const uint32_t vis_base = view_slot * s.instance_capacity;
                res.cmd_base_index = cmd_base;
                res.vis_base_index = vis_base;
                res.compute_path = true;

                // Initialize DrawIndexedIndirectCommand templates with instance_count = 0.
                std::vector<RHI::DrawIndexedIndirectCommand> init_cmds(batch_count);
                for (uint32_t b = 0; b < batch_count; ++b)
                {
                    init_cmds[b].index_count = plan.batches[b].index_count;
                    init_cmds[b].instance_count = 0;
                    init_cmds[b].first_index = 0;
                    init_cmds[b].vertex_offset = 0;
                    init_cmds[b].first_instance = 0;
                }
                device_->writeBuffer(s.indirect_buf, init_cmds.data(),
                                     init_cmds.size() * sizeof(RHI::DrawIndexedIndirectCommand),
                                     (uint64_t)cmd_base * sizeof(RHI::DrawIndexedIndirectCommand));

                GpuCullParamsUBO params{};
                for (int i = 0; i < 6; ++i)
                    params.planes[i] = GpuVec4(frustum.planes[i].x, frustum.planes[i].y,
                                               frustum.planes[i].z, frustum.planes[i].w);
                params.counts[0] = inst_count;
                params.counts[1] = batch_count;
                params.counts[2] = cull_enabled ? 1u : 0u;
                params.counts[3] = cmd_base;
                params.offsets[0] = vis_base;
                params.camera_max_dist = GpuVec4(camera_pos.x, camera_pos.y, camera_pos.z,
                                                 cull_enabled ? max_distance : 0.0f);
                const uint32_t params_offset = view_slot * s.params_stride;
                device_->writeBuffer(s.params_buf, &params, sizeof(params), params_offset);

                const Dispatch dispatch{params_offset, (inst_count + 63u) / 64u};
                if (request_async_ && device_->info().supports_async_compute)
                    pending_[pending_count_++] = dispatch;
                else
                    recordCull(cmd, dispatch);
                ++queue_stats_.dispatches;

                // Mirror visibility stats on CPU (non-stalling; GPU render uses atomic results).
                uint32_t visible = 0;
                uint32_t visible_tris = 0;
                if (!cull_enabled)
                {
                    visible = inst_count;
                    for (const GpuDrivenBatch &b : plan.batches)
                        visible_tris += b.instance_count * (b.index_count / 3u);
                }
                else
                {
                    for (const GpuInstanceData &inst : plan.instances)
                    {
                        const Math::Vec3 c(inst.bounds_sphere.x, inst.bounds_sphere.y, inst.bounds_sphere.z);
                        if (sphereIntersectsCullVolume(frustum, c, inst.bounds_sphere.w, camera_pos, max_distance))
                        {
                            ++visible;
                            if (inst.batch_id < batch_count)
                                visible_tris += plan.batches[inst.batch_id].index_count / 3u;
                        }
                    }
                }
                res.visible_instances = visible;
                res.culled_instances = inst_count - visible;
                res.visible_triangles = visible_tris;
                res.indirect_draws = batch_count;
                res.valid = true;
                return res;
            }

            // ---- OpenGL 4.1 compatibility fallback: CPU cull + 128-inst UBO chunks + glDrawElementsIndirect ----
            const uint32_t batch_count = (uint32_t)plan.batches.size();
            std::vector<std::vector<uint32_t>> per_batch_visible(batch_count);
            uint32_t total_visible = 0;
            uint32_t total_tris = 0;
            for (uint32_t i = 0; i < (uint32_t)plan.instances.size(); ++i)
            {
                const GpuInstanceData &inst = plan.instances[i];
                if (inst.batch_id >= batch_count) continue;
                bool vis = true;
                if (cull_enabled && inst.bounds_sphere.w > 0.0f)
                {
                    const Math::Vec3 c(inst.bounds_sphere.x, inst.bounds_sphere.y, inst.bounds_sphere.z);
                    vis = sphereIntersectsCullVolume(frustum, c, inst.bounds_sphere.w, camera_pos, max_distance);
                }
                if (vis)
                {
                    per_batch_visible[inst.batch_id].push_back(i);
                    ++total_visible;
                    total_tris += plan.batches[inst.batch_id].index_count / 3u;
                }
            }

            uint32_t chunk_total = 0;
            for (uint32_t b = 0; b < batch_count; ++b)
                chunk_total += ((uint32_t)per_batch_visible[b].size() + kGpuDrivenGlChunkCapacity - 1u) /
                               kGpuDrivenGlChunkCapacity;

            if (chunk_total > 0)
            {
                if (!ensureGlIndirectCapacity(s, gl_indirect_cursor_ + chunk_total))
                    return res;
                std::vector<RHI::DrawIndexedIndirectCommand> cmds;
                cmds.reserve(chunk_total);
                const uint32_t base_cursor = gl_indirect_cursor_;

                for (uint32_t b = 0; b < batch_count; ++b)
                {
                    const auto &vis_list = per_batch_visible[b];
                    for (size_t start = 0; start < vis_list.size(); start += kGpuDrivenGlChunkCapacity)
                    {
                        const uint32_t count = (uint32_t)std::min<size_t>(kGpuDrivenGlChunkCapacity, vis_list.size() - start);
                        GpuInstancedChunkUBO chunk{};
                        for (uint32_t k = 0; k < count; ++k)
                        {
                            const GpuInstanceData &inst = plan.instances[vis_list[start + k]];
                            chunk.items[k].model = inst.model;
                            chunk.items[k].normal_matrix = inst.normal_matrix;
                        }
                        const uint32_t ubo_off = frames_->pushUniform(chunk);

                        RHI::DrawIndexedIndirectCommand cmd_entry{};
                        cmd_entry.index_count = plan.batches[b].index_count;
                        cmd_entry.instance_count = count;
                        cmd_entry.first_index = 0;
                        cmd_entry.vertex_offset = 0;
                        cmd_entry.first_instance = 0;

                        const uint64_t ind_off = (uint64_t)(gl_indirect_cursor_++) * sizeof(RHI::DrawIndexedIndirectCommand);
                        cmds.push_back(cmd_entry);
                        res.gl_chunks.push_back(GpuCullViewResult::GlChunk{b, ubo_off, ind_off, count});
                    }
                }
                device_->writeBuffer(s.indirect_buf, cmds.data(),
                                     cmds.size() * sizeof(RHI::DrawIndexedIndirectCommand),
                                     (uint64_t)base_cursor * sizeof(RHI::DrawIndexedIndirectCommand));
            }

            res.compute_path = false;
            res.visible_instances = total_visible;
            res.culled_instances = res.submitted_instances - total_visible;
            res.visible_triangles = total_tris;
            res.indirect_draws = (uint32_t)res.gl_chunks.size();
            res.valid = true;
            return res;
        }

        void GpuDrivenRenderer::recordCull(RHI::RHICommandBuffer *cmd, const Dispatch &dispatch)
        {
            cmd->bindPipeline(cull_pipeline_);
            cmd->bindDescriptorSets(cull_pipeline_, &slots_[active_slot_].cull_set, 1, &dispatch.offset, 1);
            cmd->dispatch(dispatch.groups, 1, 1);
        }

        void GpuDrivenRenderer::insertPostCullBarriers(RHI::RHICommandBuffer *cmd)
        {
            if (!initialized_ || !cmd || slots_.empty() || next_view_slot_ == flushed_views_) return;
            flushed_views_ = next_view_slot_;
            auto &q = queue_stats_;
            if (!compute_path_)
            {
                q.cpu_views = flushed_views_;
                q.path = "cpu_cull";
                q.reason = "Compute unavailable. CPU prepares indirect draws.";
                return;
            }
            const auto route = RHI::computeQueues(device_->info());
            // All views read the same immutable instance table and write disjoint
            // slices. Submit once after the last template/parameter upload.
            if (pending_count_)
            {
                const bool submitted = cmd->trySubmitIndependentCompute(
                    [](RHI::RHICommandBuffer *producer, void *context) {
                        auto &self = *static_cast<GpuDrivenRenderer *>(context);
                        for (uint32_t i = 0; i < self.pending_count_; ++i)
                            self.recordCull(producer, self.pending_[i]);
                        return true;
                    }, this, RHI::RHICommandBuffer::ComputeConsumer::IndirectAndVertex);
                if (submitted)
                {
                    ++q.submissions;
                    q.async_dispatches += pending_count_;
                    pending_count_ = 0;
                    q.path = q.async_dispatches == q.dispatches ? route.path : "mixed";
                    q.reason = q.async_dispatches == q.dispatches ? "GPU waits before reading indirect commands and visible indices." :
                        "Some view batches ran inline.";
                    return;
                }
                // No queue work accepted. Replay exactly once on graphics.
                for (uint32_t i = 0; i < pending_count_; ++i) recordCull(cmd, pending_[i]);
                pending_count_ = 0;
            }
            q.path = q.submissions ? "mixed" : "graphics";
            q.reason = !request_async_ ? "Async compute disabled." :
                !device_->info().supports_async_compute ? route.reason : "Queue submission unavailable. Recorded inline.";
            FlightSlot &s = slots_[active_slot_];
            cmd->bufferBarrier(s.indirect_buf, RHI::BufferAccess::ShaderWrite, RHI::BufferAccess::IndirectCommandRead);
            cmd->bufferBarrier(s.visible_buf, RHI::BufferAccess::ShaderWrite, RHI::BufferAccess::ShaderRead);
        }

        PipelineKey GpuDrivenRenderer::opaqueKey(const Material &m, bool wireframe, RHI::PixelFormat color_format,
                                                 RHI::PixelFormat depth_format, bool compact) const
        {
            PipelineKey key;
            key.vertex_shader = "scene/pbr_mesh_instanced.vert";
            key.fragment_shader = m.opaqueFragment(ShadingMode::CookTorrance, compact);
            key.layout = &mesh_instanced_layout_->desc();
            key.vertex_layout = VertexLayoutKind::Mesh;
            key.cull = m.rhiCull();
            key.polygon = wireframe ? RHI::PolygonMode::Line : RHI::PolygonMode::Fill;
            key.depth_test = m.depth_test;
            key.depth_write = m.depth_write;
            key.blend = BlendPreset::Opaque;
            key.color_format = color_format;
            key.depth_format = depth_format;
            return key;
        }

        PipelineKey GpuDrivenRenderer::shadowKey(RHI::PixelFormat color_format, RHI::PixelFormat depth_format) const
        {
            PipelineKey key;
            key.vertex_shader = "scene/shadow_depth_instanced.vert";
            key.fragment_shader = "scene/shadow_depth.frag";
            key.layout = &shadow_instanced_layout_->desc();
            key.vertex_layout = VertexLayoutKind::MeshPositionOnly;
            key.cull = RHI::CullMode::Back;
            key.depth_test = true;
            key.depth_write = true;
            key.blend = BlendPreset::Opaque;
            key.color_format = color_format;
            key.depth_format = depth_format;
            return key;
        }

        uint32_t GpuDrivenRenderer::drawOpaqueBatches(RHI::RHICommandBuffer *cmd, const GpuDrivenPlan &plan,
                                                      const GpuCullViewResult &view, RenderScene &scene,
                                                      RHI::RHIDescriptorSet *scene_set,
                                                      uint32_t view_offset, uint32_t lights_offset, uint32_t env_offset,
                                                      const std::function<uint32_t(Material &)> &material_offset_fn,
                                                      RHI::PixelFormat color_format, RHI::PixelFormat depth_format,
                                                      bool wireframe, uint32_t &triangles_out, bool compact)
        {
            triangles_out = 0;
            if (!initialized_ || !cmd || !view.valid || !plan.hasBatches() || slots_.empty()) return 0;
            FlightSlot &s = slots_[active_slot_];
            if (!s.indirect_buf) return 0;

            auto getPipe = [&](const Material &m) -> RHI::RHIPipeline * {
                const auto key = opaqueKey(m, wireframe, color_format, depth_format, compact);
                return pipelines_->get(key, "pbr-instanced");
            };

            uint32_t draws = 0;
            if (compute_path_)
            {
                RHI::RHIPipeline *bound_pipe = nullptr;
                RHI::RHIBuffer *bound_vb = nullptr;
                RHI::RHIBuffer *bound_ib = nullptr;
                for (const GpuDrivenBatch &b : plan.batches)
                {
                    if (!b.mesh || !b.material) continue;
                    if (!scene.prepareMaterial(*b.material)) continue;
                    RHI::RHIPipeline *pipe = getPipe(*b.material);
                    if (!pipe) continue;
                    const uint32_t mat_offset = material_offset_fn(*b.material);
                    if (bound_pipe != pipe) { cmd->bindPipeline(pipe); bound_pipe = pipe; }
                    if (bound_vb != b.mesh->vertex_buffer) { cmd->bindVertexBuffer(b.mesh->vertex_buffer, 0); bound_vb = b.mesh->vertex_buffer; }
                    if (bound_ib != b.mesh->index_buffer) { cmd->bindIndexBuffer(b.mesh->index_buffer, b.index_type, 0); bound_ib = b.mesh->index_buffer; }
                    RHI::RHIDescriptorSet *sets[3] = {scene_set, b.material->descriptor_set, s.mesh_draw_set};
                    const uint32_t offsets[4] = {view_offset, lights_offset, env_offset, mat_offset};
                    cmd->bindDescriptorSets(pipe, sets, 3, offsets, 4);
                    InstancedPushPC pc;
                    pc.batch_params[0] = view.vis_base_index + b.first_visible_offset;
                    pc.batch_params[1] = wireframe ? 1u : 0u;
                    pc.batch_params[2] = b.batch_id;
                    pc.batch_params[3] = 0u;
                    cmd->setPushConstants(&pc, sizeof(pc));
                    const uint64_t cmd_off = (uint64_t)(view.cmd_base_index + b.batch_id) *
                                             sizeof(RHI::DrawIndexedIndirectCommand);
                    cmd->drawIndexedIndirect(s.indirect_buf, cmd_off, 1, sizeof(RHI::DrawIndexedIndirectCommand));
                    ++draws;
                }
                triangles_out = view.visible_triangles;
                return draws;
            }

            // OpenGL 4.1 fallback: draw compacted 128-instance UBO chunks via glDrawElementsIndirect.
            RHI::RHIPipeline *bound_pipe = nullptr;
            RHI::RHIBuffer *bound_vb = nullptr;
            RHI::RHIBuffer *bound_ib = nullptr;
            for (const GpuCullViewResult::GlChunk &ch : view.gl_chunks)
            {
                if (ch.batch_id >= plan.batches.size() || ch.instance_count == 0) continue;
                const GpuDrivenBatch &b = plan.batches[ch.batch_id];
                if (!b.mesh || !b.material) continue;
                if (!scene.prepareMaterial(*b.material)) continue;
                RHI::RHIPipeline *pipe = getPipe(*b.material);
                if (!pipe) continue;
                const uint32_t mat_offset = material_offset_fn(*b.material);
                if (bound_pipe != pipe) { cmd->bindPipeline(pipe); bound_pipe = pipe; }
                if (bound_vb != b.mesh->vertex_buffer) { cmd->bindVertexBuffer(b.mesh->vertex_buffer, 0); bound_vb = b.mesh->vertex_buffer; }
                if (bound_ib != b.mesh->index_buffer) { cmd->bindIndexBuffer(b.mesh->index_buffer, b.index_type, 0); bound_ib = b.mesh->index_buffer; }
                RHI::RHIDescriptorSet *sets[3] = {scene_set, b.material->descriptor_set, gl_mesh_chunk_set_};
                const uint32_t offsets[5] = {view_offset, lights_offset, env_offset, mat_offset, ch.ubo_offset};
                cmd->bindDescriptorSets(pipe, sets, 3, offsets, 5);
                cmd->drawIndexedIndirect(s.indirect_buf, ch.indirect_offset, 1, sizeof(RHI::DrawIndexedIndirectCommand));
                ++draws;
                triangles_out += ch.instance_count * (b.index_count / 3u);
            }
            return draws;
        }

        uint32_t GpuDrivenRenderer::drawShadowBatches(RHI::RHICommandBuffer *cmd, const GpuDrivenPlan &plan,
                                                       const GpuCullViewResult &view, const Math::Mat4 &light_vp,
                                                       RHI::PixelFormat color_format, RHI::PixelFormat depth_format)
        {
            if (!initialized_ || !cmd || !view.valid || !plan.hasBatches() || slots_.empty()) return 0;
            FlightSlot &s = slots_[active_slot_];
            if (!s.indirect_buf) return 0;

            const auto key = shadowKey(color_format, depth_format);
            RHI::RHIPipeline *pipe = pipelines_->get(key, "shadow-instanced");
            if (!pipe) return 0;

            cmd->bindPipeline(pipe);
            ShadowInstancedPushPC pc{};
            std::memcpy(pc.shadow_vp, light_vp.m, sizeof(pc.shadow_vp));

            uint32_t draws = 0;
            if (compute_path_)
            {
                cmd->bindDescriptorSets(pipe, &s.shadow_draw_set, 1, nullptr, 0);
                RHI::RHIBuffer *bound_vb = nullptr;
                RHI::RHIBuffer *bound_ib = nullptr;
                for (const GpuDrivenBatch &b : plan.batches)
                {
                    if (!b.mesh) continue;
                    if (bound_vb != b.mesh->vertex_buffer) { cmd->bindVertexBuffer(b.mesh->vertex_buffer, 0); bound_vb = b.mesh->vertex_buffer; }
                    if (bound_ib != b.mesh->index_buffer) { cmd->bindIndexBuffer(b.mesh->index_buffer, b.index_type, 0); bound_ib = b.mesh->index_buffer; }
                    pc.batch_params[0] = view.vis_base_index + b.first_visible_offset;
                    pc.batch_params[1] = 0;
                    pc.batch_params[2] = b.batch_id;
                    pc.batch_params[3] = 0;
                    cmd->setPushConstants(&pc, sizeof(pc));
                    const uint64_t cmd_off = (uint64_t)(view.cmd_base_index + b.batch_id) *
                                             sizeof(RHI::DrawIndexedIndirectCommand);
                    cmd->drawIndexedIndirect(s.indirect_buf, cmd_off, 1, sizeof(RHI::DrawIndexedIndirectCommand));
                    ++draws;
                }
                return draws;
            }

            RHI::RHIBuffer *bound_vb = nullptr;
            RHI::RHIBuffer *bound_ib = nullptr;
            for (const GpuCullViewResult::GlChunk &ch : view.gl_chunks)
            {
                if (ch.batch_id >= plan.batches.size() || ch.instance_count == 0) continue;
                const GpuDrivenBatch &b = plan.batches[ch.batch_id];
                if (!b.mesh) continue;
                if (bound_vb != b.mesh->vertex_buffer) { cmd->bindVertexBuffer(b.mesh->vertex_buffer, 0); bound_vb = b.mesh->vertex_buffer; }
                if (bound_ib != b.mesh->index_buffer) { cmd->bindIndexBuffer(b.mesh->index_buffer, b.index_type, 0); bound_ib = b.mesh->index_buffer; }
                cmd->bindDescriptorSets(pipe, &gl_shadow_chunk_set_, 1, &ch.ubo_offset, 1);
                pc.batch_params[0] = 0;
                pc.batch_params[1] = 0;
                pc.batch_params[2] = b.batch_id;
                pc.batch_params[3] = 0;
                cmd->setPushConstants(&pc, sizeof(pc));
                cmd->drawIndexedIndirect(s.indirect_buf, ch.indirect_offset, 1, sizeof(RHI::DrawIndexedIndirectCommand));
                ++draws;
            }
            return draws;
        }

        RHI::RHIBuffer *GpuDrivenRenderer::currentIndirectBuffer() const
        {
            return (!slots_.empty() && active_slot_ < slots_.size()) ? slots_[active_slot_].indirect_buf : nullptr;
        }

        RHI::RHIBuffer *GpuDrivenRenderer::currentVisibleBuffer() const
        {
            return (!slots_.empty() && active_slot_ < slots_.size()) ? slots_[active_slot_].visible_buf : nullptr;
        }

        uint64_t GpuDrivenRenderer::gpuMemoryBytes() const
        {
            uint64_t total = 0;
            for (const FlightSlot &s : slots_)
            {
                if (s.params_buf) total += s.params_buf->size();
                if (s.instance_buf) total += s.instance_buf->size();
                if (s.batch_buf) total += s.batch_buf->size();
                if (s.indirect_buf) total += s.indirect_buf->size();
                if (s.visible_buf) total += s.visible_buf->size();
            }
            return total;
        }

    } // namespace Render
} // namespace Genesis
