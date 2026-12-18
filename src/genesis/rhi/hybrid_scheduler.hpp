/*
 * Genesis Render - platform-independent hybrid pass scheduling
 *
 * Passes may be recorded independently on CPU worker threads. Explicitly
 * independent, buffer-only compute producers may use a second queue. All
 * dependent or unsupported work retains deterministic serial playback.
 */
#ifndef __GENESIS_HYBRID_SCHEDULER_HPP__
#define __GENESIS_HYBRID_SCHEDULER_HPP__

#include "rhi/rhi_raytracing.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace Genesis
{
    namespace RHI
    {
        enum class RHIQueueClass : uint32_t
        {
            Graphics = 0,
            RayTracing,
            Compute,
        };

        struct PassBufferRead
        {
            RHIBuffer *buffer = nullptr;
            BufferAccess access = BufferAccess::ShaderRead;
        };

        struct PassBufferWrite
        {
            RHIBuffer *buffer = nullptr;
            BufferAccess access = BufferAccess::ShaderWrite;
        };

        struct PassTextureRead
        {
            RHITexture *texture = nullptr;
            TextureLayout layout = TextureLayout::ShaderReadOnlyOptimal;
            uint32_t base_mip = 0;
            uint32_t mip_count = ~0u;
            uint32_t base_layer = 0;
            uint32_t layer_count = ~0u;
        };

        struct PassTextureWrite
        {
            RHITexture *texture = nullptr;
            TextureLayout layout = TextureLayout::General;
            uint32_t base_mip = 0;
            uint32_t mip_count = ~0u;
            uint32_t base_layer = 0;
            uint32_t layer_count = ~0u;
        };

        struct PassDesc
        {
            std::string name;
            RHIQueueClass queue = RHIQueueClass::Graphics;
            // Names may refer to passes added later.  Duplicate edges are ignored.
            std::vector<std::string> dependencies;

            // Texture ranges are tracked independently per mip/layer.  ~0u means
            // all remaining levels/layers; overlapping write declarations win the
            // layout for that subresource within the pass.
            std::vector<PassTextureRead> read_textures;
            std::vector<PassTextureWrite> write_textures;
            std::vector<PassBufferRead> read_buffers;
            std::vector<PassBufferWrite> write_buffers;

            // Caller guarantees complete declarations, immutable inputs and
            // flight-local outputs independent of external GPU work. The
            // scheduler additionally checks history, dependencies and commands.
            bool independent_compute = false;
        };

        //------------------------------------------------------------------
        // Deferred command buffer
        //------------------------------------------------------------------
        // All RHI object pointers remain non-owning.  Scalars and structs are
        // copied; pointed-to command data listed below is deep-copied at record
        // time.  begin/end delimit deferred recording and are not replayed.
        class DeferredRHICommandBuffer : public RHICommandBuffer
        {
        public:
            explicit DeferredRHICommandBuffer(IRHIRayTracing *ray_tracing = nullptr);
            ~DeferredRHICommandBuffer() override;

            DeferredRHICommandBuffer(const DeferredRHICommandBuffer &) = delete;
            DeferredRHICommandBuffer &operator=(const DeferredRHICommandBuffer &) = delete;

            void begin(CommandBufferUsage usage) override;
            void end() override;

            void beginRenderPass(RHIRenderPass *pass, RHIFramebuffer *fb,
                                 const RenderPassBeginInfo &info) override;
            void endRenderPass() override;

            void bindPipeline(RHIPipeline *pipeline) override;
            void bindVertexBuffer(RHIBuffer *buffer, uint64_t offset = 0) override;
            void bindIndexBuffer(RHIBuffer *buffer, IndexType type, uint64_t offset = 0) override;

            // Descriptor pointer arrays and dynamic offsets are deep-copied.
            void bindDescriptorSets(RHIPipeline *pipeline,
                                    RHIDescriptorSet *const *sets, uint32_t set_count,
                                    const uint32_t *dynamic_offsets, uint32_t offset_count) override;
            // Push constant bytes are deep-copied.
            void setPushConstants(const void *data, uint32_t size) override;

            void setViewport(const Viewport &vp) override;
            void setScissor(const Rect2D &rect) override;

            void draw(uint32_t vertex_count, uint32_t first_vertex = 0,
                      uint32_t instance_count = 1, uint32_t first_instance = 0) override;
            void drawIndexed(uint32_t index_count, uint32_t first_index = 0,
                             int32_t vertex_offset = 0,
                             uint32_t instance_count = 1, uint32_t first_instance = 0) override;
            void drawIndirect(RHIBuffer *indirect_buffer, uint64_t offset, uint32_t draw_count = 1,
                              uint32_t stride = sizeof(DrawIndirectCommand)) override;
            void drawIndexedIndirect(RHIBuffer *indirect_buffer, uint64_t offset, uint32_t draw_count = 1,
                                     uint32_t stride = sizeof(DrawIndexedIndirectCommand)) override;
            void drawMeshTasks(uint32_t group_x, uint32_t group_y = 1, uint32_t group_z = 1) override;
            void drawMeshTasksIndirect(RHIBuffer *indirect_buffer, uint64_t offset, uint32_t draw_count = 1,
                                       uint32_t stride = sizeof(DrawMeshTasksIndirectCommand)) override;

            bool dispatchIndirect(RHIBuffer *args, uint64_t offset) override;
            void dispatch(uint32_t group_x, uint32_t group_y = 1, uint32_t group_z = 1) override;
            void bufferBarrier(RHIBuffer *buffer, BufferAccess before, BufferAccess after) override;

            void copyBufferToBuffer(RHIBuffer *src, uint64_t src_offset,
                                    RHIBuffer *dst, uint64_t dst_offset, uint64_t size) override;
            void copyBufferToImage(RHIBuffer *src, RHITexture *dst,
                                   const BufferImageCopy &region) override;
            void copyImageToBuffer(RHITexture *src, RHIBuffer *dst,
                                   const BufferImageCopy &region) override;
            // TextureBarrier array storage is deep-copied; texture handles are not owned.
            void pipelineBarrier(const TextureBarrier *barriers, uint32_t count) override;
            void generateMipmaps(RHITexture *texture) override;

            void blitImage(RHITexture *src, uint32_t src_mip, RHITexture *dst, uint32_t dst_mip,
                           uint32_t src_layer, uint32_t dst_layer, uint32_t layer_count,
                           bool linear_filter) override;

            // Synchronous readback cannot be deferred.  It records an error and returns false.
            bool readImagePixels(RHITexture *src, uint32_t mip, uint32_t layer,
                                 void *dst, uint32_t dst_size_bytes) override;
            // A deferred command buffer has no backend native handle.
            void *nativeHandle() const override;

            //------------------------------------------------------------------
            // Deferred equivalents of IRHIRayTracing command-buffer operations.
            // The IRHIRayTracing pointer is supplied at construction.  UpdateTLAS
            // deep-copies instances; traceRay/rayQueue deep-copy descriptor arrays
            // and push constants in RayDispatchDesc.
            //------------------------------------------------------------------
            bool buildAccelerationStructure(RHIAccelerationStructure *as,
                                            AccelerationStructureBuildMode mode = AccelerationStructureBuildMode::Build);
            bool compactAccelerationStructure(RHIAccelerationStructure *as);
            bool updateTLAS(RHIAccelerationStructure *tlas,
                            const AccelerationStructureInstance *instances, uint32_t instance_count,
                            AccelerationStructureBuildMode mode = AccelerationStructureBuildMode::Update);
            bool traceRay(RHIRayTracingPipeline *pipeline, RHIShaderBindingTable *sbt,
                          const RayDispatchDesc &dispatch);
            bool rayQueue(RHIRayTracingPipeline *pipeline, RHIShaderBindingTable *sbt,
                          const RayDispatchDesc &dispatch);

            // Replays into an already-begun real command buffer.  Playback may be
            // repeated, but neither playback nor recording is concurrent-safe on
            // the same DeferredRHICommandBuffer instance.
            bool playback(RHICommandBuffer *command_buffer);

            size_t commandCount() const { return commands_.size(); }
            bool recording() const { return recording_; }
            bool ended() const { return ended_; }
            bool valid() const { return error_.empty(); }
            const char *lastError() const { return error_.empty() ? playback_error_.c_str() : error_.c_str(); }

        private:
            using DeferredCommand = std::function<bool(RHICommandBuffer *)>;

            friend class HybridScheduler;
            bool append(DeferredCommand command, bool compute_compatible = false);
            bool compute_only_ = true;
            bool bound_compute_ = false; // eligible for independent buffer-only compute
            bool has_compute_pipeline_ = false;
            uint32_t dispatches_ = 0;
            bool fail(const std::string &message);
            bool failPlayback(const std::string &message);
            bool canRecord();
            bool copyRayDispatch(const RayDispatchDesc &dispatch,
                                 std::vector<RHIDescriptorSet *> &sets,
                                 std::vector<uint8_t> &push_constants);
            bool rayTracingAvailable();

            IRHIRayTracing *ray_tracing_ = nullptr;
            std::vector<DeferredCommand> commands_;
            std::string error_;          // recording errors; invalidates the recording
            std::string playback_error_; // transient target/backend errors; retry is allowed
            bool recording_ = false;
            bool ended_ = false;
            bool inside_render_pass_ = false;
        };

        //------------------------------------------------------------------
        // Hybrid scheduler
        //------------------------------------------------------------------
        struct HybridSchedulerStats
        {
            // Schedule properties from the latest successful compile.
            uint32_t pass_count = 0;
            uint32_t automatic_dependency_count = 0;

            // Counts from the latest execute attempt (including a partial failure).
            uint32_t executed_pass_count = 0;
            uint32_t executed_command_count = 0;
            uint32_t queue_switch_count = 0;
            uint32_t automatic_buffer_barrier_count = 0;
            uint32_t automatic_texture_barrier_count = 0;
            uint32_t pipeline_barrier_call_count = 0;
            uint64_t successful_execution_count = 0; // cumulative until clear()

            // Queue switches above are logical. Count only accepted submissions here.
            uint32_t async_submissions = 0;
            uint32_t async_dispatches = 0;
            bool serial_physical_queue_fallback = true;
        };

        class HybridScheduler
        {
        public:
            explicit HybridScheduler(IRHIRayTracing *ray_tracing = nullptr);
            ~HybridScheduler();

            HybridScheduler(const HybridScheduler &) = delete;
            HybridScheduler &operator=(const HybridScheduler &) = delete;

            // Adds a pass and returns its private deferred command buffer.  The
            // caller must begin(), record, and end() it.  Distinct returned command
            // buffers may be recorded concurrently after all worker threads have
            // received their pointers; scheduler mutation itself is single-threaded.
            DeferredRHICommandBuffer *addPass(const PassDesc &desc);
            DeferredRHICommandBuffer *commandBuffer(const std::string &pass_name);
            size_t passCount() const { return passes_.size(); }

            // Stable topological sort: ties retain pass insertion order.  RAW, WAR
            // and WAW resource hazards add dependencies without reordering this sort.
            bool compile();

            // Inserts automatic resource barriers and plays back each pass
            // in dependency order.  The caller owns begin/end and submission of cmd.
            // Access history is retained across execute calls; external untracked
            // GPU writes/layout changes still require explicit synchronization.
            bool execute(RHICommandBuffer *cmd);

            void clear();
            const char *lastError() const { return error_.c_str(); }
            const HybridSchedulerStats &stats() const { return stats_; }
            const std::vector<std::string> &executionOrder() const { return execution_order_; }
            bool serialPhysicalQueueFallback() const { return stats_.serial_physical_queue_fallback; }

        private:
            struct BufferUse
            {
                RHIBuffer *buffer = nullptr;
                uint32_t read_accesses = 0;
                uint32_t write_accesses = 0;
            };

            // Normalized to exactly one mip/layer so disjoint ranges never share state.
            struct TextureUse
            {
                RHITexture *texture = nullptr;
                TextureLayout layout = TextureLayout::General;
                uint32_t mip = 0;
                uint32_t layer = 0;
                bool read = false;
                bool write = false;
            };

            struct BufferState
            {
                uint32_t read_accesses = 0;
                uint32_t write_accesses = 0;
            };

            struct TextureState
            {
                TextureLayout layout = TextureLayout::Undefined;
                bool read = false;
                bool write = false;
            };

            struct Pass
            {
                PassDesc desc;
                std::unique_ptr<DeferredRHICommandBuffer> command_buffer;
                std::vector<BufferUse> buffers;
                std::vector<TextureUse> textures;
            };

            bool normalizeResources(Pass &pass);
            bool fail(const std::string &message);
            void resetExecutionStats();

            IRHIRayTracing *ray_tracing_ = nullptr;
            std::vector<std::unique_ptr<Pass>> passes_;
            std::vector<std::string> execution_order_;
            HybridSchedulerStats stats_;
            std::string error_;
            // Physical access history survives execute() boundaries.  This is
            // required when the same schedule is replayed into one command stream.
            std::unordered_map<RHIBuffer *, BufferState> buffer_states_;
            std::unordered_map<RHITexture *, TextureLayout> texture_initial_layouts_;
            std::unordered_map<RHITexture *, std::unordered_map<uint64_t, TextureState>> texture_states_;
        };

    } // namespace RHI
} // namespace Genesis

#endif // __GENESIS_HYBRID_SCHEDULER_HPP__
