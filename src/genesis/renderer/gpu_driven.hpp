/*
 * Genesis Render - P1-5 GPU Driven indirect rendering and GPU frustum culling.
 *
 * Architecture:
 *   - Compute-capable backends (Vulkan, Metal, WebGPU):
 *       1. Uploads opaque batchable instances once per frame into a per-flight
 *          storage buffer (`GpuInstanceData`, 160 bytes/instance).
 *       2. Dispatches `scene/gpu_cull.comp` per view (main camera, editor camera,
 *          up to 4 CSM shadow cascades) outside render passes to perform sphere-
 *          frustum + optional max-distance culling, atomically increment each
 *          batch's `DrawIndexedIndirectCommand.instance_count`, and compact
 *          surviving instance indices into `GpuVisibleIndices`.
 *       3. Inserts explicit `ShaderWrite -> IndirectCommandRead / ShaderRead`
 *          barriers, then renders each `(GpuMesh*, Material*)` batch with a
 *          single `RHICommandBuffer::drawIndexedIndirect` call using
 *          `scene/pbr_mesh_instanced.vert` + `scene/pbr_mesh.frag` (or
 *          `scene/shadow_depth_instanced.vert` + `scene/shadow_depth.frag`).
 *   - OpenGL 4.1 compatibility fallback (no compute shaders / SSBOs):
 *       1. Runs the identical sphere-frustum culling + compaction on CPU.
 *       2. Packs surviving transforms into 128-instance std140 UBO chunks
 *          (16,384 bytes = GL 4.1 minimum `GL_MAX_UNIFORM_BLOCK_SIZE`) and
 *          writes `DrawIndexedIndirectCommand` entries to an indirect buffer.
 *       3. Draws each chunk through real `RHICommandBuffer::drawIndexedIndirect`
 *          (`glDrawElementsIndirect`).
 *       4. Reports `"cpu_cull_indirect"` in stats and capabilities without
 *          pretending to run GPU compute culling.
 */
#ifndef __GENESIS_GPU_DRIVEN_HPP__
#define __GENESIS_GPU_DRIVEN_HPP__

#include "renderer/frame_resources.hpp"
#include "renderer/pipeline_cache.hpp"
#include "renderer/render_scene.hpp"
#include "renderer/render_ubo.hpp"
#include "rhi/rhi.hpp"

#include <cstdint>
#include <functional>
#include <vector>

namespace Genesis
{
    namespace Render
    {
        static constexpr uint32_t kGpuDrivenMaxViewsPerFrame = 12;
        static constexpr uint32_t kGpuDrivenGlChunkCapacity = 128;

        struct alignas(16) GpuInstanceData
        {
            GpuMat4 model;
            GpuMat4 normal_matrix;
            GpuVec4 bounds_sphere; // xyz = world center, w = radius (<= 0 always visible)
            uint32_t batch_id = 0;
            uint32_t pick_id = 0;
            uint32_t flags = 0;
            uint32_t pad = 0;
        };
        static_assert(sizeof(GpuInstanceData) == 160, "GpuInstanceData std430 size must be 160 bytes");

        struct alignas(16) GpuBatchInfo
        {
            uint32_t first_visible_offset = 0;
            uint32_t max_instances = 0;
            uint32_t reserved0 = 0;
            uint32_t reserved1 = 0;
        };
        static_assert(sizeof(GpuBatchInfo) == 16, "GpuBatchInfo std430 size must be 16 bytes");

        struct alignas(16) GpuCullParamsUBO
        {
            GpuVec4 planes[6];
            uint32_t counts[4] = {0, 0, 0, 0};  // instance_count, batch_count, cull_enabled, cmd_base_index
            uint32_t offsets[4] = {0, 0, 0, 0}; // vis_base_index, 0, 0, 0
            GpuVec4 camera_max_dist;            // xyz = camera world pos, w = max cull distance (<=0 off)
        };
        static_assert(sizeof(GpuCullParamsUBO) == 144, "GpuCullParamsUBO std140 size must be 144 bytes");

        struct alignas(16) GpuInstancedChunkItem
        {
            GpuMat4 model;
            GpuMat4 normal_matrix;
        };
        static_assert(sizeof(GpuInstancedChunkItem) == 128, "GpuInstancedChunkItem size must be 128 bytes");

        struct alignas(16) GpuInstancedChunkUBO
        {
            GpuInstancedChunkItem items[kGpuDrivenGlChunkCapacity];
        };
        static_assert(sizeof(GpuInstancedChunkUBO) == 16384, "GpuInstancedChunkUBO must fit GL 4.1 16 KiB UBO");

