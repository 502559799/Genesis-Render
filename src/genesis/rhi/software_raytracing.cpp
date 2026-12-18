/*
 * Genesis Render - portable CPU BVH + compute ray tracing RHI
 */
#include "rhi/rhi_raytracing.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <future>
#include <memory>
#include <unordered_map>
#include <utility>

namespace Genesis
{
    namespace RHI
    {
        namespace
        {
            struct GpuBVHNode
            {
                float bounds_min[3];
                uint32_t left_first;
                float bounds_max[3];
                uint32_t count;
            };
            static_assert(sizeof(GpuBVHNode) == 32, "portable BVH node layout must match std430");

            struct GpuInstance
            {
                float transform[16];
                float inverse_transform[16];
                uint32_t instance_id;
                uint32_t mask;
                uint32_t flags;
                uint32_t reserved;
            };

            Math::Mat4 instanceMatrix(const float *m)
            {
                Math::Mat4 out = Math::Mat4::identity();
                for (uint32_t row = 0; row < 3; ++row)
                    for (uint32_t column = 0; column < 4; ++column)
                        out.m[column * 4 + row] = m[row * 4 + column];
                return out;
            }

            std::vector<GpuBVHNode> gpuNodes(const std::vector<RT::BVHNode> &nodes)
            {
                std::vector<GpuBVHNode> out(nodes.size());
                for (size_t i = 0; i < nodes.size(); ++i)
                {
                    out[i].bounds_min[0] = nodes[i].boundsMin.x;
                    out[i].bounds_min[1] = nodes[i].boundsMin.y;
                    out[i].bounds_min[2] = nodes[i].boundsMin.z;
                    out[i].bounds_max[0] = nodes[i].boundsMax.x;
                    out[i].bounds_max[1] = nodes[i].boundsMax.y;
                    out[i].bounds_max[2] = nodes[i].boundsMax.z;
                    out[i].left_first = nodes[i].leftFirst;
                    out[i].count = nodes[i].count;
                }
                return out;
            }
        } // namespace

        class SoftwareAccelerationStructure final : public RHIAccelerationStructure
        {
        public:
            explicit SoftwareAccelerationStructure(const AccelerationStructureDesc &d) : desc_(d)
            {
                if (d.instances && d.instance_count)
                    instances_.assign(d.instances, d.instances + d.instance_count);
                desc_.instances = nullptr;
                desc_.instance_count = 0;
            }

            AccelerationStructureType type() const override { return desc_.type; }
            const std::string &name() const override { return desc_.name; }
            bool ready() const override { return ready_.load(); }
            bool compacted() const override { return compacted_; }
            uint64_t sizeBytes() const override { return size_bytes_; }
            uint64_t compactedSizeBytes() const override { return compacted_ ? size_bytes_ : 0; }
            uint64_t buildRevision() const override { return revision_; }
            RHIBuffer *sharedVertexBuffer() const override { return desc_.vertex_buffer; }
            RHIBuffer *sharedIndexBuffer() const override { return desc_.index_buffer; }
            RHIBuffer *metadataBuffer() const override { return nodes_buffer_; }
            RHIBuffer *primitiveBuffer() const override { return primitive_buffer_; }
            RHIBuffer *instanceBuffer() const override { return instance_buffer_; }
            void *nativeHandle() const override { return nullptr; }

            struct Pending
            {
                RT::BLAS blas;
                RT::TLAS tlas;
                std::string error;
            };

            AccelerationStructureDesc desc_;
            std::vector<AccelerationStructureInstance> instances_;
            RT::BLAS blas_;
            RT::TLAS tlas_;
            RHIBuffer *nodes_buffer_ = nullptr;
            RHIBuffer *primitive_buffer_ = nullptr;
            RHIBuffer *instance_buffer_ = nullptr;
            std::future<std::shared_ptr<Pending>> future_;
            RHIBuildTicket last_ticket_ = 0;
            uint64_t size_bytes_ = 0;
            uint64_t revision_ = 0;
            std::atomic<bool> ready_{false};
            bool compacted_ = false;
        };

