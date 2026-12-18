/*
 * Genesis Render - platform independent ray tracing RHI
 *
 * Hardware acceleration structures, ray tracing pipelines and shader binding
 * tables live behind this interface.  A portable CPU BVH + compute implementation
 * is available on backends without native RT; it is reported explicitly by
 * RayTracingCapabilities::software_fallback and is never labelled hardware RT.
 */
#ifndef __GENESIS_RHI_RAY_TRACING_HPP__
#define __GENESIS_RHI_RAY_TRACING_HPP__

#include "rhi/rhi.hpp"
#include "rt/cpu_bvh.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace Genesis
{
    namespace RHI
    {
        enum class AccelerationStructureType : uint32_t
        {
            BottomLevel = 0,
            TopLevel = 1,
            Cluster = 2,
        };

        enum class AccelerationStructureBuildFlagBits : uint32_t
        {
            None = 0,
            AllowUpdate = 1u << 0,
            AllowCompaction = 1u << 1,
            PreferFastTrace = 1u << 2,
            PreferFastBuild = 1u << 3,
            MinimizeMemory = 1u << 4,
            DynamicGeometry = 1u << 5,
        };
        using AccelerationStructureBuildFlags = uint32_t;

        enum class AccelerationStructureBuildMode : uint32_t
        {
            Build = 0,
            Update = 1,
            Refit = 2,
        };

        enum class RayTracingShaderGroupType : uint32_t
        {
            General = 0,
            TriangleHit = 1,
            ProceduralHit = 2,
        };

        enum class RayTracingPipelineFlagBits : uint32_t
        {
            None = 0,
            AllowShaderExecutionReordering = 1u << 0,
            OpaqueGeometry = 1u << 1,
            NoDuplicateAnyHitInvocation = 1u << 2,
        };
        using RayTracingPipelineFlags = uint32_t;

        struct RayTracingCapabilities
        {
            bool hardware_ray_tracing = false;
            bool software_fallback = false;
            bool acceleration_structures = false;
            bool ray_query = false;
            bool inline_ray_query = false; // native triangle queries from compute shaders
            bool trace_rays = false;
            bool ray_queue = false;
            bool portable_compute_dispatch = false;
            bool async_build = false;
            bool compaction = false;
            bool incremental_update = false;
            bool opacity_micromaps = false;
            bool shader_execution_reordering = false;
            bool cluster_acceleration_structures = false;
            bool dedicated_compute_queue = false;
            uint32_t max_recursion_depth = 0;
            uint32_t shader_group_handle_size = 0;
            uint32_t shader_group_alignment = 1;
            uint64_t min_scratch_offset_alignment = 1;
        };

        class RHIAccelerationStructure;

        struct AccelerationStructureInstance
        {
            // Vulkan-compatible row-major 3x4 transform.  The software path
            // converts it to Math::Mat4 and computes the inverse on the CPU.
            float transform[12] = {1, 0, 0, 0,
                                   0, 1, 0, 0,
                                   0, 0, 1, 0};
            uint32_t instance_id = 0;
            uint32_t mask = 0xff;
            uint32_t flags = 0;
            RHIAccelerationStructure *blas = nullptr;
            uint64_t user_data = 0;
        };

        struct OpacityMicromapDesc
        {
            RHIBuffer *data = nullptr;
            uint64_t data_offset = 0;
            uint32_t subdivision_level = 0;
            uint32_t format = 0; // backend-neutral 2-state / 4-state encoding
            std::string name;
        };

        struct AccelerationStructureDesc
        {
            AccelerationStructureType type = AccelerationStructureType::BottomLevel;
            AccelerationStructureBuildFlags flags = 0;
            std::string name;

            // Bottom-level geometry.  These are the very same RHI buffers used
            // by raster draws; the RHI never creates a second geometry stream.
            RHIBuffer *vertex_buffer = nullptr;
            uint64_t vertex_offset = 0;
            uint32_t vertex_stride = 0;
            uint32_t vertex_count = 0;
            VertexFormat position_format = VertexFormat::Float3;
            RHIBuffer *index_buffer = nullptr;
            uint64_t index_offset = 0;
            uint32_t index_count = 0;
            IndexType index_type = IndexType::UInt32;
            bool opaque = true;

            // Non-owning CPU views used only by the software implementation and
            // offline tools.  Native implementations use the GPU buffers above.
            const void *cpu_positions = nullptr;
            const uint32_t *cpu_indices = nullptr;
            uint64_t geometry_revision = 0;

            // Top-level instances, copied into the acceleration structure.
            const AccelerationStructureInstance *instances = nullptr;
            uint32_t instance_count = 0;

            // Optional OMM binding.  Unsupported backends reject creation when
            // this is set rather than silently ignoring opacity semantics.
            OpacityMicromapDesc opacity_micromap;
        };

        class RHIAccelerationStructure
        {
        public:
            virtual ~RHIAccelerationStructure() {}
            virtual AccelerationStructureType type() const = 0;
            virtual const std::string &name() const = 0;
            virtual bool ready() const = 0;
            virtual bool compacted() const = 0;
            virtual uint64_t sizeBytes() const = 0;
            virtual uint64_t compactedSizeBytes() const = 0;
            virtual uint64_t buildRevision() const = 0;
            virtual RHIBuffer *sharedVertexBuffer() const = 0;
            virtual RHIBuffer *sharedIndexBuffer() const = 0;
            // Backend-neutral access to BVH metadata for portable ray-query
            // compute kernels. Null when a backend only exposes native AS handles.
            virtual RHIBuffer *metadataBuffer() const = 0;
            virtual RHIBuffer *primitiveBuffer() const = 0;
            virtual RHIBuffer *instanceBuffer() const = 0;
            virtual void *nativeHandle() const = 0;
        };

        struct RayTracingShaderGroupDesc
        {
            RayTracingShaderGroupType type = RayTracingShaderGroupType::General;
            ShaderStageDesc general_shader;
            ShaderStageDesc closest_hit_shader;
            ShaderStageDesc any_hit_shader;
            ShaderStageDesc intersection_shader;
            std::string name;
        };

        struct RayTracingPipelineDesc
        {
            std::vector<RayTracingShaderGroupDesc> shader_groups;
            ResourceLayoutDesc resource_layout;
            uint32_t max_recursion_depth = 1;
            RayTracingPipelineFlags flags = 0;
            std::string name;

            // Portable ray-query implementation used when native RT is absent.
            // The common upper pipeline supplies the same bindings and dispatch
            // dimensions for this compute kernel as for the hardware RT PSO.
            PipelineDesc fallback_compute;
        };

        class RHIRayTracingPipeline
        {
        public:
            virtual ~RHIRayTracingPipeline() {}
            virtual const std::string &name() const = 0;
            virtual bool hardware() const = 0;
            virtual const RayTracingPipelineDesc &desc() const = 0;
            virtual RHIResourceLayout *resourceLayout() const = 0;
            virtual RHIPipeline *portableComputePipeline() const = 0;
            virtual void *nativeHandle() const = 0;
        };

        class RHIShaderBindingTable
        {
        public:
            virtual ~RHIShaderBindingTable() {}
            virtual RHIBuffer *buffer() const = 0;
            virtual uint64_t rayGenOffset() const = 0;
            virtual uint64_t missOffset() const = 0;
            virtual uint64_t hitOffset() const = 0;
            virtual uint64_t callableOffset() const = 0;
            virtual uint64_t stride() const = 0;
            virtual uint32_t groupCount() const = 0;
        };

        class RHIShaderBindingTablePool
        {
        public:
            virtual ~RHIShaderBindingTablePool() {}
            virtual RHIShaderBindingTable *allocate(uint32_t first_group, uint32_t group_count) = 0;
            virtual void reset() = 0;
            virtual uint32_t capacity() const = 0;
        };

        using RHIBuildTicket = uint64_t;

        struct RayDispatchDesc
        {
            uint32_t width = 1;
            uint32_t height = 1;
            uint32_t depth = 1;
            RHIDescriptorSet *const *sets = nullptr;
            uint32_t set_count = 0;
            const void *push_constants = nullptr;
            uint32_t push_constant_size = 0;
            // Native TraceRaysIndirect takes launch dimensions. Portable compute
            // RayQueue takes workgroup counts (three uint32 values). No CPU mapping.
            RHIBuffer *indirect_buffer = nullptr;
            uint64_t indirect_offset = 0;
        };

        class IRHIRayTracing
        {
        public:
            virtual ~IRHIRayTracing() {}

            virtual const RayTracingCapabilities &capabilities() const = 0;
            virtual const char *lastError() const = 0;

            virtual RHIAccelerationStructure *CreateAccelerationStructure(const AccelerationStructureDesc &desc) = 0;
            virtual void DestroyAccelerationStructure(RHIAccelerationStructure *as) = 0;
            virtual bool BuildAccelStructure(RHICommandBuffer *cmd, RHIAccelerationStructure *as,
                                             AccelerationStructureBuildMode mode = AccelerationStructureBuildMode::Build) = 0;
            virtual RHIBuildTicket BuildAccelStructureAsync(RHIAccelerationStructure *as,
                                                            AccelerationStructureBuildMode mode = AccelerationStructureBuildMode::Build) = 0;
            virtual bool IsBuildComplete(RHIBuildTicket ticket) = 0;
            virtual bool WaitForBuild(RHIBuildTicket ticket) = 0;
            virtual bool CompactAccelStructure(RHICommandBuffer *cmd, RHIAccelerationStructure *as) = 0;
            virtual bool UpdateTLAS(RHICommandBuffer *cmd, RHIAccelerationStructure *tlas,
                                    const AccelerationStructureInstance *instances, uint32_t instance_count,
                                    AccelerationStructureBuildMode mode = AccelerationStructureBuildMode::Update) = 0;

            virtual RHIRayTracingPipeline *CreateRayTracingPipeline(const RayTracingPipelineDesc &desc) = 0;
            virtual void DestroyRayTracingPipeline(RHIRayTracingPipeline *pipeline) = 0;
            virtual RHIShaderBindingTablePool *CreateShaderBindingTablePool(RHIRayTracingPipeline *pipeline,
                                                                            uint32_t capacity) = 0;
            virtual void DestroyShaderBindingTablePool(RHIShaderBindingTablePool *pool) = 0;
            virtual bool TraceRay(RHICommandBuffer *cmd, RHIRayTracingPipeline *pipeline,
                                  RHIShaderBindingTable *sbt, const RayDispatchDesc &dispatch) = 0;
            virtual bool RayQueue(RHICommandBuffer *cmd, RHIRayTracingPipeline *pipeline,
                                  RHIShaderBindingTable *sbt, const RayDispatchDesc &dispatch) = 0;

            // Synchronous reference queries used by tooling, tests and the CPU
            // fallback.  They do not imply a GPU readback in the render path.
            virtual bool RayQuery(const RHIAccelerationStructure *tlas, const RT::Ray &ray, RT::Hit &hit) = 0;
            virtual bool RayAny(const RHIAccelerationStructure *tlas, const RT::Ray &ray) = 0;
        };

        // Creates the portable implementation associated with an existing RHI
        // device.  The device retains ownership; callers only use the interface.
        IRHIRayTracing *createSoftwareRayTracing(RHIDevice *device);

    } // namespace RHI
} // namespace Genesis

#endif // __GENESIS_RHI_RAY_TRACING_HPP__