        struct GpuDrivenBatch
        {
            GpuMesh *mesh = nullptr;
            Material *material = nullptr;
            uint32_t batch_id = 0;
            uint32_t first_visible_offset = 0;
            uint32_t instance_count = 0;
            uint32_t index_count = 0;
            RHI::IndexType index_type = RHI::IndexType::UInt32;
        };

        struct GpuDrivenPlan
        {
            std::vector<GpuDrivenBatch> batches;
            std::vector<GpuInstanceData> instances;
            std::vector<GpuBatchInfo> batch_infos;
            std::vector<RenderItem> fallback_items;

            bool hasBatches() const { return !batches.empty() && !instances.empty(); }
            void clear()
            {
                batches.clear();
                instances.clear();
                batch_infos.clear();
                fallback_items.clear();
            }

            static bool eligible(const RenderItem &item);

            // Groups eligible opaque RenderItems by (GpuMesh*, Material*).
            // Groups with size >= min_batch_size enter GPU Driven indirect batches;
            // smaller groups, skinned/override meshes, or skipped materials stay in
            // `fallback_items` for the standard per-draw path.
            static GpuDrivenPlan build(const std::vector<RenderItem> &opaque_items,
                                       uint32_t min_batch_size = 2,
                                       const std::function<bool(const Material &)> &skip_material = nullptr);
        };

        struct GpuCullViewResult
        {
            bool valid = false;
            bool compute_path = false;
            uint32_t view_slot = 0;
            uint32_t cmd_base_index = 0;
            uint32_t vis_base_index = 0;
            uint32_t submitted_instances = 0;
            uint32_t visible_instances = 0;
            uint32_t culled_instances = 0;
            uint32_t indirect_draws = 0;
            uint32_t visible_triangles = 0;

            struct GlChunk
            {
                uint32_t batch_id = 0;
                uint32_t ubo_offset = 0;
                uint64_t indirect_offset = 0;
                uint32_t instance_count = 0;
            };
            std::vector<GlChunk> gl_chunks;
        };

        // Pure CPU helper mirroring `scene/gpu_cull.comp` sphere-frustum + distance culling.
        bool sphereIntersectsCullVolume(const Math::Frustum &frustum, const Math::Vec3 &center, float radius,
                                        const Math::Vec3 &camera_pos, float max_distance);

        // Computes the 8 world-space frustum corners:
        // [0..3] = near (BL, BR, TR, TL), [4..7] = far (BL, BR, TR, TL).
        void computeFrustumCorners(const Math::Mat4 &inv_view_projection, bool depth_zero_to_one,
                                   Math::Vec3 out_corners[8]);

        struct CullQueueStats
        {
            uint32_t dispatches = 0;       // both graphics and independent compute
            uint32_t async_dispatches = 0;
            uint32_t submissions = 0;      // each accepted batch attaches one GPU wait
            uint32_t cpu_views = 0;
            const char *path = "idle";
            const char *reason = "No eligible GPU Driven views.";
        };

        class GpuDrivenRenderer
        {
        public:
            GpuDrivenRenderer() = default;
            ~GpuDrivenRenderer();

            bool initialize(RHI::RHIDevice *device, FrameAllocator *frames, PipelineCache *pipelines,
                            RHI::RHIResourceLayout *mesh_layout);
            void shutdown();

            bool ready() const { return initialized_; }
            bool usesComputePath() const { return compute_path_; }
            const char *pathName() const
            {
                if (!initialized_) return "off";
                return compute_path_ ? "gpu_compute_indirect" : "cpu_cull_indirect";
            }

            void beginFrame(uint32_t slot, bool request_async = false);
            const CullQueueStats &queueStats() const { return queue_stats_; }

            // Uploads instance & batch buffers for `plan` into the active flight slot.
            bool uploadPlan(const GpuDrivenPlan &plan);

            // Records GPU compute culling (Vulkan/Metal/WebGPU) or CPU compaction +
            // indirect command preparation (OpenGL 4.1 fallback) for one view.
            // Must be called OUTSIDE any active render pass.
            GpuCullViewResult cullView(RHI::RHICommandBuffer *cmd, const GpuDrivenPlan &plan,
                                       const Math::Frustum &frustum, const Math::Vec3 &camera_pos,
                                       bool cull_enabled, float max_distance);

