#include "rhi/metal/metal_ray_query.hpp"
#include <algorithm>
#include <map>
#include <memory>
#include <vector>

namespace Genesis::RHI {
namespace {
struct MetalAS final : RHIAccelerationStructure {
    AccelerationStructureDesc desc;
    std::vector<AccelerationStructureInstance> instances;
    id<MTLAccelerationStructure> object = nil;
    id<MTLCommandBuffer> pending = nil;
    bool compact = false;
    uint64_t revision = 0;

    AccelerationStructureType type() const override { return desc.type; }
    const std::string &name() const override { return desc.name; }
    bool ready() const override { return object && (!pending || pending.status == MTLCommandBufferStatusCompleted); }
    bool compacted() const override { return compact; }
    uint64_t sizeBytes() const override { return object.size; }
    uint64_t compactedSizeBytes() const override { return compact ? object.size : 0; }
    uint64_t buildRevision() const override { return revision; }
    RHIBuffer *sharedVertexBuffer() const override { return desc.vertex_buffer; }
    RHIBuffer *sharedIndexBuffer() const override { return desc.index_buffer; }
    RHIBuffer *metadataBuffer() const override { return nullptr; }
    RHIBuffer *primitiveBuffer() const override { return nullptr; }
    RHIBuffer *instanceBuffer() const override { return nullptr; }
    void *nativeHandle() const override { return (__bridge void *)object; }
};

class MetalRayQueries final : public IRHIRayTracing {
    id<MTLDevice> device_;
    id<MTLCommandQueue> queue_;
    RayTracingCapabilities caps_;
    std::string error_;
    std::vector<std::unique_ptr<MetalAS>> objects_;
    std::map<RHIBuildTicket, id<MTLCommandBuffer>> tickets_;
    RHIBuildTicket next_ticket_ = 1;

