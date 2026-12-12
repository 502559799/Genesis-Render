/*
 * Genesis Render - FrameGraph (Filament-style dynamic render graph)
 *
 * Why this module exists
 * ----------------------
 * The legacy forward renderer records passes imperatively inside
 * FrameExecutor.  This module adds an explicit, data-driven description of a
 * frame: passes declare the resources they read and write, the graph is
 * *compiled* every frame (or whenever settings change), which
 *
 *   1. culls passes whose output is never consumed by a side-effecting pass,
 *   2. orders the remaining passes from resource producer -> consumer,
 *   3. computes resource lifetimes and aliases transient textures whose
 *      lifetimes do not overlap into the same GPU allocation (resource pool),
 *   4. creates the matching render passes / framebuffers and executes the
 *      graph with explicit render-pass begin/end and layout transitions.
 *
 * The graph only depends on the RHI abstraction (`rhi/rhi.hpp`); it knows
 * nothing about ECS, materials or the FrameExecutor.  Engine-specific draw
 * code is supplied as the execute callback of each pass, so the same graph
 * can drive a full frame, an offscreen effect chain or a headless test.
 *
 * Resource model
 * --------------
 *  - Transient textures are declared with createTexture(): the graph owns
 *    the RHITexture and pools it across recompilations/frames.
 *  - External textures (the camera HDR target, the swapchain/capture target,
 *    a shadow map owned by a RenderSystem effect) are imported with
 *    importTexture(); the graph never destroys them.
 *
 * Pass kinds
 * ----------
 *  - Raster pass: at least one color/depth attachment is declared.  The graph
 *    begins the RHI render pass before invoking the callback and ends it
 *    afterwards.  The callback only has to bind pipelines and draw.
 *  - Callback pass: no attachments.  Useful for compute/transfers or for
 *    engine code that manages an imported (e.g. swapchain) render pass itself.
 *
 * Threading: render thread only, same as the rest of the RHI.
 */
#ifndef __GENESIS_FRAMEGRAPH_H__
#define __GENESIS_FRAMEGRAPH_H__