        class SoftwareRayTracingPipeline final : public RHIRayTracingPipeline
        {
        public:
            RayTracingPipelineDesc desc_;
            RHIPipeline *compute = nullptr;
            RHIResourceLayout *layout = nullptr;

            const std::string &name() const override { return desc_.name; }
            bool hardware() const override { return false; }
            const RayTracingPipelineDesc &desc() const override { return desc_; }
            RHIResourceLayout *resourceLayout() const override { return layout; }
            RHIPipeline *portableComputePipeline() const override { return compute; }
            void *nativeHandle() const override { return compute ? compute->nativeHandle() : nullptr; }
        };

        class SoftwareSBT final : public RHIShaderBindingTable
        {
        public:
            uint32_t first = 0;
            uint32_t count = 0;
            RHIBuffer *buffer() const override { return nullptr; }
            uint64_t rayGenOffset() const override { return first; }
            uint64_t missOffset() const override { return first + (count ? 1 : 0); }
            uint64_t hitOffset() const override { return first + (count ? 1 : 0); }
            uint64_t callableOffset() const override { return first + count; }
            uint64_t stride() const override { return 1; }
            uint32_t groupCount() const override { return count; }
        };

        class SoftwareSBTPool final : public RHIShaderBindingTablePool
        {
        public:
            explicit SoftwareSBTPool(uint32_t c) : capacity_(c) { allocations_.reserve(c); }
            RHIShaderBindingTable *allocate(uint32_t first_group, uint32_t group_count) override
            {
                if (used_ + group_count > capacity_) return nullptr;
                auto out = std::make_unique<SoftwareSBT>();
                out->first = first_group;
                out->count = group_count;
                used_ += group_count;
                allocations_.push_back(std::move(out));
                return allocations_.back().get();
            }
            void reset() override
            {
                allocations_.clear();
                used_ = 0;
            }
            uint32_t capacity() const override { return capacity_; }

        private:
            uint32_t capacity_ = 0;
            uint32_t used_ = 0;
            std::vector<std::unique_ptr<SoftwareSBT>> allocations_;
        };

        class SoftwareRayTracing final : public IRHIRayTracing
        {
        public:
            explicit SoftwareRayTracing(RHIDevice *device) : device_(device)
            {
                caps_.software_fallback = true;
                caps_.acceleration_structures = device_ != nullptr;
                caps_.ray_query = true;
                caps_.async_build = true;
                caps_.compaction = true;
                caps_.incremental_update = true;
                caps_.portable_compute_dispatch = device_ && device_->info().supports_compute;
                caps_.max_recursion_depth = 1;
            }

            ~SoftwareRayTracing() override
            {
                // Workers may dereference BLAS pointers captured by a TLAS.
                // Finish every ticket first, then release in dependency order.
                for (auto *as : structures_)
                    if (as->future_.valid()) WaitForBuild(as->last_ticket_);
                for (int pass = 0; pass < 2; ++pass)
                {
                    for (size_t i = 0; i < structures_.size();)
                    {
                        auto *as = structures_[i];
                        const bool top = as->type() == AccelerationStructureType::TopLevel;
                        if ((pass == 0 && top) || (pass == 1 && !top)) DestroyAccelerationStructure(as);
                        else ++i;
                    }
                }
                while (!pools_.empty()) DestroyShaderBindingTablePool(pools_.back());
                while (!pipelines_.empty()) DestroyRayTracingPipeline(pipelines_.back());
            }

            const RayTracingCapabilities &capabilities() const override { return caps_; }
            const char *lastError() const override { return error_.c_str(); }

