/*
 * Genesis Render - WebGPU (wgpu-native v29) backend class declarations.
 *
 * Frame model: frames_in_flight = 1.  Every frame records into a fresh
 * WGPUCommandEncoder owned by the reusable WebGPUCommandBuffer; endFrame()
 * finishes and submits it.  The engine's per-frame uniform/vertex rings use
 * queue.writeBuffer() (through RHIDevice::writeBuffer), so no persistent
 * mapping is required.
 *
 * Binding model
 * -------------
 * The engine authors Vulkan-style combined image samplers at (set, binding).
 * naga's SPIR-V front-end needs them split (see webgpu_spirv.hpp):
 *
 *   RHI CombinedImageSampler (s,b)
 *       -> BGL/texture view at group s, binding b
 *       -> BGL/sampler      at group s, binding b + 32
 *
 * Dynamic UBOs keep hasDynamicOffset=true; the flat offset array passed to
 * bindDescriptorSets is split per group using each layout's dynamic binding
 * count/order.
 *
 * Vulkan push constants are served by the wgpu-native "Immediates" feature
 * (pipeline layout immediateSize + setImmediates).
 */
#ifndef __GENESIS_WEBGPU_DEVICE_HPP__
#define __GENESIS_WEBGPU_DEVICE_HPP__

#include "debug/frame_profile.hpp"
#include "rhi/webgpu/webgpu_backend.hpp"
#include "rhi/webgpu/webgpu_convert.hpp"
#include "rhi/webgpu/webgpu_spirv.hpp"
#include "rhi/webgpu/webgpu_wgsl_reflect.h"