            // Flushes the view batch with one GPU signal/wait, or emits inline
            // ShaderWrite -> IndirectCommandRead / ShaderRead barriers after
            // one or more cullView() dispatches and before entering render passes.
            void insertPostCullBarriers(RHI::RHICommandBuffer *cmd);

            PipelineKey opaqueKey(const Material &material, bool wireframe, RHI::PixelFormat color_format,
                                  RHI::PixelFormat depth_format, bool compact = false) const;
            PipelineKey shadowKey(RHI::PixelFormat color_format, RHI::PixelFormat depth_format) const;

            // Draws all opaque batches for a culled view inside an active render pass.
            // Returns the number of indirect draw calls issued.
            uint32_t drawOpaqueBatches(RHI::RHICommandBuffer *cmd, const GpuDrivenPlan &plan,
                                       const GpuCullViewResult &view, RenderScene &scene,
                                       RHI::RHIDescriptorSet *scene_set,
                                       uint32_t view_offset, uint32_t lights_offset, uint32_t env_offset,
                                       const std::function<uint32_t(Material &)> &material_offset_fn,
                                       RHI::PixelFormat color_format, RHI::PixelFormat depth_format,
                                       bool wireframe, uint32_t &triangles_out, bool compact = false);

            // Draws all batches into a shadow cascade target inside an active render pass.
            // Returns the number of indirect draw calls issued.
            uint32_t drawShadowBatches(RHI::RHICommandBuffer *cmd, const GpuDrivenPlan &plan,
                                       const GpuCullViewResult &view, const Math::Mat4 &light_vp,
                                       RHI::PixelFormat color_format, RHI::PixelFormat depth_format);

            // Diagnostic accessors used by automated tests (e.g., indirect buffer readback).
            RHI::RHIBuffer *currentIndirectBuffer() const;
            RHI::RHIBuffer *currentVisibleBuffer() const;
            uint64_t gpuMemoryBytes() const;

        private:
            struct FlightSlot
            {
                RHI::RHIBuffer *params_buf = nullptr;
                uint32_t params_stride = 0;
                RHI::RHIBuffer *instance_buf = nullptr;
                RHI::RHIBuffer *batch_buf = nullptr;
                RHI::RHIBuffer *indirect_buf = nullptr;
                RHI::RHIBuffer *visible_buf = nullptr;
                RHI::RHIDescriptorSet *cull_set = nullptr;
                RHI::RHIDescriptorSet *mesh_draw_set = nullptr;
                RHI::RHIDescriptorSet *shadow_draw_set = nullptr;
                uint32_t instance_capacity = 0;
                uint32_t batch_capacity = 0;
                uint32_t gl_indirect_capacity = 0;
            };

            bool ensureComputeCapacity(FlightSlot &s, uint32_t instances, uint32_t batches);
            bool ensureGlIndirectCapacity(FlightSlot &s, uint32_t needed_cmds);
            void releaseSlot(FlightSlot &s, bool defer);

            RHI::RHIDevice *device_ = nullptr;
            FrameAllocator *frames_ = nullptr;
            PipelineCache *pipelines_ = nullptr;
            bool initialized_ = false;
            bool compute_path_ = false;

            RHI::RHIResourceLayout *cull_layout_ = nullptr;
            RHI::RHIPipeline *cull_pipeline_ = nullptr;
            RHI::RHIResourceLayout *mesh_instanced_layout_ = nullptr;
            RHI::RHIResourceLayout *shadow_instanced_layout_ = nullptr;

            // OpenGL fallback reuses immutable descriptor sets pointing to FrameAllocator::uniformBuffer().
            RHI::RHIDescriptorSet *gl_mesh_chunk_set_ = nullptr;
            RHI::RHIDescriptorSet *gl_shadow_chunk_set_ = nullptr;

            std::vector<FlightSlot> slots_;
            uint32_t active_slot_ = 0;
            uint32_t next_view_slot_ = 0;
            uint32_t gl_indirect_cursor_ = 0;
            struct Dispatch { uint32_t offset, groups; };
            Dispatch pending_[kGpuDrivenMaxViewsPerFrame]{};
            uint32_t pending_count_ = 0, flushed_views_ = 0;
            bool request_async_ = false;
            CullQueueStats queue_stats_;
            void recordCull(RHI::RHICommandBuffer *cmd, const Dispatch &dispatch);
        };

    } // namespace Render
} // namespace Genesis

#endif /* __GENESIS_GPU_DRIVEN_HPP__ */