            RHIAccelerationStructure *CreateAccelerationStructure(const AccelerationStructureDesc &desc) override
            {
                error_.clear();
                if (!device_)
                {
                    error_ = "ray tracing device is null";
                    return nullptr;
                }
                if (desc.type == AccelerationStructureType::Cluster)
                {
                    error_ = "cluster acceleration structures are not supported by the portable implementation";
                    return nullptr;
                }
                if (desc.type == AccelerationStructureType::BottomLevel)
                {
                    if (!desc.vertex_buffer || !desc.index_buffer || !desc.vertex_count || !desc.index_count ||
                        desc.index_count % 3 != 0 || desc.vertex_stride < sizeof(float) * 3 ||
                        desc.position_format != VertexFormat::Float3 || (desc.vertex_offset & 3u))
                    {
                        error_ = "invalid shared BLAS vertex/index description";
                        return nullptr;
                    }
                    const uint64_t index_size = desc.index_type == IndexType::UInt32 ? 4u : 2u;
                    const uint64_t index_bytes = (uint64_t)desc.index_count * index_size;
                    bool range_valid = (desc.index_offset % index_size) == 0 &&
                                       desc.vertex_offset <= desc.vertex_buffer->size() &&
                                       desc.index_offset <= desc.index_buffer->size() &&
                                       index_bytes <= desc.index_buffer->size() - desc.index_offset;
                    if (range_valid)
                    {
                        const uint64_t available = desc.vertex_buffer->size() - desc.vertex_offset;
                        range_valid = available >= sizeof(float) * 3 &&
                                      (uint64_t)(desc.vertex_count - 1) <=
                                          (available - sizeof(float) * 3) / desc.vertex_stride;
                    }
                    if (!range_valid)
                    {
                        error_ = "BLAS vertex/index offset or range is invalid";
                        return nullptr;
                    }
                    if (!desc.cpu_positions || !desc.cpu_indices)
                    {
                        error_ = "software BLAS requires non-owning CPU position/index views";
                        return nullptr;
                    }
                }
                else if (!desc.instances || desc.instance_count == 0)
                {
                    error_ = "TLAS requires at least one instance";
                    return nullptr;
                }
                if (desc.opacity_micromap.data)
                {
                    error_ = "opacity micromaps were requested but are not supported by this backend";
                    return nullptr;
                }
                auto *as = new SoftwareAccelerationStructure(desc);
                structures_.push_back(as);
                return as;
            }

            void DestroyAccelerationStructure(RHIAccelerationStructure *base) override
            {
                auto *as = static_cast<SoftwareAccelerationStructure *>(base);
                if (!as) return;
                if (as->future_.valid()) WaitForBuild(as->last_ticket_);
                if (as->type() == AccelerationStructureType::BottomLevel)
                {
                    bool referenced = false;
                    for (auto *candidate : structures_)
                    {
                        if (!candidate || candidate->type() != AccelerationStructureType::TopLevel) continue;
                        const bool uses_blas = std::any_of(candidate->instances_.begin(), candidate->instances_.end(),
                                                          [as](const AccelerationStructureInstance &instance)
                                                          { return instance.blas == as; });
                        if (!uses_blas) continue;
                        if (candidate->future_.valid()) WaitForBuild(candidate->last_ticket_);
                        referenced = true;
                    }
                    if (referenced)
                    {
                        fail("cannot destroy a BLAS while a TLAS references it; destroy the TLAS first");
                        return;
                    }
                }
                auto it = std::find(structures_.begin(), structures_.end(), as);
                if (it != structures_.end()) structures_.erase(it);
                if (device_)
                {
                    if (as->nodes_buffer_) device_->destroyBuffer(as->nodes_buffer_);
                    if (as->primitive_buffer_) device_->destroyBuffer(as->primitive_buffer_);
                    if (as->instance_buffer_) device_->destroyBuffer(as->instance_buffer_);
                }
                tickets_.erase(as->last_ticket_);
                completed_tickets_.erase(as->last_ticket_);
                delete as;
            }