#include "rhi/rhi.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace Genesis
{
    namespace FrameGraph
    {
        using ResourceId = uint32_t;
        using PassId = uint32_t;
        static constexpr ResourceId INVALID_RESOURCE = 0xFFFFFFFFu;
        static constexpr PassId INVALID_PASS = 0xFFFFFFFFu;

        // How a pass accesses a resource.
        enum class Access : uint32_t
        {
            Sample = 0,   // shader sampled image
            ColorWrite,   // color render-target attachment
            DepthWrite,   // read-write depth attachment (clear/load + store)
            DepthRead,    // depth attachment, depth write disabled
            CopySrc,      // blit / readback source
            CopyDst,      // blit / upload destination
            Storage       // storage image / buffer read-write (compute)
        };

        // Descriptor for a transient graph texture.  Width/height of 0 mean
        // "the graph extent times scale" (rounded to >=1).
        struct TextureDesc
        {
            std::string name = "fg.tex";
            RHI::PixelFormat format = RHI::PixelFormat::RGBA8_UNORM;
            uint32_t width = 0;
            uint32_t height = 0;
            float scale = 1.0f;
            uint32_t array_layers = 1;
            uint32_t mip_levels = 1;
            bool cube = false;
            bool depth = false; // hint: pick the device depth format
            bool storage = false;
            bool transfer_src = true; // allow readback / blit source by default
            // Usage bits are normally inferred from pass declarations during
            // compile(); this field accumulates them and can also seed extras.
            // Values are RHI::TextureUsageFlagBits OR-ed together.
            uint32_t usage = 0;
        };

        struct ClearColor
        {
            float r = 0.0f, g = 0.0f, b = 0.0f, a = 1.0f;
        };

        class FrameGraph;
        struct PassNode;
        struct ResourceNode;

        // Resolved resource information handed to a pass callback.
        struct ResourceView
        {
            ResourceId id = INVALID_RESOURCE;
            RHI::RHITexture *texture = nullptr;
            uint32_t width = 0;
            uint32_t height = 0;
            RHI::PixelFormat format = RHI::PixelFormat::Undefined;
            bool external = false;
            // Graph-managed render pass / framebuffer for the pass being
            // executed (only valid inside a raster pass callback).
            RHI::RHIRenderPass *render_pass = nullptr;
            RHI::RHIFramebuffer *framebuffer = nullptr;
        };

        struct ExecuteContext
        {
            FrameGraph *graph = nullptr;
            RHI::RHIDevice *device = nullptr;
            RHI::RHICommandBuffer *cmd = nullptr;
            PassId pass = INVALID_PASS;
            uint32_t width = 1;
            uint32_t height = 1;

            ResourceView get(ResourceId id) const;
            // Graph extent-relative dimensions for size 0 declarations.
            void viewport(float &x, float &y, float &w, float &h) const { x = 0; y = 0; w = (float)width; h = (float)height; }
        };

        using ExecuteFn = std::function<void(const ExecuteContext &)>;
        using SetupFn = std::function<void(class PassBuilder &)>;

        //------------------------------------------------------------------
        // PassBuilder - returned by FrameGraph::addPass().  Methods mirror
        // Filament's builder: declare dependencies, then set the execute fn.
        //------------------------------------------------------------------
        class PassBuilder
        {
        public:
            PassBuilder(FrameGraph *graph, PassId id) : graph_(graph), id_(id) {}

            // Declares a shader-sampled / copy-source read.  Creates the
            // producer -> this pass ordering edge.
            PassBuilder &read(ResourceId resource, Access access = Access::Sample);

            // Declares a write (color/depth/storage/copy destination) without
            // making the graph own a render pass for it.  Used by "callback"
            // passes whose engine code begins/ends its own RHI render pass.
            // Raster passes should prefer writeColor()/writeDepth().
            PassBuilder &write(ResourceId resource, Access access = Access::ColorWrite);

            // Declares a color attachment write.  `slot` is the MRT slot.
            // load=Clear uses clear_value; Load preserves previous content.
            PassBuilder &writeColor(ResourceId resource, uint32_t slot = 0,
                                    RHI::LoadOp load = RHI::LoadOp::Clear,
                                    ClearColor clear = ClearColor{});

            // Declares the depth-stencil attachment.
            PassBuilder &writeDepth(ResourceId resource,
                                    RHI::LoadOp load = RHI::LoadOp::Clear,
                                    float clear_depth = 1.0f,
                                    RHI::LoadOp stencil_load = RHI::LoadOp::DontCare);

            // Marks the pass as externally observable (present, readback,
            // UI composition).  Side-effect passes are never culled.
            PassBuilder &sideEffect(bool enabled = true);

            // Enables/disables the pass without rebuilding the graph.
            // Disabled passes are skipped (and can make their producers
            // culled on the next compile).
            PassBuilder &enabled(bool value);

            PassBuilder &execute(ExecuteFn fn);

            PassId id() const { return id_; }

        private:
            FrameGraph *graph_;
            PassId id_;
        };

        //------------------------------------------------------------------
        // Debug / introspection
        //------------------------------------------------------------------
        struct PassDebugInfo
        {
            PassId id;
            std::string name;
            int32_t execution_order = -1; // -1 when culled/disabled
            bool side_effect = false;
            bool enabled = true;
            bool culled = false;
            bool raster = false;
            double record_cpu_ms = 0.0; // CPU time spent recording its callback last frame
            std::vector<ResourceId> reads;
            struct Attachment { ResourceId resource; uint32_t slot; bool depth; RHI::LoadOp load; };
            std::vector<Attachment> writes;
        };

        struct ResourceDebugInfo
        {
            ResourceId id;
            std::string name;
            bool external = false;
            bool transient_pooled = false;
            RHI::PixelFormat format = RHI::PixelFormat::Undefined;
            uint32_t width = 0, height = 0;
            int32_t first_pass = -1; // execution order index
            int32_t last_pass = -1;
            uint32_t pool_slot = 0;
            RHI::RHITexture *texture = nullptr;
        };

        //------------------------------------------------------------------
        // FrameGraph
        //
        // Typical per-frame usage:
        //   fg.reset();                       // clear declarations, keep pool
        //   auto scene = fg.importTexture(...);
        //   fg.addPass("shadow").writeDepth(shadow).execute(...);
        //   ...
        //   if (!fg.compile()) return;
        //   fg.execute(cmd);
        //------------------------------------------------------------------
        class FrameGraph
        {
        public:
            explicit FrameGraph(RHI::RHIDevice *device);
            ~FrameGraph();

            FrameGraph(const FrameGraph &) = delete;
            FrameGraph &operator=(const FrameGraph &) = delete;

            void setDevice(RHI::RHIDevice *device) { device_ = device; }
            RHI::RHIDevice *device() const { return device_; }

            // Default extent used by scale/size-0 textures and contexts.
            void setExtent(uint32_t width, uint32_t height);
            uint32_t width() const { return extent_w_; }
            uint32_t height() const { return extent_h_; }

            // ---- declaration (record phase) ----
            // Creates a graph-owned transient texture description.  The GPU
            // allocation is deferred until compile/execute and pooled.
            ResourceId createTexture(const TextureDesc &desc);
            // Imports an externally owned texture (camera target, swapchain
            // depth, persistent effect texture).  `format` is inferred from
            // the texture when left Undefined.
            ResourceId importTexture(const std::string &name, RHI::RHITexture *texture,
                                     bool depth = false, RHI::PixelFormat format = RHI::PixelFormat::Undefined);

            // Returns a stable builder reference owned by the graph; chain
            // calls directly or keep the reference for conditional setup
            // before the next addPass():
            //   auto& p = fg.addPass("x"); p.read(a); p.execute(fn);
            PassBuilder &addPass(const std::string &name);

            // Removes all per-frame passes/resources.  Pooled GPU textures and
            // the framebuffer cache survive so recompilation does not churn
            // allocations while frames may still be in flight.
            void reset();

            // Compiles the current declaration: cull + order + lifetime/pool
            // planning + GPU resource/framebuffer realization.  Returns false
            // (and logs) on an invalid graph (missing producers, cycles).
            bool compile();

            // Records the compiled graph into `cmd`.  The command buffer must
            // already be begun.  Graph-managed raster passes begin/end their
            // own RHI render pass; callback passes manage theirs.
            void execute(RHI::RHICommandBuffer *cmd);

            // Associates a group of physical passes with its visual graph node.
            void setRecordingNode(uint32_t id) { recording_node_ = id; }
            const std::string *executingName() const { return executing_name_; }
            uint32_t executingNode() const { return executing_node_; }

            // Waits for the device, destroys pooled textures and cached
            // framebuffers.  Call on resize / shutdown.
            void releaseGPU();

            // Evicts any cached framebuffer referencing `texture` (call before
            // an external or retired texture is destroyed).
            void invalidateTexture(RHI::RHITexture *texture);

            // Destroys retired pool textures once the caller has ensured the
            // GPU is idle (e.g. during RenderSystem::resize).
            void flushRetired();

            // ---- introspection (valid after compile) ----
            const std::vector<PassDebugInfo> &passInfos() const { return debug_passes_; }
            const std::vector<ResourceDebugInfo> &resourceInfos() const { return debug_resources_; }
            std::string toDot() const;
            uint32_t compiledPassCount() const { return live_count_; }
            uint32_t pooledAllocationCount() const;
            uint64_t compiledFrame() const { return compiled_frame_; }

            // Resolved texture for a resource after compile (nullptr otherwise).
            RHI::RHITexture *texture(ResourceId id) const;
            uint32_t resourceWidth(ResourceId id) const;
            uint32_t resourceHeight(ResourceId id) const;

            // Total CPU record time of the last execute() call (ms).
            double lastExecuteCpuMs() const { return last_execute_ms_; }

        private:
            uint32_t recording_node_ = 0, executing_node_ = 0;
            const std::string *executing_name_ = nullptr;
            friend class PassBuilder;
            friend struct ExecuteContext;

            struct Resource
            {
                TextureDesc desc;
                bool external = false;
                RHI::RHITexture *external_texture = nullptr;
                // planning output
                PassId producer = INVALID_PASS;
                std::vector<PassId> readers;
                int32_t life_first = -1;
                int32_t life_last = -1;
                uint32_t pool_slot = 0;
                bool planned = false;
                // realized
                RHI::RHITexture *real_texture = nullptr;
                uint32_t real_w = 0, real_h = 0;
            };

            struct ColorAttachment
            {
                ResourceId resource = INVALID_RESOURCE;
                uint32_t slot = 0;
                RHI::LoadOp load = RHI::LoadOp::Clear;
                ClearColor clear{};
            };
            struct DepthAttachment
            {
                ResourceId resource = INVALID_RESOURCE;
                RHI::LoadOp load = RHI::LoadOp::Clear;
                float clear_depth = 1.0f;
                RHI::LoadOp stencil_load = RHI::LoadOp::DontCare;
            };

            struct Pass
            {
                // One declared read; `producer` is captured at read() time so
                // that later passes reusing (writing) the same transient
                // resource for ping-pong do not retarget this edge.
                struct ReadDep
                {
                    ResourceId resource = INVALID_RESOURCE;
                    Access access = Access::Sample;
                    PassId producer = INVALID_PASS;
                };
                std::string name;
                uint32_t node = 0;
                std::vector<ReadDep> reads;
                std::vector<ResourceId> generic_writes; // dependency-only writes (callback passes)
                std::vector<ColorAttachment> colors;
                DepthAttachment depth;
                bool has_depth = false;
                bool side_effect = false;
                bool enabled = true;
                ExecuteFn execute;

                // compile output
                bool reachable = false;
                bool culled = true;
                int32_t order = -1;
                bool raster = false;

                // realized render pass / framebuffer cache key
                RHI::RHIRenderPass *rp = nullptr;
                RHI::RHIFramebuffer *fb = nullptr;
                std::vector<RHI::RHITexture *> fb_textures;
                uint64_t fb_key = 0;
                double record_cpu_ms = 0.0;
            };

            // One reusable physical texture slot.
            struct PoolSlot
            {
                RHI::RHITexture *texture = nullptr;
                RHI::PixelFormat format = RHI::PixelFormat::Undefined;
                uint32_t w = 0, h = 0, layers = 1, mips = 1;
                bool depth = false;
                uint32_t usage = 0;
            };

            RHI::RHIDevice *device_ = nullptr;
            uint32_t extent_w_ = 1, extent_h_ = 1;
            uint64_t compiled_frame_ = 0;
            uint32_t live_count_ = 0;
            double last_execute_ms_ = 0.0;

            std::vector<std::unique_ptr<Resource>> resources_;
            std::vector<std::unique_ptr<Pass>> passes_;
            // Free-lists recycling Resource/Pass/PassBuilder heap objects across
            // per-frame reset() calls so steady-state graph recording avoids
            // heap churn while preserving internal vector capacities.
            std::vector<std::unique_ptr<Resource>> free_resources_;
            std::vector<std::unique_ptr<Pass>> free_passes_;
            // Stable builder handles returned by addPass() (reference stays
            // valid until reset(); unique_ptr avoids vector-reallocation dangle).
            std::vector<std::unique_ptr<PassBuilder>> builder_keepers_;
            std::vector<std::unique_ptr<PassBuilder>> free_builders_;
            std::vector<PassId> order_; // live pass ids in execution order
            std::vector<PoolSlot> slots_;
            // Framebuffers are cached for the graph lifetime and released in
            // releaseGPU(); keys embed attachment texture pointers + descs.
            struct FBCacheEntry
            {
                uint64_t key = 0;
                RHI::RHIRenderPass *rp = nullptr;
                RHI::RHIFramebuffer *fb = nullptr;
                std::vector<RHI::RHITexture *> textures;
            };
            std::vector<FBCacheEntry> fb_cache_;

            // Textures replaced by a different pool desc; kept alive until
            // releaseGPU() (waitIdle) to avoid destroying in-flight resources.
            std::vector<RHI::RHITexture *> retired_textures_;

            std::vector<PassDebugInfo> debug_passes_;
            std::vector<ResourceDebugInfo> debug_resources_;

            Resource &resourceRef(ResourceId id);
            Pass &passRef(PassId id);
            void executePass(RHI::RHICommandBuffer *cmd, PassId pid);
            uint64_t makeFramebufferKey(const Pass &p, const std::vector<RHI::RHITexture *> &textures) const;
            uint32_t usageFor(const TextureDesc &desc) const;
            void rebuildDebugInfo();
            void destroyFBCache();
        };

    } // namespace FrameGraph
} // namespace Genesis

#endif // __GENESIS_FRAMEGRAPH_H__