#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Genesis
{
    namespace RHI
    {
        class WebGPUDevice;
        class WebGPUCommandBuffer;

        //------------------------------------------------------------------
        class WebGPUBuffer : public RHIBuffer
        {
        public:
            WebGPUDevice *device_owner = nullptr;
            WGPUBuffer buffer = nullptr;
            BufferDesc desc_{};

            // Transient staging state for map()/unmap().
            WGPUBuffer map_staging = nullptr;
            void *map_ptr = nullptr;
            uint64_t map_offset = 0;
            uint64_t map_size = 0;

            ~WebGPUBuffer() override {}
            uint64_t size() const override { return desc_.size; }
            BufferUsageFlags usage() const override { return desc_.usage; }
            MemoryUsage memoryUsage() const override { return desc_.memory_usage; }
            const std::string &name() const override { return desc_.name; }
            void *map(uint64_t offset = 0, uint64_t size = ~0ull) override;
            void unmap() override;
            void *nativeHandle() const override { return reinterpret_cast<void *>(buffer); }
        };

        //------------------------------------------------------------------
        class WebGPUTexture : public RHITexture
        {
        public:
            WGPUTexture texture = nullptr;
            WGPUTextureView default_view = nullptr; // full mip/layer sampling view
            TextureDesc desc_{};
            TextureLayout layout_ = TextureLayout::Undefined;

            ~WebGPUTexture() override {}
            const TextureDesc &desc() const override { return desc_; }
            uint32_t width() const override { return desc_.width; }
            uint32_t height() const override { return desc_.height; }
            uint32_t mipLevels() const override { return desc_.mip_levels; }
            uint32_t layerCount() const override { return desc_.layerCount(); }
            PixelFormat format() const override { return desc_.format; }
            const std::string &name() const override { return desc_.name; }
            TextureLayout currentLayout() const override { return layout_; }
            void setCurrentLayout(TextureLayout l) override { layout_ = l; }
            void *nativeHandle() const override { return reinterpret_cast<void *>(texture); }
            void *nativeViewHandle() const override { return reinterpret_cast<void *>(default_view); }
        };

        //------------------------------------------------------------------
        class WebGPUSampler : public RHISampler
        {
        public:
            WGPUSampler sampler = nullptr;
            SamplerDesc desc_{};
            ~WebGPUSampler() override {}
            const SamplerDesc &desc() const override { return desc_; }
            const std::string &name() const override { return desc_.name; }
            void *nativeHandle() const override { return reinterpret_cast<void *>(sampler); }
        };

        //------------------------------------------------------------------
        class WebGPUShader : public RHIShader
        {
        public:
            WGPUShaderModule module = nullptr;
            ShaderStageFlagBits stage_flag = ShaderStageFlagBits::Vertex;
            std::string shader_name;
            ~WebGPUShader() override {}
            ShaderStageFlagBits stage() const override { return stage_flag; }
            const std::string &name() const override { return shader_name; }
            void *nativeHandle() const override { return reinterpret_cast<void *>(module); }
        };

        //------------------------------------------------------------------
        // Neutral bind-group-layout entry used for interning.  Zero-valued
        // union fields mean "not used".
        struct WgBglEntry
        {
            uint32_t binding = 0;
            WGPUShaderStage visibility = 0;
            WGPUBufferBindingType buffer_type = WGPUBufferBindingType_BindingNotUsed;
            bool has_dynamic_offset = false;
            WGPUTextureSampleType sample_type = WGPUTextureSampleType_BindingNotUsed;
            WGPUTextureViewDimension view_dimension = WGPUTextureViewDimension_2D;
            bool multisampled = false;
            WGPUSamplerBindingType sampler_type = WGPUSamplerBindingType_BindingNotUsed;
            WGPUTextureFormat storage_format = WGPUTextureFormat_Undefined;
            WGPUStorageTextureAccess storage_access = WGPUStorageTextureAccess_BindingNotUsed;

            std::string key() const;
        };

        class WebGPUResourceLayout : public RHIResourceLayout
        {
        public:
            ResourceLayoutDesc desc_;
            ~WebGPUResourceLayout() override {}
            const ResourceLayoutDesc &desc() const override { return desc_; }
            const ResourceBinding *findBinding(uint32_t set, uint32_t binding) const override;
            void *nativeHandle() const override { return nullptr; }
        };

        //------------------------------------------------------------------
        class WebGPUPipeline : public RHIPipeline
        {
        public:
            WGPURenderPipeline render_pipeline = nullptr;
            WGPUComputePipeline compute_pipeline = nullptr;
            WGPUPipelineLayout pipeline_layout = nullptr;
            PipelineDesc desc_;
            bool compute_ = false;
            uint32_t immediate_size_ = 0;
            // Portable path (no native Immediates): push constants are served by
            // a dynamic UBO at the reserved group 3 / binding 0.
            bool uses_push_ubo_ = false;
            uint32_t push_ubo_size_ = 0;
            ~WebGPUPipeline() override {}
            const std::string &name() const override { return desc_.name; }
            bool isCompute() const override { return compute_; }
            const ResourceLayoutDesc &resourceLayout() const override { return desc_.resource_layout; }
            void *nativeHandle() const override
            {
                return reinterpret_cast<void *>(compute_ ? (void *)compute_pipeline : (void *)render_pipeline);
            }
        };

        //------------------------------------------------------------------
        class WebGPURenderPass : public RHIRenderPass
        {
        public:
            RenderPassDesc desc_;
            ~WebGPURenderPass() override {}
            const RenderPassDesc &desc() const override { return desc_; }
            const std::string &name() const override { return desc_.name; }
            void *nativeHandle() const override { return nullptr; }
        };

        //------------------------------------------------------------------
        class WebGPUFramebuffer : public RHIFramebuffer
        {
        public:
            uint32_t w = 1, h = 1;
            RenderPassDesc pass_desc_;
            class WebGPURenderPass *pass_obj = nullptr; // device-cached, not owned
            std::string fb_name;
            // One single-mip/single-layer view per FramebufferDesc attachment,
            // aligned 1:1 with RenderPassDesc.attachments (colors then depth).
            std::vector<WGPUTextureView> views;
            std::vector<WebGPUTexture *> textures;
            ~WebGPUFramebuffer() override {}
            uint32_t width() const override { return w; }
            uint32_t height() const override { return h; }
            RHIRenderPass *renderPass() const override { return pass_obj; }
            const std::string &name() const override { return fb_name; }
            void *nativeHandle() const override { return views.empty() ? nullptr : (void *)views[0]; }
        };

        //------------------------------------------------------------------
        class WebGPUDescriptorSet : public RHIDescriptorSet
        {
        public:
            struct BufferWrite
            {
                WebGPUBuffer *buffer = nullptr;
                uint64_t offset = 0;
                uint64_t range = 0;
                ResourceType type = ResourceType::UniformBuffer;
            };
            struct ImageWrite
            {
                WebGPUTexture *texture = nullptr;
                WebGPUSampler *sampler = nullptr;
                uint32_t mip = 0;
                uint32_t base_layer = 0;
                uint32_t layer_count = 1;
                WGPUTextureView view = nullptr; // owned sampled view for this write
                WGPUTextureViewDimension view_dim = WGPUTextureViewDimension_2D;
            };

            WebGPUDevice *device = nullptr;
            WebGPUResourceLayout *layout_obj = nullptr;
            uint32_t group_index = 0;

            std::unordered_map<uint32_t, BufferWrite> buffer_writes;
            std::unordered_map<uint32_t, ImageWrite> image_writes;

            WGPUBindGroupLayout group_layout = nullptr; // device-interned (not owned)
            WGPUBindGroup bind_group = nullptr;        // owned

            ~WebGPUDescriptorSet() override;
            RHIResourceLayout *layout() const override { return layout_obj; }
            void write(const WriteDescriptorSet *writes, uint32_t count) override;
            void *nativeHandle() const override { return reinterpret_cast<void *>(bind_group); }

            void rebuild();
            void releaseView(ImageWrite &iw);
        };

        //------------------------------------------------------------------
        class WebGPUCommandBuffer : public RHICommandBuffer
        {
        public:
            WebGPUDevice *device = nullptr;
            CommandBufferUsage usage_ = CommandBufferUsage::OneTimeSubmit;

            WGPUCommandEncoder encoder = nullptr;
            WGPURenderPassEncoder render_pass = nullptr;
            WGPUComputePassEncoder compute_pass = nullptr;
            WGPUCommandBuffer finished = nullptr;
            // GPU row-repack buffers must remain alive while this encoder and
            // its finished command buffer reference them.
            std::vector<WebGPUBuffer *> temporary_buffers;

            WebGPUPipeline *current_pipeline = nullptr;
            bool inside_render_pass = false;
            uint32_t pass_width = 0;
            uint32_t pass_height = 0;

            // Last push-constant/immediate payload (flushed when an encoder
            // appears if set outside a pass).
            uint8_t immediate_data[256]{};
            uint32_t immediate_size = 0;
            bool immediate_dirty = false;
            // Group-3 dynamic UBO offset currently bound for this pass/pipeline.
            uint32_t push_dynamic_offset = 0;
            bool push_group_bound = false;

            ~WebGPUCommandBuffer() override;

            void begin(CommandBufferUsage usage) override;
            void end() override;

            void beginRenderPass(RHIRenderPass *pass, RHIFramebuffer *fb, const RenderPassBeginInfo &info) override;
            void endRenderPass() override;

            void bindPipeline(RHIPipeline *pipeline) override;
            void bindVertexBuffer(RHIBuffer *buffer, uint64_t offset) override;
            void bindIndexBuffer(RHIBuffer *buffer, IndexType type, uint64_t offset) override;
            void bindDescriptorSets(RHIPipeline *pipeline, RHIDescriptorSet *const *sets, uint32_t set_count,
                                    const uint32_t *dynamic_offsets, uint32_t offset_count) override;
            void setPushConstants(const void *data, uint32_t size) override;
            void setViewport(const Viewport &vp) override;
            void setScissor(const Rect2D &rect) override;
            void draw(uint32_t vertex_count, uint32_t first_vertex, uint32_t instance_count,
                      uint32_t first_instance) override;
            void drawIndexed(uint32_t index_count, uint32_t first_index, int32_t vertex_offset,
                             uint32_t instance_count, uint32_t first_instance) override;
            void drawIndirect(RHIBuffer *indirect_buffer, uint64_t offset, uint32_t draw_count,
                              uint32_t stride) override;
            void drawIndexedIndirect(RHIBuffer *indirect_buffer, uint64_t offset, uint32_t draw_count,
                                     uint32_t stride) override;
            void drawMeshTasks(uint32_t group_x, uint32_t group_y, uint32_t group_z) override;
            void drawMeshTasksIndirect(RHIBuffer *indirect_buffer, uint64_t offset, uint32_t draw_count,
                                       uint32_t stride) override;
            bool dispatchIndirect(RHIBuffer *args, uint64_t offset) override;
            void dispatch(uint32_t gx, uint32_t gy, uint32_t gz) override;
            void bufferBarrier(RHIBuffer *buffer, BufferAccess before, BufferAccess after) override;
            void copyBufferToBuffer(RHIBuffer *src, uint64_t src_offset, RHIBuffer *dst, uint64_t dst_offset,
                                    uint64_t size) override;
            void copyBufferToImage(RHIBuffer *src, RHITexture *dst, const BufferImageCopy &region) override;
            void copyImageToBuffer(RHITexture *src, RHIBuffer *dst, const BufferImageCopy &region) override;
            void pipelineBarrier(const TextureBarrier *barriers, uint32_t count) override;
            void generateMipmaps(RHITexture *texture) override;
            void blitImage(RHITexture *src, uint32_t src_mip, RHITexture *dst, uint32_t dst_mip, uint32_t src_layer,
                           uint32_t dst_layer, uint32_t layer_count, bool linear_filter) override;
            bool readImagePixels(RHITexture *src, uint32_t mip, uint32_t layer, void *dst,
                                 uint32_t dst_size_bytes) override;
            void *nativeHandle() const override { return (void*)(finished ? (void*)finished : (void*)encoder); }

            // Ends an open compute pass (if any) so another encoder section
            // (e.g. a render pass) can begin.
            void closeComputePass();
            void flushImmediates();
        };

        //==================================================================
        class WebGPUDevice : public RHIDevice
        {
        public:
            WebGPUDevice();
            ~WebGPUDevice() override;

            bool initialize(const DeviceDesc &desc) override;
            void shutdown() override;

            BackendType backend() const override { return BackendType::WebGPU; }
            const DeviceInfo &info() const override { return info_; }
            const DeviceDesc &desc() const override { return desc_; }

            bool createSwapchain(void *native_window, uint32_t width, uint32_t height) override;
            void destroySwapchain() override;
            void resizeSwapchain(uint32_t width, uint32_t height) override;
            uint32_t swapchainWidth() const override { return swapchain_w_; }
            uint32_t swapchainHeight() const override { return swapchain_h_; }
            PixelFormat swapchainFormat() const override { return swapchain_format_; }

            bool beginFrame() override;
            bool surfaceOccluded() const override { return surface_occluded_; }
            RHICommandBuffer *currentCommandBuffer() override;
            RHIRenderPass *swapchainRenderPass() override;
            RHIFramebuffer *currentSwapchainFramebuffer() override;
            void endFrame() override;
            uint32_t currentFrameIndex() const override { return 0; }
            void waitIdle() override;

            RHIBuffer *createBuffer(const BufferDesc &desc) override;
            RHITexture *createTexture(const TextureDesc &desc) override;
            RHISampler *createSampler(const SamplerDesc &desc) override;
            RHIShader *createShader(const ShaderStageDesc &desc) override;
            RHIResourceLayout *createResourceLayout(const ResourceLayoutDesc &desc) override;
            RHIPipeline *createPipeline(const PipelineDesc &desc) override;
            RHIRenderPass *createRenderPass(const RenderPassDesc &desc) override;
            RHIFramebuffer *createFramebuffer(const FramebufferDesc &desc) override;
            RHIDescriptorSet *createDescriptorSet(RHIResourceLayout *layout, uint32_t set_index = 0) override;
            RHICommandBuffer *createCommandBuffer(CommandBufferUsage usage) override;

            void destroyBuffer(RHIBuffer *) override;
            void destroyTexture(RHITexture *) override;
            void destroySampler(RHISampler *) override;
            void destroyShader(RHIShader *) override;
            void destroyResourceLayout(RHIResourceLayout *) override;
            void destroyPipeline(RHIPipeline *) override;
            void destroyRenderPass(RHIRenderPass *) override;
            void destroyFramebuffer(RHIFramebuffer *) override;
            void destroyDescriptorSet(RHIDescriptorSet *) override;
            void destroyCommandBuffer(RHICommandBuffer *) override;

            void writeBuffer(RHIBuffer *buffer, const void *data, uint64_t size, uint64_t offset) override;
            void writeTexture(RHITexture *texture, const void *data, uint64_t size, uint32_t width, uint32_t height,
                              uint32_t mip, uint32_t base_layer, uint32_t layer_count) override;
            void submitImmediate(void (*record_fn)(RHICommandBuffer *, void *), void *user_data) override;
            void submitAndWait(RHICommandBuffer *cmd) override;
            uint64_t frameNumber() const override { return frame_number_; }
            IRHIRayTracing *rayTracing() override { return ray_tracing_; }

            // ---- Internal helpers used by command buffer / sets ----------
            WGPUInstance instance() const { return instance_; }
            WGPUDevice wgDevice() const { return device_; }
            WGPUQueue queue() const { return queue_; }
            const WGPULimits &limits() const { return limits_; }
            bool immediatesSupported() const { return has_immediates_; }
            bool lineModeSupported() const { return has_line_mode_; }
            bool borderClampSupported() const { return has_border_clamp_; }

            // Pumps instance events until the queue completes submitted work.
            void waitQueueIdle();
            // Pops the current validation error scope synchronously; returns
            // true when the scope contained no error.
            bool popValidationScope(const char *what = nullptr);
            void pushValidationScope();
            // Finishes `encoder`, submits it as a one-shot command buffer and
            // waits for completion.  Releases the encoder.
            void submitEncoderAndWait(WGPUCommandEncoder encoder);

            // ---- WGSL reflection (Dawn / Emscripten modules) --------------
            // Merges one stage's parsed @group/@binding table into the device
            // binding map (notably texture->split-sampler binding numbers).
            void ingestWgslReflection(const std::vector<WgslBindingInfo> &infos);
            // Sampler binding paired with a combined-sampler texture binding.
            // Uses reflected numbers when known, otherwise the +32 split shift.
            uint32_t resolveSamplerBinding(uint32_t group, uint32_t texture_binding) const;

            // ---- Portable push-constant fallback (reserved group 3) ------
            // True when native Immediates are unavailable and push constants
            // must be served by a dynamic uniform ring buffer.
            bool pushUboFallback() const { return !has_immediates_; }
            WGPUBindGroupLayout pushUboLayout();
            WGPUBindGroup pushUboBindGroup();
            // Copies `data` into the per-frame ring; returns the dynamic offset.
            uint32_t writePushConstants(const void *data, uint32_t size);
            void resetPushRing(); // called at beginFrame (queue-order safe)

            // ---- Real surface presentation (Dawn / Emscripten) -----------
            bool presentLoopActive() const { return present_enabled_; }
            // Queries surface capabilities and (re)configures the swapchain,
            // and creates the device-owned swapchain render pass/framebuffer.
            bool configureSurface();
            // Releases the previous-frame canvas image proxy (Emscripten defers
            // this across the browser present boundary).
            void releasePreviousImage();
            // Acquires the current surface texture and refreshes sc_fb_. Returns
            // false when no presentable image exists this frame.
            bool acquireSwapchainImage();
            // Presents the submitted frame's image and releases per-frame views.
            void finishPresent();
            void destroyPresentObjects();

            // Remembers the texture dimension/sample kind for a binding so
            // pipelines whose shader omits an otherwise-declared layout
            // binding still build a BGL compatible with the descriptor set.
            struct TexKind
            {
                WGPUTextureViewDimension dim = WGPUTextureViewDimension_2D;
                WGPUTextureSampleType sample = WGPUTextureSampleType_Float;
                WGPUSamplerBindingType sampler = WGPUSamplerBindingType_Filtering;
                bool multisampled = false;
                bool known = false;
            };
            void rememberTexKind(const std::string &layout_name, uint32_t set, uint32_t binding,
                                 const TexKind &kind);
            TexKind resolveTexKind(const std::string &layout_name, uint32_t set, uint32_t binding) const;

            // Test/diagnostic helper: find a live texture by its desc name.
            WebGPUTexture *findTextureByName(const std::string &name)
            {
                WebGPUTexture *last = nullptr; // rebakes may leave same-named older textures
                for (WebGPUTexture *t : textures_)
                    if (t && t->desc_.name == name) last = t;
                return last;
            }

            // Creates (or returns an interned) bind group layout for entries.
            WGPUBindGroupLayout internBindGroupLayout(const std::vector<WgBglEntry> &entries);
            // Builds neutral BGL entries for one group of a resource layout,
            // using SPIR-V reflection for texture dimensions when available.
            std::vector<WgBglEntry> pipelineBglEntries(const ResourceLayoutDesc &desc, uint32_t group,
                                                       const std::unordered_map<uint64_t, WebGpuImageBindingInfo> &refl);
            // Neutral entries built from actual descriptor writes.
            std::vector<WgBglEntry> setBglEntries(WebGPUDescriptorSet *set, uint32_t group);

            // Resolves engine GLSL/SPIR-V stage desc to transformed SPIR-V.
            // Returns false (and logs) when no usable binary exists.
            bool resolveSpirv(const ShaderStageDesc &sd, std::vector<uint32_t> &words,
                               std::vector<WebGpuImageBindingInfo> &images);

            // Creates a sampled texture view for an image write.
            WGPUTextureView createSampledView(WebGPUTexture *tex, uint32_t mip, uint32_t base_layer,
                                             uint32_t layer_count, WGPUTextureViewDimension *out_dim);

            // Internal fullscreen-triangle blit / mipmap downsample support
            // (WebGPU has no vkCmdBlitImage).  Records into `encoder`.
            void recordGenerateMipmaps(WGPUCommandEncoder encoder, WebGPUTexture *tex);
            void recordBlitImage(WGPUCommandEncoder encoder, WebGPUTexture *src, uint32_t src_mip,
                                 WebGPUTexture *dst, uint32_t dst_mip, uint32_t src_layer,
                                 uint32_t dst_layer, uint32_t layer_count, bool linear_filter);
            WGPURenderPipeline blitPipeline(WGPUTextureFormat target_format, bool filterable);
            WGPUBindGroupLayout blitLayout(bool filterable);
            WGPUSampler blitSampler(bool linear);
            void destroyBlitCache();

            // Device-owned fallbacks for unwritten descriptor bindings.
            WGPUSampler defaultSampler() const { return default_sampler_; }
            WGPUTextureView defaultView2D() const { return default_view_2d_; }
            WGPUTextureView defaultViewCube() const { return default_view_cube_; }
            WGPUBuffer defaultUniformBuffer() const { return default_ubo_; }
            WGPUBuffer defaultStorageBuffer() const { return default_ssbo_; }

        private:
            bool requestAdapterAndDevice();
            void createDefaults();
            void destroyDefaults();
            WGPUShaderModule createSpirvModule(const std::vector<uint32_t> &words);
            WGPUShaderModule createWgslModule(const char *code, size_t code_size);

            DeviceDesc desc_;
            DeviceInfo info_;

            WGPUInstance instance_ = nullptr;
            WGPUAdapter adapter_ = nullptr;
            WGPUDevice device_ = nullptr;
            WGPUQueue queue_ = nullptr;
            WGPULimits limits_{};

            bool has_immediates_ = false;
            bool has_line_mode_ = false;
            bool has_border_clamp_ = false;
            bool has_d32s8_ = false;
            bool has_float32_filterable_ = false;

            uint64_t frame_number_ = 0;
            IRHIRayTracing *ray_tracing_ = nullptr;
            bool initialized_ = false;

            WebGPUCommandBuffer *frame_command_buffer_ = nullptr;
#if GS_WGPU_NATIVE
            friend class WebGPUCommandBuffer;
            struct TimerSlot
            {
                WGPUQuerySet queries = nullptr;
                WGPUBuffer resolve = nullptr, staging = nullptr;
                std::shared_ptr<Profile::GPU> result;
                unsigned count = 0;
                float period = 0;
                std::atomic<bool> submitted{false};
                std::array<unsigned, Profile::maxPasses> indices{};
                ~TimerSlot();
            };
            bool timestamp_query_ = false;
            // Resolve and mapping complete in separate submissions. Allocate
            // additional slots lazily during bursts, with a hard memory bound.
            std::array<std::shared_ptr<TimerSlot>, 8> timers_{};
            std::shared_ptr<TimerSlot> recording_;
            void beginTiming();
            bool resolveTimings();
            static void mapTiming(std::shared_ptr<TimerSlot> slot);
#endif

            // Interned bind group layouts (key -> native handle), owned here.
            std::map<std::string, WGPUBindGroupLayout> bgl_cache_;

            // Texture dimension/sample-type semantics learned from shader
            // reflection and actual descriptor writes.
            std::map<std::string, TexKind> tex_kind_named_;
            std::map<uint64_t, TexKind> tex_kind_global_;
            std::unordered_set<uint64_t> tex_kind_ambiguous_;

            WGPUSampler default_sampler_ = nullptr;
            WGPUTexture default_tex_2d_ = nullptr;
            WGPUTextureView default_view_2d_ = nullptr;
            WGPUTexture default_tex_cube_ = nullptr;
            WGPUTextureView default_view_cube_ = nullptr;
            WGPUBuffer default_ubo_ = nullptr;
            WGPUBuffer default_ssbo_ = nullptr;

            // Internal blit cache (owned by the device).
            WGPUSampler blit_sampler_linear_ = nullptr;
            WGPUSampler blit_sampler_nearest_ = nullptr;
            WGPUBindGroupLayout blit_bgl_filter_ = nullptr;
            WGPUBindGroupLayout blit_bgl_unfilter_ = nullptr;
            WGPUPipelineLayout blit_pipeline_layout_filter_ = nullptr;
            WGPUPipelineLayout blit_pipeline_layout_unfilter_ = nullptr;
            std::map<uint64_t, WGPURenderPipeline> blit_pipelines_;

            // Optional windowed surface (best effort; headless never creates).
            WGPUSurface surface_ = nullptr;
            void *metal_view_ = nullptr; // SDL_MetalView on macOS
            uint32_t swapchain_w_ = 1, swapchain_h_ = 1;
            PixelFormat swapchain_format_ = PixelFormat::BGRA8_UNORM;

            // ---- WGSL binding reflection ----------------------------------
            // Key (group<<32 | textureBinding) -> reflected sampler binding.
            std::map<uint64_t, uint32_t> wgsl_sampler_binding_;

            // ---- Group-3 dynamic-UBO ring for push constants --------------
            WGPUBindGroupLayout push_bgl_ = nullptr; // interned in bgl_cache_
            WGPUBuffer push_ring_ = nullptr;
            WGPUBindGroup push_bg_ = nullptr;
            uint64_t push_ring_size_ = 0;
            uint64_t push_ring_cursor_ = 0;
            uint32_t push_slot_stride_ = 256; // >= minUniformBufferOffsetAlignment
            static constexpr uint32_t kPushWindowBytes = 256;

            // ---- Acquired surface image / swapchain framebuffer -----------
            bool present_enabled_ = false; // surface configured + real FB returned
            bool surface_occluded_ = false;
            bool sc_configured_ = false;
            WGPUTextureFormat sc_wgpu_format_ = WGPUTextureFormat_Undefined;
            WebGPURenderPass *sc_rp_ = nullptr;   // device-owned, not in render_passes_
            WebGPUFramebuffer *sc_fb_ = nullptr;  // device-owned, not in framebuffers_
#if GS_WGPU_EMSCRIPTEN
            // Canvas textures expire when Asyncify yields to the browser.
            WGPUTexture present_color_ = nullptr;
            WGPUTextureView present_color_view_ = nullptr;
            bool present_dirty_ = false;
#endif
            WGPUTexture sc_texture_ = nullptr;
            WGPUTextureView sc_view_ = nullptr;
            // Emscripten: image handed to the browser at the last rAF boundary,
            // released only at the start of the next frame.
            WGPUTexture sc_prev_texture_ = nullptr;
            WGPUTextureView sc_prev_view_ = nullptr;
            bool sc_acquired_ = false;
            // Resize observed between frames; surface is reconfigured lazily in
            // acquireSwapchainImage() so no in-flight texture is unconfigured.
            bool sc_need_reconfigure_ = false;
            // Width/height used by the current wgpuSurfaceConfigure (0 = unknown).
            uint32_t sc_cfg_w_ = 0, sc_cfg_h_ = 0;

            // Object registries (for shutdown and double-destroy protection).
            std::vector<WebGPUBuffer *> buffers_;
            std::vector<WebGPUTexture *> textures_;
            std::vector<WebGPUSampler *> samplers_;
            std::vector<WebGPUShader *> shaders_;
            std::vector<WebGPUResourceLayout *> layouts_;
            std::vector<WebGPUPipeline *> pipelines_;
            std::map<uint64_t, WebGPURenderPass *> render_passes_;
            std::vector<WebGPUFramebuffer *> framebuffers_;
            std::vector<WebGPUDescriptorSet *> descriptor_sets_;
            std::vector<WebGPUCommandBuffer *> command_buffers_;
        };

    } // namespace RHI
} // namespace Genesis

#endif // __GENESIS_WEBGPU_DEVICE_HPP__