            bool BuildAccelStructure(RHICommandBuffer *cmd, RHIAccelerationStructure *base,
                                     AccelerationStructureBuildMode mode) override
            {
                auto *as = static_cast<SoftwareAccelerationStructure *>(base);
                if (!as) return fail("BuildAccelStructure received a null acceleration structure");
                if (as->future_.valid() && !WaitForBuild(as->last_ticket_)) return false;
                if (!waitForBLASDependencies(as)) return false;
                if (mode != AccelerationStructureBuildMode::Build && as->ready())
                    return refit(as, cmd);
                auto pending = buildPending(*as, mode);
                return commit(as, pending, cmd);
            }

            RHIBuildTicket BuildAccelStructureAsync(RHIAccelerationStructure *base,
                                                    AccelerationStructureBuildMode mode) override
            {
                auto *as = static_cast<SoftwareAccelerationStructure *>(base);
                if (!as)
                {
                    fail("BuildAccelStructureAsync received a null acceleration structure");
                    return 0;
                }
                if (as->future_.valid() && !WaitForBuild(as->last_ticket_)) return 0;
                if (!waitForBLASDependencies(as)) return 0;
                // Refits are cheap and preserve the existing topology.  Only full
                // builds are dispatched to a worker; this also avoids concurrent
                // access to the currently queried BVH.
                if (mode != AccelerationStructureBuildMode::Build && as->ready())
                    return completedTicket(as, refit(as, nullptr));

                AccelerationStructureDesc desc = as->desc_;
                std::vector<AccelerationStructureInstance> instances = as->instances_;
                as->future_ = std::async(std::launch::async,
                                         [desc, instances = std::move(instances)]() mutable
                                         {
                                             auto pending = std::make_shared<SoftwareAccelerationStructure::Pending>();
                                             buildPendingData(desc, instances, *pending);
                                             return pending;
                                         });
                const RHIBuildTicket ticket = next_ticket_++;
                as->last_ticket_ = ticket;
                tickets_[ticket] = as;
                return ticket;
            }

            bool IsBuildComplete(RHIBuildTicket ticket) override
            {
                if (ticket == 0) return false;
                if (completed_tickets_.find(ticket) != completed_tickets_.end()) return true;
                auto it = tickets_.find(ticket);
                if (it == tickets_.end() || !it->second) return true;
                auto *as = it->second;
                return !as->future_.valid() ||
                       as->future_.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
            }

            bool WaitForBuild(RHIBuildTicket ticket) override
            {
                if (ticket == 0) return false;
                auto completed = completed_tickets_.find(ticket);
                if (completed != completed_tickets_.end())
                {
                    const bool result = completed->second;
                    completed_tickets_.erase(completed);
                    tickets_.erase(ticket);
                    return result;
                }
                auto it = tickets_.find(ticket);
                if (it == tickets_.end() || !it->second) return true;
                auto *as = it->second;
                if (!as->future_.valid())
                {
                    tickets_.erase(it);
                    return true;
                }
                auto pending = as->future_.get();
                const bool ok = commit(as, pending, nullptr);
                tickets_.erase(it);
                return ok;
            }

            bool CompactAccelStructure(RHICommandBuffer *cmd, RHIAccelerationStructure *base) override
            {
                auto *as = static_cast<SoftwareAccelerationStructure *>(base);
                if (!as) return fail("cannot compact a null acceleration structure");
                if (as->future_.valid() && !WaitForBuild(as->last_ticket_)) return false;
                if (!as->ready()) return fail("cannot compact an unbuilt acceleration structure");
                // The software representation is already a packed, pointer-free
                // node array.  Compaction therefore has no GPU copy/compaction pass.
                as->compacted_ = true;
                (void)cmd;
                return true;
            }