    bool fail(const char *message) { error_ = message; return false; }
    MetalAS *owned(RHIAccelerationStructure *as) const {
        for (const auto &p : objects_) if (p.get() == as) return p.get();
        return nullptr;
    }
    bool referenced(const MetalAS *as) const {
        for (const auto &p : objects_)
            for (const auto &instance : p->instances)
                if (instance.blas == as) return true;
        return false;
    }
    bool wait(id<MTLCommandBuffer> cb) {
        if (!cb) return false;
        [cb waitUntilCompleted];
        if (cb.status == MTLCommandBufferStatusCompleted) return true;
        error_ = cb.error.localizedDescription.UTF8String ?: "Metal acceleration command failed";
        return false;
    }
    MTLAccelerationStructureDescriptor *describe(const MetalAS &as) {
        const auto &d = as.desc;
        if (d.type == AccelerationStructureType::BottomLevel) {
            auto *geometry = [MTLAccelerationStructureTriangleGeometryDescriptor descriptor];
            geometry.vertexBuffer = (__bridge id<MTLBuffer>)d.vertex_buffer->nativeHandle();
            geometry.vertexBufferOffset = d.vertex_offset;
            geometry.vertexStride = d.vertex_stride;
            geometry.indexBuffer = (__bridge id<MTLBuffer>)d.index_buffer->nativeHandle();
            geometry.indexBufferOffset = d.index_offset;
            geometry.indexType = d.index_type == IndexType::UInt16 ? MTLIndexTypeUInt16 : MTLIndexTypeUInt32;
            geometry.triangleCount = d.index_count / 3;
            geometry.opaque = d.opaque;
            auto *descriptor = [MTLPrimitiveAccelerationStructureDescriptor descriptor];
            descriptor.geometryDescriptors = @[geometry];
            return descriptor;
        }
        NSMutableArray *children = [NSMutableArray arrayWithCapacity:as.instances.size()];
        std::vector<MTLAccelerationStructureUserIDInstanceDescriptor> packed(as.instances.size());
        for (size_t i = 0; i < packed.size(); ++i) {
            const auto &src = as.instances[i];
            auto *blas = owned(src.blas);
            if (src.flags || src.mask > 0xff || !blas || !blas->ready() || blas->type() != AccelerationStructureType::BottomLevel) return nil;
            auto &dst = packed[i];
            for (size_t col = 0; col < 4; ++col)
                for (size_t row = 0; row < 3; ++row)
                    dst.transformationMatrix.columns[col].elements[row] = src.transform[row * 4 + col];
            dst.mask = src.mask;
            dst.userID = src.instance_id;
            dst.accelerationStructureIndex = (uint32_t)i;
            [children addObject:blas->object];
        }
        auto *descriptor = [MTLInstanceAccelerationStructureDescriptor descriptor];
        descriptor.instancedAccelerationStructures = children;
        descriptor.instanceDescriptorType = MTLAccelerationStructureInstanceDescriptorTypeUserID;
        descriptor.instanceDescriptorStride = sizeof(packed.front());
        descriptor.instanceCount = packed.size();
        descriptor.instanceDescriptorBuffer = [device_ newBufferWithBytes:packed.data()
            length:packed.size() * sizeof(packed.front()) options:MTLResourceStorageModeShared];
        return descriptor.instanceDescriptorBuffer ? descriptor : nil;
    }
    id<MTLCommandBuffer> build(MetalAS *as, AccelerationStructureBuildMode mode) {
        if (!as || (as->pending && !wait(as->pending))) return nil;
        const bool update = mode != AccelerationStructureBuildMode::Build;
        const bool allow_update = as->desc.flags & (uint32_t)AccelerationStructureBuildFlagBits::AllowUpdate;
        if (update && (!allow_update || !as->ready())) return nil;
        auto *desc = describe(*as);
        if (!desc) return nil;
        if (allow_update) desc.usage |= MTLAccelerationStructureUsageRefit;
        if (as->desc.flags & (uint32_t)AccelerationStructureBuildFlagBits::PreferFastBuild)
            desc.usage |= MTLAccelerationStructureUsagePreferFastBuild;
        const auto sizes = [device_ accelerationStructureSizesWithDescriptor:desc];
        if (!sizes.accelerationStructureSize) return nil;
        id<MTLAccelerationStructure> target = as->object;
        if (!target || (!update && target.size < sizes.accelerationStructureSize)) {
            if (referenced(as)) return nil;
            target = [device_ newAccelerationStructureWithSize:sizes.accelerationStructureSize];
        }
        NSUInteger scratch_size = update ? sizes.refitScratchBufferSize : sizes.buildScratchBufferSize;
        id<MTLBuffer> scratch = [device_ newBufferWithLength:std::max<NSUInteger>(scratch_size, 256)
                                                    options:MTLResourceStorageModePrivate];
        id<MTLCommandBuffer> cb = [queue_ commandBuffer];
        id<MTLAccelerationStructureCommandEncoder> enc = [cb accelerationStructureCommandEncoder];
        if (!target || !scratch || !enc) return nil;
        if (update)
            [enc refitAccelerationStructure:as->object descriptor:desc destination:target scratchBuffer:scratch scratchBufferOffset:0];
        else
            [enc buildAccelerationStructure:target descriptor:desc scratchBuffer:scratch scratchBufferOffset:0];
        [enc endEncoding];
        [cb commit];
        as->object = target;
        as->pending = cb;
        ++as->revision;
        return cb;
    }
public:
    MetalRayQueries(id<MTLDevice> device, id<MTLCommandQueue> queue) : device_(device), queue_(queue) {
        caps_.hardware_ray_tracing = caps_.acceleration_structures = caps_.inline_ray_query = caps_.ray_query = true;
        caps_.async_build = caps_.incremental_update = caps_.compaction = true;
    }
    ~MetalRayQueries() override {
        for (auto &p : objects_) if (p->pending) [p->pending waitUntilCompleted];
    }
    const RayTracingCapabilities &capabilities() const override { return caps_; }
    const char *lastError() const override { return error_.c_str(); }
    RHIAccelerationStructure *CreateAccelerationStructure(const AccelerationStructureDesc &d) override {
        if (d.opacity_micromap.data || d.type == AccelerationStructureType::Cluster) {
            fail("Metal query adapter does not support OMM or CLAS"); return nullptr;
        }
        if (d.type == AccelerationStructureType::BottomLevel) {
            uint32_t stride = d.index_type == IndexType::UInt16 ? 2 : 4;
            if (!d.vertex_buffer || !d.index_buffer || !d.vertex_count || !d.index_count ||
                d.index_count % 3 || d.vertex_stride < 12 || d.vertex_stride % 4 ||
                d.vertex_offset % 4 || d.index_offset % stride || d.position_format != VertexFormat::Float3 ||
                d.vertex_offset > d.vertex_buffer->size() || d.index_offset > d.index_buffer->size() ||
                uint64_t(d.vertex_count-1)*d.vertex_stride+12 > d.vertex_buffer->size()-d.vertex_offset ||
                uint64_t(d.index_count)*stride > d.index_buffer->size()-d.index_offset) {
                fail("invalid indexed triangle buffer range"); return nullptr;
            }
        } else if (!d.instance_count || !d.instances) {
            fail("missing Metal TLAS instances"); return nullptr;
        }
        auto as = std::make_unique<MetalAS>();
        as->desc = d;
        as->desc.instances = nullptr;
        if (d.instances) as->instances.assign(d.instances, d.instances + d.instance_count);
        objects_.push_back(std::move(as));
        return objects_.back().get();
    }
    void DestroyAccelerationStructure(RHIAccelerationStructure *base) override {
        auto *as = owned(base);
        if (!as) return;
        if (referenced(as)) { fail("Metal TLAS still references BLAS"); return; }
        if (as->pending) [as->pending waitUntilCompleted];
        objects_.erase(std::remove_if(objects_.begin(), objects_.end(),
                       [as](const auto &p){return p.get()==as;}), objects_.end());
    }
    bool BuildAccelStructure(RHICommandBuffer *cmd, RHIAccelerationStructure *as, AccelerationStructureBuildMode mode) override {
        if (cmd) return fail("use a Metal build ticket or a synchronous standalone build");
        auto cb = build(owned(as), mode);
        return cb ? wait(cb) : fail("invalid Metal AS build or allocation failure");
    }
    RHIBuildTicket BuildAccelStructureAsync(RHIAccelerationStructure *as, AccelerationStructureBuildMode mode) override {
        auto cb = build(owned(as), mode);
        if (!cb) { fail("cannot schedule Metal AS build"); return 0; }
        const auto ticket = next_ticket_++;
        tickets_[ticket] = cb;
        return ticket;
    }
    bool IsBuildComplete(RHIBuildTicket ticket) override {
        auto it = tickets_.find(ticket);
        return it != tickets_.end() && it->second.status >= MTLCommandBufferStatusCompleted;
    }
    bool WaitForBuild(RHIBuildTicket ticket) override {
        auto it = tickets_.find(ticket);
        if (it == tickets_.end()) return fail("unknown Metal build ticket");
        bool ok = wait(it->second);
        tickets_.erase(it);
        return ok;
    }
    bool CompactAccelStructure(RHICommandBuffer *cmd, RHIAccelerationStructure *base) override {
        auto *as = owned(base);
        if (cmd || !as || !as->ready() || referenced(as) ||
            !(as->desc.flags & (uint32_t)AccelerationStructureBuildFlagBits::AllowCompaction))
            return fail("compaction requires an unreferenced, built, compactable Metal AS");
        auto size = [device_ newBufferWithLength:4 options:MTLResourceStorageModeShared];
        auto cb = [queue_ commandBuffer];
        auto enc = [cb accelerationStructureCommandEncoder];
        if (!size || !enc) return fail("Metal compaction size allocation failed");
        [enc writeCompactedAccelerationStructureSize:as->object toBuffer:size offset:0];
        [enc endEncoding]; [cb commit];
        if (!wait(cb)) return false;
        NSUInteger bytes = *static_cast<const uint32_t *>(size.contents);
        auto compact = bytes ? [device_ newAccelerationStructureWithSize:bytes] : nil;
        if (!compact) return fail("Metal compact AS allocation failed");
        cb = [queue_ commandBuffer];
        enc = [cb accelerationStructureCommandEncoder];
        [enc copyAndCompactAccelerationStructure:as->object toAccelerationStructure:compact];
        [enc endEncoding]; [cb commit];
        if (!wait(cb)) return false;
        as->object = compact;
        as->compact = true;
        return true;
    }
    bool UpdateTLAS(RHICommandBuffer *cmd, RHIAccelerationStructure *base,
                    const AccelerationStructureInstance *instances, uint32_t count, AccelerationStructureBuildMode mode) override {
        auto *as = owned(base);
        if (!as || as->type()!=AccelerationStructureType::TopLevel || !instances || !count)
            return fail("invalid Metal TLAS update");
        auto previous = as->instances;
        as->instances.assign(instances, instances+count);
        if (previous.size() != count || !std::equal(previous.begin(), previous.end(), instances,
                [](const auto &a, const auto &b) { return a.blas == b.blas; }))
            mode = AccelerationStructureBuildMode::Build;
        if (BuildAccelStructure(cmd, as, mode)) return true;
        as->instances.swap(previous);
        return false;
    }
    // Metal exposes inline intersection queries in shaders instead of KHR-style shader groups and SBTs.
    RHIRayTracingPipeline *CreateRayTracingPipeline(const RayTracingPipelineDesc &) override {
        fail("Metal uses an inline query compute pipeline"); return nullptr;
    }
    void DestroyRayTracingPipeline(RHIRayTracingPipeline *) override {}
    RHIShaderBindingTablePool *CreateShaderBindingTablePool(RHIRayTracingPipeline *, uint32_t) override {
        fail("Metal inline queries have no shader binding table"); return nullptr;
    }
    void DestroyShaderBindingTablePool(RHIShaderBindingTablePool *) override {}
    bool TraceRay(RHICommandBuffer *, RHIRayTracingPipeline *, RHIShaderBindingTable *, const RayDispatchDesc &) override {
        return fail("dispatch the Metal inline query shader using a compute pipeline");
    }
    bool RayQueue(RHICommandBuffer *, RHIRayTracingPipeline *, RHIShaderBindingTable *, const RayDispatchDesc &) override {
        return fail("no native indirect trace pipeline");
    }
    bool RayQuery(const RHIAccelerationStructure *, const RT::Ray &, RT::Hit &) override {
        return fail("synchronous CPU queries use portableRayTracing()");
    }
    bool RayAny(const RHIAccelerationStructure *, const RT::Ray &) override {
        return fail("synchronous CPU queries use portableRayTracing()");
    }
};
}

IRHIRayTracing *createMetalRayQueries(id<MTLDevice> device, id<MTLCommandQueue> queue) {
    if (@available(macOS 12.0, *)) if (device.supportsRaytracing) return new MetalRayQueries(device, queue);
    return nullptr;
}
void bindMetalScene(id<MTLComputeCommandEncoder> encoder, RHIAccelerationStructure *scene, NSUInteger index) {
    auto *as = dynamic_cast<MetalAS *>(scene);
    if (!encoder || !as || !as->ready()) return;
    [encoder setAccelerationStructure:as->object atBufferIndex:index];
    for (const auto &i : as->instances)
        [encoder useResource:(__bridge id<MTLResource>)i.blas->nativeHandle() usage:MTLResourceUsageRead];
}
}