            bool UpdateTLAS(RHICommandBuffer *cmd, RHIAccelerationStructure *base,
                            const AccelerationStructureInstance *instances, uint32_t instance_count,
                            AccelerationStructureBuildMode mode) override
            {
                auto *as = static_cast<SoftwareAccelerationStructure *>(base);
                if (!as || as->type() != AccelerationStructureType::TopLevel || !instances || !instance_count)
                    return fail("UpdateTLAS received invalid arguments");
                if (as->future_.valid() && !WaitForBuild(as->last_ticket_)) return false;
                std::vector<AccelerationStructureInstance> previous(instances, instances + instance_count);
                previous.swap(as->instances_);
                if (waitForBLASDependencies(as))
                {
                    const bool update = mode != AccelerationStructureBuildMode::Build && as->ready();
                    if (update ? refit(as, cmd) : BuildAccelStructure(cmd, as, AccelerationStructureBuildMode::Build))
                        return true;
                }
                as->instances_.swap(previous);
                return false;
            }

            RHIRayTracingPipeline *CreateRayTracingPipeline(const RayTracingPipelineDesc &desc) override
            {
                if (!device_ || !device_->info().supports_compute)
                {
                    fail("portable TraceRay requires compute support");
                    return nullptr;
                }
                if (desc.flags != 0)
                {
                    fail("portable ray query pipeline does not implement native RT pipeline flags");
                    return nullptr;
                }
                if (!desc.fallback_compute.is_compute || desc.fallback_compute.shaders.empty())
                {
                    fail("software ray tracing pipeline requires fallback_compute");
                    return nullptr;
                }
                auto pipeline = std::make_unique<SoftwareRayTracingPipeline>();
                pipeline->desc_ = desc;
                PipelineDesc compute = desc.fallback_compute;
                compute.resource_layout = desc.resource_layout;
                pipeline->layout = device_->createResourceLayout(desc.resource_layout);
                pipeline->compute = device_->createPipeline(compute);
                if (!pipeline->layout || !pipeline->compute)
                {
                    if (pipeline->compute) device_->destroyPipeline(pipeline->compute);
                    if (pipeline->layout) device_->destroyResourceLayout(pipeline->layout);
                    fail("failed to create portable compute ray tracing pipeline");
                    return nullptr;
                }
                pipelines_.push_back(pipeline.get());
                return pipeline.release();
            }

            void DestroyRayTracingPipeline(RHIRayTracingPipeline *base) override
            {
                auto *pipeline = static_cast<SoftwareRayTracingPipeline *>(base);
                if (!pipeline) return;
                auto it = std::find(pipelines_.begin(), pipelines_.end(), pipeline);
                if (it != pipelines_.end()) pipelines_.erase(it);
                if (device_)
                {
                    if (pipeline->compute) device_->destroyPipeline(pipeline->compute);
                    if (pipeline->layout) device_->destroyResourceLayout(pipeline->layout);
                }
                delete pipeline;
            }

            RHIShaderBindingTablePool *CreateShaderBindingTablePool(RHIRayTracingPipeline *pipeline,
                                                                    uint32_t capacity) override
            {
                if (!pipeline || capacity == 0)
                {
                    fail("invalid SBT pool description");
                    return nullptr;
                }
                auto *pool = new SoftwareSBTPool(capacity);
                pools_.push_back(pool);
                return pool;
            }

            void DestroyShaderBindingTablePool(RHIShaderBindingTablePool *base) override
            {
                auto *pool = static_cast<SoftwareSBTPool *>(base);
                if (!pool) return;
                pools_.erase(std::remove(pools_.begin(), pools_.end(), pool), pools_.end());
                delete pool;
            }

            bool TraceRay(RHICommandBuffer *cmd, RHIRayTracingPipeline *base,
                          RHIShaderBindingTable *sbt, const RayDispatchDesc &dispatch) override
            {
                (void)sbt;
                auto *pipeline = static_cast<SoftwareRayTracingPipeline *>(base);
                if (!cmd || !pipeline || !pipeline->compute) return fail("invalid portable TraceRay dispatch");
                cmd->bindPipeline(pipeline->compute);
                if (dispatch.sets && dispatch.set_count)
                    cmd->bindDescriptorSets(pipeline->compute, dispatch.sets, dispatch.set_count, nullptr, 0);
                if (dispatch.push_constants && dispatch.push_constant_size)
                    cmd->setPushConstants(dispatch.push_constants, dispatch.push_constant_size);
                const uint32_t gx = (dispatch.width + pipeline->desc_.fallback_compute.compute_workgroup_x - 1) /
                                    std::max(1u, pipeline->desc_.fallback_compute.compute_workgroup_x);
                const uint32_t gy = (dispatch.height + pipeline->desc_.fallback_compute.compute_workgroup_y - 1) /
                                    std::max(1u, pipeline->desc_.fallback_compute.compute_workgroup_y);
                const uint32_t gz = (dispatch.depth + pipeline->desc_.fallback_compute.compute_workgroup_z - 1) /
                                    std::max(1u, pipeline->desc_.fallback_compute.compute_workgroup_z);
                cmd->dispatch(std::max(1u, gx), std::max(1u, gy), std::max(1u, gz));
                return true;
            }

            bool RayQueue(RHICommandBuffer *cmd, RHIRayTracingPipeline *pipeline,
                          RHIShaderBindingTable *sbt, const RayDispatchDesc &dispatch) override
            {
                if (!caps_.portable_compute_dispatch || !cmd || !pipeline || !sbt ||
                    !RHICommandBuffer::validDispatchArgs(dispatch.indirect_buffer, dispatch.indirect_offset))
                    return fail("portable RayQueue requires GPU workgroup counts in a valid indirect buffer");
                auto *compute = pipeline->portableComputePipeline();
                if (!compute || (dispatch.set_count && !dispatch.sets) ||
                    (dispatch.push_constant_size && !dispatch.push_constants))
                    return fail("invalid portable RayQueue bindings");
                cmd->bindPipeline(compute);
                if (dispatch.set_count)
                    cmd->bindDescriptorSets(compute, dispatch.sets, dispatch.set_count, nullptr, 0);
                if (dispatch.push_constants && dispatch.push_constant_size)
                    cmd->setPushConstants(dispatch.push_constants, dispatch.push_constant_size);
                return cmd->dispatchIndirect(dispatch.indirect_buffer, dispatch.indirect_offset) ||
                       fail("portable GPU indirect dispatch failed");
            }

            bool RayQuery(const RHIAccelerationStructure *base, const RT::Ray &ray, RT::Hit &hit) override
            {
                auto *as = static_cast<const SoftwareAccelerationStructure *>(base);
                if (!as || as->type() != AccelerationStructureType::TopLevel || !as->ready())
                    return fail("RayQuery requires a built software TLAS");
                return as->tlas_.rayCast(ray, hit);
            }

            bool RayAny(const RHIAccelerationStructure *base, const RT::Ray &ray) override
            {
                auto *as = static_cast<const SoftwareAccelerationStructure *>(base);
                if (!as || as->type() != AccelerationStructureType::TopLevel || !as->ready())
                    return fail("RayAny requires a built software TLAS");
                return as->tlas_.rayAny(ray);
            }

        private:
            RHIBuildTicket completedTicket(SoftwareAccelerationStructure *as, bool result)
            {
                const RHIBuildTicket ticket = next_ticket_++;
                as->last_ticket_ = ticket;
                tickets_[ticket] = as;
                completed_tickets_[ticket] = result;
                return ticket;
            }

            bool waitForBLASDependencies(SoftwareAccelerationStructure *as)
            {
                if (!as || as->type() != AccelerationStructureType::TopLevel) return true;
                for (const auto &instance : as->instances_)
                {
                    auto *blas = static_cast<SoftwareAccelerationStructure *>(instance.blas);
                    if (std::find(structures_.begin(), structures_.end(), instance.blas) == structures_.end() ||
                        blas->type() != AccelerationStructureType::BottomLevel)
                        return fail("TLAS instance references an unknown BLAS");
                    if (blas->future_.valid() && !WaitForBuild(blas->last_ticket_)) return false;
                }
                return true;
            }

            bool fail(const char *message)
            {
                error_ = message;
                return false;
            }

            static void buildPendingData(const AccelerationStructureDesc &desc,
                                         const std::vector<AccelerationStructureInstance> &instances,
                                         SoftwareAccelerationStructure::Pending &pending)
            {
                if (desc.type == AccelerationStructureType::BottomLevel)
                {
                    const auto *positions = static_cast<const uint8_t *>(desc.cpu_positions) + desc.vertex_offset;
                    const size_t index_size = desc.index_type == IndexType::UInt32 ? 4u : 2u;
                    const uint32_t *indices = desc.cpu_indices + desc.index_offset / index_size;
                    pending.blas.build(positions, desc.vertex_stride, desc.vertex_count,
                                       indices, desc.index_count, &pending.error);
                }
                else
                {
                    std::vector<RT::Instance> cpu_instances;
                    cpu_instances.reserve(instances.size());
                    for (const auto &instance : instances)
                    {
                        auto *blas = static_cast<SoftwareAccelerationStructure *>(instance.blas);
                        if (!blas || !blas->ready())
                        {
                            pending.error = "TLAS references an unbuilt BLAS";
                            return;
                        }
                        Math::Mat4 transform = instanceMatrix(instance.transform);
                        cpu_instances.emplace_back(&blas->blas_, transform, transform.inversed(), instance.mask,
                                                   instance.user_data);
                    }
                    pending.tlas.rebuild(cpu_instances, &pending.error);
                }
            }

            static std::shared_ptr<SoftwareAccelerationStructure::Pending>
            buildPending(SoftwareAccelerationStructure &as, AccelerationStructureBuildMode mode)
            {
                (void)mode;
                auto pending = std::make_shared<SoftwareAccelerationStructure::Pending>();
                buildPendingData(as.desc_, as.instances_, *pending);
                return pending;
            }

            bool ensureBuffer(RHIBuffer *&buffer, uint64_t size, const char *name)
            {
                if (buffer && buffer->size() >= size) return true;
                if (buffer) device_->destroyBuffer(buffer);
                BufferDesc desc;
                desc.size = std::max<uint64_t>(size, 4);
                desc.usage = (uint32_t)BufferUsageFlagBits::Storage |
                             (uint32_t)BufferUsageFlagBits::TransferDst;
                desc.memory_usage = MemoryUsage::GpuOnly;
                desc.name = name;
                buffer = device_->createBuffer(desc);
                return buffer != nullptr;
            }

            bool uploadMetadata(SoftwareAccelerationStructure *as)
            {
                const bool bottom = as->type() == AccelerationStructureType::BottomLevel;
                const auto &nodes = bottom ? as->blas_.nodes() : as->tlas_.nodes();
                const auto &primitives = bottom ? as->blas_.triangleIndices() : as->tlas_.instanceIndices();
                std::vector<GpuBVHNode> packed = gpuNodes(nodes);
                const uint64_t node_bytes = packed.size() * sizeof(GpuBVHNode);
                const uint64_t primitive_bytes = primitives.size() * sizeof(uint32_t);
                if (!ensureBuffer(as->nodes_buffer_, node_bytes, (as->name() + ".bvh_nodes").c_str()) ||
                    !ensureBuffer(as->primitive_buffer_, primitive_bytes, (as->name() + ".bvh_primitives").c_str()))
                    return fail("failed to allocate BVH metadata buffers");
                if (node_bytes) device_->writeBuffer(as->nodes_buffer_, packed.data(), node_bytes);
                if (primitive_bytes) device_->writeBuffer(as->primitive_buffer_, primitives.data(), primitive_bytes);

                uint64_t instance_bytes = 0;
                std::vector<GpuInstance> gpu_instances;
                if (!bottom)
                {
                    gpu_instances.resize(as->tlas_.instances().size());
                    for (size_t i = 0; i < gpu_instances.size(); ++i)
                    {
                        const RT::Instance &src = as->tlas_.instances()[i];
                        std::memcpy(gpu_instances[i].transform, src.transform.m, sizeof(float) * 16);
                        std::memcpy(gpu_instances[i].inverse_transform, src.inverseTransform.m, sizeof(float) * 16);
                        gpu_instances[i].instance_id = as->instances_[i].instance_id;
                        gpu_instances[i].mask = src.mask;
                        gpu_instances[i].flags = 0;
                    }
                    instance_bytes = gpu_instances.size() * sizeof(GpuInstance);
                    if (!ensureBuffer(as->instance_buffer_, instance_bytes, (as->name() + ".instances").c_str()))
                        return fail("failed to allocate TLAS instance buffer");
                    if (instance_bytes) device_->writeBuffer(as->instance_buffer_, gpu_instances.data(), instance_bytes);
                }
                as->size_bytes_ = node_bytes + primitive_bytes + instance_bytes;
                return true;
            }

            bool commit(SoftwareAccelerationStructure *as, std::shared_ptr<SoftwareAccelerationStructure::Pending> pending,
                        RHICommandBuffer *cmd)
            {
                if (!pending || !pending->error.empty()) return fail(pending ? pending->error.c_str() : "empty build result");
                if (as->type() == AccelerationStructureType::BottomLevel)
                {
                    if (!pending->blas.valid()) return fail("software BLAS build failed");
                    as->blas_ = std::move(pending->blas);
                }
                else
                {
                    if (!pending->tlas.valid()) return fail("software TLAS build failed");
                    as->tlas_ = std::move(pending->tlas);
                }
                if (!uploadMetadata(as)) return false;
                as->compacted_ = false;
                ++as->revision_;
                as->ready_.store(true);
                metadataBarrier(as, cmd);
                return true;
            }

            bool refit(SoftwareAccelerationStructure *as, RHICommandBuffer *cmd)
            {
                std::string error;
                bool ok = false;
                if (as->type() == AccelerationStructureType::BottomLevel)
                    ok = as->blas_.refit(&error);
                else
                {
                    std::vector<RT::Instance> instances;
                    instances.reserve(as->instances_.size());
                    for (const auto &instance : as->instances_)
                    {
                        auto *blas = static_cast<SoftwareAccelerationStructure *>(instance.blas);
                        if (!blas || !blas->ready()) return fail("TLAS update references an unbuilt BLAS");
                        Math::Mat4 transform = instanceMatrix(instance.transform);
                        instances.emplace_back(&blas->blas_, transform, transform.inversed(), instance.mask,
                                               instance.user_data);
                    }
                    ok = as->tlas_.update(instances, &error);
                }
                if (!ok) return fail(error.c_str());
                if (!uploadMetadata(as)) return false;
                ++as->revision_;
                metadataBarrier(as, cmd);
                return true;
            }

            void metadataBarrier(SoftwareAccelerationStructure *as, RHICommandBuffer *cmd)
            {
                if (!cmd) return;
                if (as->nodes_buffer_)
                    cmd->bufferBarrier(as->nodes_buffer_, BufferAccess::TransferWrite, BufferAccess::ShaderRead);
                if (as->primitive_buffer_)
                    cmd->bufferBarrier(as->primitive_buffer_, BufferAccess::TransferWrite, BufferAccess::ShaderRead);
                if (as->instance_buffer_)
                    cmd->bufferBarrier(as->instance_buffer_, BufferAccess::TransferWrite, BufferAccess::ShaderRead);
            }

            RHIDevice *device_ = nullptr;
            RayTracingCapabilities caps_;
            std::string error_;
            std::vector<SoftwareAccelerationStructure *> structures_;
            std::vector<SoftwareRayTracingPipeline *> pipelines_;
            std::vector<SoftwareSBTPool *> pools_;
            std::unordered_map<RHIBuildTicket, SoftwareAccelerationStructure *> tickets_;
            std::unordered_map<RHIBuildTicket, bool> completed_tickets_;
            RHIBuildTicket next_ticket_ = 1;
        };

        IRHIRayTracing *createSoftwareRayTracing(RHIDevice *device)
        {
            return new SoftwareRayTracing(device);
        }

    } // namespace RHI
} // namespace Genesis
