/*
 * Genesis Render - Metal backend implementation (Objective-C++, ARC).
 *
 * Maps the explicit RHI (render passes, pipelines, descriptor sets, command
 * buffers) onto Metal:
 *
 *   RHIRenderPass + RHIFramebuffer -> MTLRenderPassDescriptor built at
 *                                     beginRenderPass (load/store/clear from
 *                                     the pass, textures/level/slice from the
 *                                     framebuffer)
 *   RHIPipeline                    -> MTLRenderPipelineState + depth-stencil
 *                                     state + raster state (cull / winding /
 *                                     fill) applied at bindPipeline
 *   RHIDescriptorSet               -> a binding table replayed onto the
 *                                     encoder at bindDescriptorSets
 *                                     (slot = set * 8 + binding, dynamic
 *                                     offsets consumed in binding order)
 *   push constants                 -> setVertexBytes / setFragmentBytes at 24
 *   frames in flight               -> dispatch semaphore (2 frames)
 *
 * All GPU textures use private storage; CPU uploads and readbacks go through
 * shared staging buffers and blit encoders, so cubemaps, mip chains and
 * render targets behave the same as on Vulkan.
 */
#include "debug/frame_profile.hpp"
#include "rhi/metal/metal_ray_query.hpp"
#include "rhi/metal/metal_backend.hpp"
#include "rhi/rhi_raytracing.hpp"
#include "foundation_layer/genesis_log.hpp"

#import <Metal/Metal.h>
#include "rhi/metal/metal_rate_map.hpp"
#import <QuartzCore/CAMetalLayer.h>
#include <SDL2/SDL.h>
#include <SDL2/SDL_metal.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#if !__has_feature(objc_arc)
#error "metal_backend.mm must be compiled with -fobjc-arc"
#endif

namespace Genesis
{
    namespace RHI
    {
        namespace
        {
            //==============================================================
            // Format / state conversion
            //==============================================================
            MTLPixelFormat mtlFormat(PixelFormat f, bool depth24_supported)
            {
                switch (f)
                {
                case PixelFormat::R8_UNORM: return MTLPixelFormatR8Unorm;
                case PixelFormat::RG8_UNORM: return MTLPixelFormatRG8Unorm;
                case PixelFormat::RGB8_UNORM: return MTLPixelFormatRGBA8Unorm;
                case PixelFormat::RGBA8_UNORM: return MTLPixelFormatRGBA8Unorm;
                case PixelFormat::ETC2_RGB8_UNORM: return MTLPixelFormatETC2_RGB8;
                case PixelFormat::ETC2_RGB8_SRGB: return MTLPixelFormatETC2_RGB8_sRGB;
                case PixelFormat::ETC2_RGBA8_UNORM: return MTLPixelFormatEAC_RGBA8;
                case PixelFormat::ETC2_RGBA8_SRGB: return MTLPixelFormatEAC_RGBA8_sRGB;
                case PixelFormat::ASTC_4x4_UNORM: return MTLPixelFormatASTC_4x4_LDR;
                case PixelFormat::ASTC_4x4_SRGB: return MTLPixelFormatASTC_4x4_sRGB;
                case PixelFormat::ASTC_6x6_UNORM: return MTLPixelFormatASTC_6x6_LDR;
                case PixelFormat::ASTC_6x6_SRGB: return MTLPixelFormatASTC_6x6_sRGB;
                case PixelFormat::ASTC_8x8_UNORM: return MTLPixelFormatASTC_8x8_LDR;
                case PixelFormat::ASTC_8x8_SRGB: return MTLPixelFormatASTC_8x8_sRGB;
                case PixelFormat::RGBA8_SRGB: return MTLPixelFormatRGBA8Unorm_sRGB;
                case PixelFormat::BGRA8_UNORM: return MTLPixelFormatBGRA8Unorm;
                case PixelFormat::R16_SFLOAT: return MTLPixelFormatR16Float;
                case PixelFormat::RG16_SFLOAT: return MTLPixelFormatRG16Float;
                case PixelFormat::RGBA16_SFLOAT: return MTLPixelFormatRGBA16Float;
                case PixelFormat::R32_SFLOAT: return MTLPixelFormatR32Float;
                case PixelFormat::RG32_SFLOAT: return MTLPixelFormatRG32Float;
                case PixelFormat::RGB32_SFLOAT: return MTLPixelFormatRGBA32Float;
                case PixelFormat::RGBA32_SFLOAT: return MTLPixelFormatRGBA32Float;
                case PixelFormat::RGBA32_UINT: return MTLPixelFormatRGBA32Uint;
                case PixelFormat::R32_UINT: return MTLPixelFormatR32Uint;
                case PixelFormat::D16_UNORM: return MTLPixelFormatDepth16Unorm;
                case PixelFormat::D24_UNORM_S8_UINT:
#if TARGET_OS_OSX
                    return depth24_supported ? MTLPixelFormatDepth24Unorm_Stencil8 : MTLPixelFormatDepth32Float_Stencil8;
#else
                    (void)depth24_supported;
                    return MTLPixelFormatDepth32Float_Stencil8;
#endif
                case PixelFormat::D32_SFLOAT: return MTLPixelFormatDepth32Float;
                case PixelFormat::D32_SFLOAT_S8_UINT: return MTLPixelFormatDepth32Float_Stencil8;
                default: return MTLPixelFormatInvalid;
                }
            }

            bool formatHasStencil(MTLPixelFormat f)
            {
                return f == MTLPixelFormatDepth32Float_Stencil8
#if TARGET_OS_OSX
                       || f == MTLPixelFormatDepth24Unorm_Stencil8
#endif
                       || f == MTLPixelFormatStencil8;
            }

            bool formatIsDepth(MTLPixelFormat f)
            {
                return f == MTLPixelFormatDepth16Unorm || f == MTLPixelFormatDepth32Float ||
                       f == MTLPixelFormatDepth32Float_Stencil8
#if TARGET_OS_OSX
                       || f == MTLPixelFormatDepth24Unorm_Stencil8
#endif
                    ;
            }

            // Bytes per texel as stored in the Metal texture (RGB8 is widened).
            uint32_t mtlBytesPerPixel(PixelFormat f)
            {
                switch (f)
                {
                case PixelFormat::R8_UNORM: return 1;
                case PixelFormat::RG8_UNORM: return 2;
                case PixelFormat::RGB8_UNORM:
                case PixelFormat::RGBA8_UNORM:
                case PixelFormat::RGBA8_SRGB:
                case PixelFormat::BGRA8_UNORM: return 4;
                case PixelFormat::R16_SFLOAT: return 2;
                case PixelFormat::RG16_SFLOAT: return 4;
                case PixelFormat::RGBA16_SFLOAT: return 8;
                case PixelFormat::R32_SFLOAT:
                case PixelFormat::R32_UINT: return 4;
                case PixelFormat::RG32_SFLOAT: return 8;
                case PixelFormat::RGB32_SFLOAT:
                case PixelFormat::RGBA32_SFLOAT:
                case PixelFormat::RGBA32_UINT: return 16;
                default: return 4;
                }
            }

            MTLVertexFormat mtlVertexFormat(VertexFormat f)
            {
                switch (f)
                {
                case VertexFormat::Float1: return MTLVertexFormatFloat;
                case VertexFormat::Float2: return MTLVertexFormatFloat2;
                case VertexFormat::Float3: return MTLVertexFormatFloat3;
                case VertexFormat::Float4: return MTLVertexFormatFloat4;
                case VertexFormat::UByte4: return MTLVertexFormatUChar4;
                case VertexFormat::UByte4Norm: return MTLVertexFormatUChar4Normalized;
                case VertexFormat::Short2: return MTLVertexFormatShort2;
                case VertexFormat::Short4: return MTLVertexFormatShort4;
                case VertexFormat::Short2Norm: return MTLVertexFormatShort2Normalized;
                case VertexFormat::Short4Norm: return MTLVertexFormatShort4Normalized;
                case VertexFormat::UInt1: return MTLVertexFormatUInt;
                case VertexFormat::UInt2: return MTLVertexFormatUInt2;
                case VertexFormat::UInt4: return MTLVertexFormatUInt4;
                default: return MTLVertexFormatFloat3;
                }
            }

            MTLBlendFactor mtlBlendFactor(BlendFactor f)
            {
                switch (f)
                {
                case BlendFactor::Zero: return MTLBlendFactorZero;
                case BlendFactor::One: return MTLBlendFactorOne;
                case BlendFactor::SrcColor: return MTLBlendFactorSourceColor;
                case BlendFactor::OneMinusSrcColor: return MTLBlendFactorOneMinusSourceColor;
                case BlendFactor::DstColor: return MTLBlendFactorDestinationColor;
                case BlendFactor::OneMinusDstColor: return MTLBlendFactorOneMinusDestinationColor;
                case BlendFactor::SrcAlpha: return MTLBlendFactorSourceAlpha;
                case BlendFactor::OneMinusSrcAlpha: return MTLBlendFactorOneMinusSourceAlpha;
                case BlendFactor::DstAlpha: return MTLBlendFactorDestinationAlpha;
                case BlendFactor::OneMinusDstAlpha: return MTLBlendFactorOneMinusDestinationAlpha;
                case BlendFactor::ConstantColor: return MTLBlendFactorBlendColor;
                case BlendFactor::OneMinusConstantColor: return MTLBlendFactorOneMinusBlendColor;
                }
                return MTLBlendFactorOne;
            }

            MTLBlendOperation mtlBlendOp(BlendOp op)
            {
                switch (op)
                {
                case BlendOp::Add: return MTLBlendOperationAdd;
                case BlendOp::Subtract: return MTLBlendOperationSubtract;
                case BlendOp::ReverseSubtract: return MTLBlendOperationReverseSubtract;
                case BlendOp::Min: return MTLBlendOperationMin;
                case BlendOp::Max: return MTLBlendOperationMax;
                }
                return MTLBlendOperationAdd;
            }

            MTLCompareFunction mtlCompare(CompareOp op)
            {
                switch (op)
                {
                case CompareOp::Never: return MTLCompareFunctionNever;
                case CompareOp::Less: return MTLCompareFunctionLess;
                case CompareOp::Equal: return MTLCompareFunctionEqual;
                case CompareOp::LessOrEqual: return MTLCompareFunctionLessEqual;
                case CompareOp::Greater: return MTLCompareFunctionGreater;
                case CompareOp::NotEqual: return MTLCompareFunctionNotEqual;
                case CompareOp::GreaterOrEqual: return MTLCompareFunctionGreaterEqual;
                case CompareOp::Always: return MTLCompareFunctionAlways;
                }
                return MTLCompareFunctionLessEqual;
            }

            MTLSamplerAddressMode mtlAddress(AddressMode m)
            {
                switch (m)
                {
                case AddressMode::Repeat: return MTLSamplerAddressModeRepeat;
                case AddressMode::MirroredRepeat: return MTLSamplerAddressModeMirrorRepeat;
                case AddressMode::ClampToEdge: return MTLSamplerAddressModeClampToEdge;
                case AddressMode::ClampToBorder: return MTLSamplerAddressModeClampToBorderColor;
                }
                return MTLSamplerAddressModeRepeat;
            }

            MTLPrimitiveType mtlPrimitive(PrimitiveTopology t)
            {
                switch (t)
                {
                case PrimitiveTopology::TriangleList: return MTLPrimitiveTypeTriangle;
                case PrimitiveTopology::TriangleStrip: return MTLPrimitiveTypeTriangleStrip;
                case PrimitiveTopology::LineList: return MTLPrimitiveTypeLine;
                case PrimitiveTopology::LineStrip: return MTLPrimitiveTypeLineStrip;
                case PrimitiveTopology::PointList: return MTLPrimitiveTypePoint;
                }
                return MTLPrimitiveTypeTriangle;
            }

            MTLColorWriteMask mtlWriteMask(uint32_t mask)
            {
                MTLColorWriteMask m = MTLColorWriteMaskNone;
                if (mask & (uint32_t)ColorComponentFlagBits::R) m |= MTLColorWriteMaskRed;
                if (mask & (uint32_t)ColorComponentFlagBits::G) m |= MTLColorWriteMaskGreen;
                if (mask & (uint32_t)ColorComponentFlagBits::B) m |= MTLColorWriteMaskBlue;
                if (mask & (uint32_t)ColorComponentFlagBits::A) m |= MTLColorWriteMaskAlpha;
                return m;
            }

            NSString *nsString(const std::string &s) { return [NSString stringWithUTF8String:s.c_str()]; }
        } // namespace

        class MTLDeviceRHI;

        //==================================================================
        // Resources
        //==================================================================
        class MTLBufferRHI : public RHIBuffer
        {
        public:
            id<MTLBuffer> buffer = nil;
            BufferDesc desc;

            uint64_t size() const override { return desc.size; }
            BufferUsageFlags usage() const override { return desc.usage; }
            MemoryUsage memoryUsage() const override { return desc.memory_usage; }
            bool allowsAsyncCompute() const override { return desc.allow_async_compute; }
            const std::string &name() const override { return desc.name; }
            void *map(uint64_t offset, uint64_t) override { return buffer ? (uint8_t *)buffer.contents + offset : nullptr; }
            void unmap() override {}
            void *nativeHandle() const override { return (__bridge void *)buffer; }
        };

        class MTLTextureRHI : public RHITexture
        {
        public:
            id<MTLTexture> texture = nil;
            TextureDesc desc_;
            TextureLayout layout_ = TextureLayout::Undefined;

            const TextureDesc &desc() const override { return desc_; }
            uint32_t width() const override { return desc_.width; }
            uint32_t height() const override { return desc_.height; }
            uint32_t mipLevels() const override { return desc_.mip_levels; }
            uint32_t layerCount() const override { return desc_.layerCount(); }
            PixelFormat format() const override { return desc_.format; }
            const std::string &name() const override { return desc_.name; }
            TextureLayout currentLayout() const override { return layout_; }
            void setCurrentLayout(TextureLayout l) override { layout_ = l; }
            void *nativeHandle() const override { return (__bridge void *)texture; }
            void *nativeViewHandle() const override { return (__bridge void *)texture; }
        };

        class MTLSamplerRHI : public RHISampler
        {
        public:
            id<MTLSamplerState> sampler = nil;
            SamplerDesc desc_;
            const SamplerDesc &desc() const override { return desc_; }
            const std::string &name() const override { return desc_.name; }
            void *nativeHandle() const override { return (__bridge void *)sampler; }
        };

        class MTLShaderRHI : public RHIShader
        {
        public:
            id<MTLFunction> function = nil;
            ShaderStageFlagBits stage_ = ShaderStageFlagBits::Vertex;
            std::string name_;
            ShaderStageFlagBits stage() const override { return stage_; }
            const std::string &name() const override { return name_; }
            void *nativeHandle() const override { return (__bridge void *)function; }
        };

        class MTLResourceLayoutRHI : public RHIResourceLayout
        {
        public:
            ResourceLayoutDesc desc_;
            const ResourceLayoutDesc &desc() const override { return desc_; }
            const ResourceBinding *findBinding(uint32_t set, uint32_t binding) const override
            {
                for (const auto &b : desc_.bindings)
                    if (b.set == set && b.binding == binding) return &b;
                return nullptr;
            }
            void *nativeHandle() const override { return nullptr; }
        };

        class MTLPipelineRHI : public RHIPipeline
        {
        public:
            id<MTLRenderPipelineState> state = nil;
            id<MTLComputePipelineState> compute_state = nil;
            bool compute_ = false;
            bool mesh_ = false;
            uint32_t task_wg_x = 1, task_wg_y = 1, task_wg_z = 1;
            uint32_t mesh_wg_x = 1, mesh_wg_y = 1, mesh_wg_z = 1;
            id<MTLDepthStencilState> depth_state = nil;
            PipelineDesc desc_;
            MTLPrimitiveType primitive = MTLPrimitiveTypeTriangle;
            MTLCullMode cull = MTLCullModeBack;
            MTLWinding winding = MTLWindingClockwise;
            MTLTriangleFillMode fill = MTLTriangleFillModeFill;
            MTLDepthClipMode clip = MTLDepthClipModeClip;
            uint32_t stencil_reference = 0;

            const std::string &name() const override { return desc_.name; }
            bool isCompute() const override { return compute_; }
            const ResourceLayoutDesc &resourceLayout() const override { return desc_.resource_layout; }
            void *nativeHandle() const override { return (__bridge void *)state; }
        };

        class MTLRenderPassRHI : public RHIRenderPass
        {
        public:
            RenderPassDesc desc_;
            uint64_t hash = 0;
            const RenderPassDesc &desc() const override { return desc_; }
            const std::string &name() const override { return desc_.name; }
            void *nativeHandle() const override { return nullptr; }
        };

        class MTLFramebufferRHI : public RHIFramebuffer
        {
        public:
            struct Attachment
            {
                MTLTextureRHI *texture = nullptr;
                uint32_t mip = 0;
                uint32_t layer = 0;
            };
            MetalRateMap rate;
            std::vector<Attachment> attachments; // one per render pass attachment
            MTLRenderPassRHI *pass = nullptr;
            uint32_t w = 1, h = 1;
            std::string name_;
            bool is_swapchain = false;

            uint32_t width() const override { return w; }
            uint32_t height() const override { return h; }
            RHIRenderPass *renderPass() const override { return pass; }
            const std::string &name() const override { return name_; }
            void *nativeHandle() const override { return nullptr; }
        };

        class MTLDescriptorSetRHI : public RHIDescriptorSet
        {
        public:
            struct Entry
            {
                ResourceType type = ResourceType::UniformBuffer;
                RHIAccelerationStructure *scene = nullptr;
                MTLBufferRHI *buffer = nullptr;
                uint64_t offset = 0;
                MTLTextureRHI *texture = nullptr;
                MTLSamplerRHI *sampler = nullptr;
            };
            MTLResourceLayoutRHI *layout_ = nullptr;
            uint32_t set_index = 0;
            std::map<uint32_t, Entry> entries; // ordered by binding (dynamic offset order)

            RHIResourceLayout *layout() const override { return layout_; }
            void write(const WriteDescriptorSet *writes, uint32_t count) override
            {
                for (uint32_t i = 0; i < count; ++i)
                {
                    const WriteDescriptorSet &w = writes[i];
                    Entry e;
                    e.type = w.type;
                    if (w.type == ResourceType::AccelerationStructure)
                    {
                        if (!w.acceleration_structure_info) continue;
                        e.scene = static_cast<RHIAccelerationStructure *>(w.acceleration_structure_info->acceleration_structure);
                    }
                    else if (resourceTypeIsBuffer(w.type))
                    {
                        if (!w.buffer_info) continue;
                        e.buffer = static_cast<MTLBufferRHI *>(w.buffer_info->buffer);
                        e.offset = w.buffer_info->offset;
                    }
                    else
                    {
                        if (!w.image_info) continue;
                        e.texture = static_cast<MTLTextureRHI *>(w.image_info->texture);
                        e.sampler = static_cast<MTLSamplerRHI *>(w.image_info->sampler);
                    }
                    entries[w.binding] = e;
                }
            }
            void *nativeHandle() const override { return nullptr; }
        };

        //==================================================================
        // Command buffer
        //==================================================================
        class MTLCommandBufferRHI : public RHICommandBuffer
        {
        public:
            MTLDeviceRHI *device = nullptr;
            id<MTLCommandBuffer> cb = nil;
            id<MTLRenderCommandEncoder> render = nil;
            id<MTLBlitCommandEncoder> blit = nil;
            id<MTLComputeCommandEncoder> compute = nil;
            bool compute_bound = false;
            bool frame_buffer = false; // owned by the device frame loop
            id<MTLCounterSampleBuffer> samples[kMetalFramesInFlight] = {};
            id<MTLCounterSampleBuffer> timestamps = nil;
            bool tried_samples[kMetalFramesInFlight] = {};
            MTLTimestamp first_cpu = 0, first_gpu = 0;
            unsigned sample_count = 0;
            std::array<unsigned, Profile::maxPasses> indices{};

            void beginTiming(id<MTLDevice> gpu, unsigned slot)
            {
                timestamps = nil;
                sample_count = 0;
                if (!Profile::current) return;
                auto &frame = *Profile::current;
                frame.gpu = std::make_shared<Profile::GPU>();
                frame.gpu_note = "Metal command buffer only (no stage counters)";
                if (@available(macOS 11.0, iOS 14.0, *))
                {
                    if (!tried_samples[slot])
                    {
                        tried_samples[slot] = true;
                        if (![gpu supportsCounterSampling:MTLCounterSamplingPointAtStageBoundary]) return;
                        for (id<MTLCounterSet> set in gpu.counterSets)
                        {
                            if (![set.name isEqualToString:MTLCommonCounterSetTimestamp]) continue;
                            auto d = [MTLCounterSampleBufferDescriptor new];
                            d.counterSet = set;
                            d.storageMode = MTLStorageModeShared;
                            d.sampleCount = Profile::maxPasses * 4;
                            samples[slot] = [gpu newCounterSampleBufferWithDescriptor:d error:nil];
                            break;
                        }
                    }
                    timestamps = samples[slot];
                    if (timestamps)
                    {
                        frame.gpu_note = "Metal command buffer + raster stage intervals";
                        [gpu sampleTimestamps:&first_cpu gpuTimestamp:&first_gpu];
                    }
                }
            }

            void finishTiming(id<MTLDevice> gpu, id<MTLCommandBuffer> buffer)
            {
                if (!Profile::current || !Profile::current->gpu) return;
                auto result = Profile::current->gpu;
                auto counters = timestamps;
                const unsigned count = sample_count;
                const auto mapping = indices;
                double ms_per_tick = 0;
                if (@available(macOS 11.0, iOS 14.0, *))
                {
                    if (count)
                    {
                        MTLTimestamp cpu, ticks;
                        [gpu sampleTimestamps:&cpu gpuTimestamp:&ticks];
                        // Metal's CPU sample is in nanoseconds. Applying the
                        // mach_absolute_time conversion again inflates Apple Silicon results.
                        if (ticks > first_gpu && cpu > first_cpu)
                            ms_per_tick = double(cpu - first_cpu) / (ticks - first_gpu) / 1e6;
                    }
                }
                // Resolve before the existing frame semaphore releases this slot.
                [buffer addCompletedHandler:^(id<MTLCommandBuffer> completed) {
                    if (completed.status == MTLCommandBufferStatusCompleted)
                    {
                        if (completed.GPUEndTime > completed.GPUStartTime && completed.GPUStartTime > 0)
                            result->ms = (completed.GPUEndTime - completed.GPUStartTime) * 1000;
                        if (@available(macOS 11.0, iOS 14.0, *))
                        {
                            if (count && ms_per_tick > 0)
                            {
                                NSData *data = [counters resolveCounterRange:NSMakeRange(0, count * 4)];
                                auto *values = static_cast<const MTLCounterResultTimestamp *>(data.bytes);
                                if (data.length >= count * 4 * sizeof(*values))
                                    for (unsigned i = 0; i < count; ++i)
                                    {
                                        auto start = values[i * 4].timestamp, end = values[i * 4 + 3].timestamp;
                                        if (start && end > start && end != MTLCounterErrorValue)
                                            result->passes[mapping[i]] = (end - start) * ms_per_tick;
                                    }
                            }
                        }
                    }
                    result->ready.store(true);
                }];
            }

            MTLPipelineRHI *pipeline = nullptr;
            MTLBufferRHI *index_buffer = nullptr;
            uint64_t index_offset = 0;
            IndexType index_type = IndexType::UInt16;
            MTLRenderPassDescriptor *rate_output = nil;
            MTLFramebufferRHI *framebuffer = nullptr;
            MTLRenderPassRHI *pass = nullptr;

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
            void draw(uint32_t vertex_count, uint32_t first_vertex, uint32_t instance_count, uint32_t first_instance) override;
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
            void dispatch(uint32_t group_x, uint32_t group_y, uint32_t group_z) override;
            bool trySubmitIndependentCompute(ComputeRecord, void *, ComputeConsumer) override;
            void copyBufferToBuffer(RHIBuffer *src, uint64_t src_offset, RHIBuffer *dst, uint64_t dst_offset, uint64_t size) override;
            void copyBufferToImage(RHIBuffer *src, RHITexture *dst, const BufferImageCopy &region) override;
            void copyImageToBuffer(RHITexture *src, RHIBuffer *dst, const BufferImageCopy &region) override;
            void pipelineBarrier(const TextureBarrier *barriers, uint32_t count) override
            {
                // Metal tracks hazards for device-created resources; only the
                // layout bookkeeping shared with the other backends is kept.
                for (uint32_t i = 0; i < count; ++i)
                    if (barriers[i].texture) static_cast<MTLTextureRHI *>(barriers[i].texture)->setCurrentLayout(barriers[i].new_layout);
            }
            void bufferBarrier(RHIBuffer *, BufferAccess, BufferAccess) override
            {
                // MTLResource hazardTrackingMode is tracked for device-created
                // buffers, so the encoder transition is sufficient.
            }
            void generateMipmaps(RHITexture *texture) override;
            void blitImage(RHITexture *src, uint32_t src_mip, RHITexture *dst, uint32_t dst_mip,
                           uint32_t src_layer, uint32_t dst_layer, uint32_t layer_count, bool linear_filter) override;
            bool readImagePixels(RHITexture *src, uint32_t mip, uint32_t layer, void *dst, uint32_t dst_size_bytes) override;
            void *nativeHandle() const override { return (__bridge void *)cb; }

            void endEncoders()
            {
                if (render) { [render endEncoding]; render = nil; }
                if (compute) { [compute endEncoding]; compute = nil; compute_bound = false; }
                if (blit) { [blit endEncoding]; blit = nil; }
            }
            id<MTLComputeCommandEncoder> computeEncoder()
            {
                if (render) { [render endEncoding]; render = nil; }
                if (blit) { [blit endEncoding]; blit = nil; }
                if (!compute) compute = [cb computeCommandEncoder];
                return compute;
            }
            id<MTLBlitCommandEncoder> blitEncoder()
            {
                if (render) { [render endEncoding]; render = nil; }
                if (compute) { [compute endEncoding]; compute = nil; compute_bound = false; }
                if (!blit) blit = [cb blitCommandEncoder];
                return blit;
            }
        };

        //==================================================================
        // Device
        //==================================================================
        class MTLDeviceRHI : public RHIDevice
        {
        public:
            MetalRateResolve rate_resolve;
            id<MTLDevice> device = nil;
            id<MTLCommandQueue> queue = nil;
            id<MTLCommandQueue> compute_queue = nil;
            id<MTLSharedEvent> compute_done = nil;
            uint64_t compute_sequence = 0;
            id<MTLCommandBuffer> compute_tail = nil;
            CAMetalLayer *layer = nil;
            SDL_MetalView metal_view = nullptr;
            id<CAMetalDrawable> drawable = nil;
            dispatch_semaphore_t frame_semaphore = nullptr;
            bool depth24_supported = false;

            DeviceDesc desc_;
            DeviceInfo info_;
            SDL_Window *window = nullptr;
            uint32_t swapchain_w = 1, swapchain_h = 1;
            MTLRenderPassRHI *swapchain_pass = nullptr;
            MTLFramebufferRHI *swapchain_fb = nullptr;
            MTLCommandBufferRHI *frame_cmd = nullptr;
            uint32_t frame_slot = 0;
            uint64_t frame_number = 0;
            IRHIRayTracing *ray_tracing = nullptr;
            IRHIRayTracing *native_queries = nullptr;
            IRHIRayTracing *portableRayTracing() override { return ray_tracing; }
            bool in_frame = false;
            std::atomic<bool> device_lost{false};
            IRHIRayTracing *rayTracing() override { return native_queries ? native_queries : ray_tracing; }

            bool deviceLost() const override { return device_lost.load(std::memory_order_acquire); }

            void markDeviceLost(const char *reason)
            {
                if (!device_lost.exchange(true, std::memory_order_acq_rel))
                    GEN_LOG_ERROR("[Metal] device lost: %s", reason ? reason : "unknown error");
            }

            id<MTLCommandBuffer> newCommandBuffer(const char *operation)
            {
                if (!device || !queue)
                {
                    markDeviceLost(!device ? "Metal device is null" : "Metal command queue is null");
                    return nil;
                }
                id<MTLCommandBuffer> cb = [queue commandBuffer];
                if (!cb)
                {
                    GEN_LOG_ERROR("[Metal] failed to create command buffer for %s", operation ? operation : "unknown operation");
                    markDeviceLost("command buffer allocation failed");
                }
                return cb;
            }

            bool validSwapchain() const
            {
                return layer && swapchain_pass && swapchain_fb && swapchain_fb->is_swapchain &&
                       swapchain_fb->pass == swapchain_pass && swapchain_fb->attachments.size() == 1;
            }

            void rollbackFrameAcquire()
            {
                // Called only after frame_semaphore was successfully waited.
                drawable = nil;
                in_frame = false;
                if (frame_cmd)
                {
                    frame_cmd->endEncoders();
                    frame_cmd->cb = nil;
                }
                if (frame_semaphore) dispatch_semaphore_signal(frame_semaphore);
            }

            std::vector<MTLBufferRHI *> buffers;
            std::vector<MTLTextureRHI *> textures;
            std::vector<MTLSamplerRHI *> samplers;
            std::vector<MTLShaderRHI *> shaders;
            std::vector<MTLResourceLayoutRHI *> layouts;
            std::vector<MTLPipelineRHI *> pipelines;
            std::unordered_map<uint64_t, MTLRenderPassRHI *> passes;
            std::vector<MTLFramebufferRHI *> framebuffers;
            std::vector<MTLDescriptorSetRHI *> sets;
            std::vector<MTLCommandBufferRHI *> command_buffers;
            // Compiled MSL functions, keyed by (source hash + entry point) so
            // multi-entry libraries and runtime shader reloads never collide.
            struct FunctionKey
            {
                uint64_t code_hash = 0;
                size_t code_size = 0;
                std::string entry;
                bool operator==(const FunctionKey &o) const
                {
                    return code_hash == o.code_hash && code_size == o.code_size && entry == o.entry;
                }
            };
            struct FunctionKeyHash
            {
                size_t operator()(const FunctionKey &k) const noexcept
                {
                    size_t h = (size_t)k.code_hash;
                    h ^= k.code_size + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
                    h ^= std::hash<std::string>{}(k.entry) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
                    return h;
                }
            };
            std::unordered_map<FunctionKey, id<MTLFunction>, FunctionKeyHash> function_cache;

            ~MTLDeviceRHI() override { shutdown(); }

            MTLPixelFormat format(PixelFormat f) const { return mtlFormat(f, depth24_supported); }

            //--------------------------------------------------------------
            bool initialize(const DeviceDesc &d) override
            {
                desc_ = d;
                device_lost.store(false, std::memory_order_release);
                device = MTLCreateSystemDefaultDevice();
                if (!device)
                {
                    GEN_LOG_ERROR("[Metal] no Metal device available");
                    device_lost.store(true, std::memory_order_release);
                    return false;
                }
                queue = [device newCommandQueue];
                if (!queue)
                {
                    markDeviceLost("command queue creation failed");
                    return false;
                }
                frame_semaphore = dispatch_semaphore_create(kMetalFramesInFlight);
                if (!frame_semaphore)
                {
                    markDeviceLost("frame semaphore creation failed");
                    return false;
                }
#if TARGET_OS_OSX
                depth24_supported = device.depth24Stencil8PixelFormatSupported;
#endif
                info_.backend = BackendType::Metal;
                info_.device_name = device.name ? device.name.UTF8String : "Metal device";
                info_.api_version = "Metal (default shader target MSL 2.1)";
                info_.max_texture_size = 16384;
                info_.max_uniform_buffer_bindings = 31;
                info_.max_texture_image_units = 31;
                info_.max_uniform_buffer_range = 64 * 1024;
                info_.min_uniform_buffer_offset_alignment = 256;
                info_.max_push_constant_size = 4096;
                if (@available(macOS 10.14, iOS 12.0, *))
                    info_.max_storage_buffer_range = device.maxBufferLength;
                info_.max_compute_threads_x = (uint32_t)device.maxThreadsPerThreadgroup.width;
                if (@available(macOS 10.15, iOS 13.0, *))
                {
                    info_.supports_astc_ldr = [device supportsFamily:MTLGPUFamilyApple2];
                    info_.supports_etc2 = [device supportsFamily:MTLGPUFamilyApple1];
                }
                info_.supports_compute = true;
                auto &probes = info_.probes;
                probes = {};
                using P = ProbeState;
                probes.compute = {P::Exposed, "Metal compute pipeline"};
                if (@available(macOS 10.14, iOS 12.0, *))
                {
                    probes.async_compute = {P::Exposed, "MTLCommandQueue + MTLSharedEvent"};
                    compute_queue = [device newCommandQueue];
                    compute_queue.label = @"Genesis independent compute";
                    compute_done = [device newSharedEvent];
                    compute_sequence = 0;
                    info_.supports_async_compute = compute_queue && compute_done;
                }
                else probes.async_compute = {P::ApiLimited, "Metal shared events require macOS 10.14 or iOS 12."};
                // Family and OS checks do not compile test shaders or allocate a heap.
                if (@available(macOS 13.0, iOS 16.0, *))
                {
                    if ([device supportsFamily:MTLGPUFamilyApple7])
                    {
                        probes.mesh = {P::Exposed, "Metal mesh stage (Apple7 family or newer)"};
                        probes.task = {P::Exposed, "Metal object stage (Apple7 family or newer)"};
                        info_.supports_mesh_shader = true;
                        info_.supports_task_shader = true;
                    }
                    else if ([device supportsFamily:MTLGPUFamilyMetal3])
                    {
                        probes.mesh = {P::Exposed, "Metal mesh stage (Metal3 family)"};
                        probes.task = {P::Exposed, "Metal object stage (Metal3 family)"};
                        info_.supports_mesh_shader = true;
                        info_.supports_task_shader = true;
                    }
                }
                else probes.mesh = probes.task = {P::ApiLimited, "Mesh pipelines require macOS 13 / iOS 16"};
                if (@available(macOS 10.15.4, iOS 13.0, *))
                    probes.rate_map = {[device supportsRasterizationRateMapWithLayerCount:1] ?
                        P::Exposed : P::DriverLimited, "Metal rasterization rate map (one layer)"};
                if (@available(macOS 11.0, iOS 14.0, *))
                    info_.supports_vrs = probes.rate_map.state == P::Exposed;
                if (@available(macOS 11.0, iOS 13.0, *))
                {
                    if ([device supportsFamily:MTLGPUFamilyApple6] && device.sparseTileSizeInBytes > 0)
                        probes.sparse_2d = {P::Exposed, "Metal sparse tiles (Apple6+, nonzero tile size)"};
                }
                if (@available(macOS 12.0, iOS 14.0, *))
                    probes.acceleration = probes.inline_query = {device.supportsRaytracing ?
                        P::Exposed : P::DriverLimited, "MTLDevice.supportsRaytracing"};
                else probes.acceleration = probes.inline_query = {P::ApiLimited, "Metal query provider requires macOS 12"};
                probes.trace_rays = probes.indirect_rays = {P::ApiLimited, "Metal uses inline queries, no KHR shader groups or SBT"};
                info_.supports_geometry_shader = false;
                info_.supports_tessellation = false;
                info_.supports_multisample = true;
                info_.supports_srgb_framebuffer = true;
                info_.supports_indirect_draw = true;
                info_.supports_multi_draw_indirect = false;
                probes.indirect_draw = {P::Exposed, "Metal indirect draw arguments"};
                probes.multi_draw_indirect = {P::ApiLimited, "Metal encodes indirect draws individually without ICB"};
                info_.clip_depth_zero_to_one = true;
                info_.present_row0_top = true;
                info_.depth_format = depth24_supported ? PixelFormat::D24_UNORM_S8_UINT : PixelFormat::D32_SFLOAT_S8_UINT;
                info_.frames_in_flight = kMetalFramesInFlight;

                if (desc_.native_window && !desc_.headless)
                {
                    if (!createSwapchain(desc_.native_window, desc_.width, desc_.height)) return false;
                }
                GEN_LOG_INFO("[Metal] device: %s (depth %s)", info_.device_name.c_str(),
                             depth24_supported ? "D24S8" : "D32S8");
                ray_tracing = createSoftwareRayTracing(this);
                native_queries = createMetalRayQueries(device, queue);
                probes.rt_init_failed = probes.inline_query.state == P::Exposed && !native_queries;
                return true;
            }

            void shutdown() override
            {
                if (!device) return;
                waitIdle();
                delete native_queries;
                native_queries = nullptr;
                delete ray_tracing;
                ray_tracing = nullptr;
                for (auto *p : command_buffers) delete p;
                command_buffers.clear();
                delete frame_cmd;
                frame_cmd = nullptr;
                for (auto *p : sets) delete p;
                sets.clear();
                for (auto *p : framebuffers) delete p;
                framebuffers.clear();
                delete swapchain_fb;
                swapchain_fb = nullptr;
                for (auto &kv : passes) delete kv.second;
                passes.clear();
                swapchain_pass = nullptr;
                for (auto *p : pipelines) delete p;
                pipelines.clear();
                for (auto *p : layouts) delete p;
                layouts.clear();
                for (auto *p : shaders) delete p;
                shaders.clear();
                for (auto *p : samplers) delete p;
                samplers.clear();
                for (auto *p : textures) delete p;
                textures.clear();
                for (auto *p : buffers) delete p;
                buffers.clear();
                function_cache.clear();
                drawable = nil;
                if (metal_view)
                {
                    SDL_Metal_DestroyView(metal_view);
                    metal_view = nullptr;
                }
                layer = nil;
                compute_queue = nil;
                compute_done = nil;
                queue = nil;
                device = nil;
                frame_semaphore = nullptr;
            }

            BackendType backend() const override { return BackendType::Metal; }
            const DeviceInfo &info() const override { return info_; }
            const DeviceDesc &desc() const override { return desc_; }

            //--------------------------------------------------------------
            // Swapchain (CAMetalLayer owned by an SDL Metal view)
            //--------------------------------------------------------------
            bool createSwapchain(void *native_window, uint32_t width, uint32_t height) override
            {
                if (!native_window || !device || !queue)
                {
                    GEN_LOG_ERROR("[Metal] cannot create swapchain without a window, device and command queue");
                    if (!device || !queue) markDeviceLost("swapchain requested with a null device or queue");
                    return false;
                }
                window = static_cast<SDL_Window *>(native_window);
                if (!metal_view)
                {
                    metal_view = SDL_Metal_CreateView(window);
                    if (!metal_view)
                    {
                        GEN_LOG_ERROR("[Metal] SDL_Metal_CreateView failed: %s", SDL_GetError());
                        return false;
                    }
                    layer = (__bridge CAMetalLayer *)SDL_Metal_GetLayer(metal_view);
                }
                if (!layer)
                {
                    GEN_LOG_ERROR("[Metal] SDL returned a null CAMetalLayer: %s", SDL_GetError());
                    return false;
                }
                layer.device = device;
                layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
                layer.framebufferOnly = YES;
                layer.maximumDrawableCount = 3;
#if TARGET_OS_OSX
                layer.displaySyncEnabled = desc_.vsync ? YES : NO;
#endif
                if (!desc_.headless && window)
                {
                    int dw = 0, dh = 0;
                    SDL_Metal_GetDrawableSize(window, &dw, &dh);
                    if (dw > 0 && dh > 0)
                    {
                        width = (uint32_t)dw;
                        height = (uint32_t)dh;
                    }
                }
                resizeSwapchain(width, height);

                RenderPassDesc rpd;
                rpd.name = "swapchain";
                rpd.attachment_count = 1;
                rpd.attachments[0].format = PixelFormat::BGRA8_UNORM;
                rpd.attachments[0].load_op = LoadOp::Clear;
                rpd.attachments[0].store_op = StoreOp::Store;
                rpd.attachments[0].final_layout = TextureLayout::PresentSrc;
                swapchain_pass = static_cast<MTLRenderPassRHI *>(createRenderPass(rpd));
                if (!swapchain_pass)
                {
                    GEN_LOG_ERROR("[Metal] failed to create swapchain render pass");
                    return false;
                }
                if (!swapchain_fb) swapchain_fb = new MTLFramebufferRHI();
                swapchain_fb->pass = swapchain_pass;
                swapchain_fb->is_swapchain = true;
                swapchain_fb->name_ = "swapchain";
                swapchain_fb->attachments.assign(1, MTLFramebufferRHI::Attachment{});
                swapchain_fb->w = swapchain_w;
                swapchain_fb->h = swapchain_h;
                if (!validSwapchain())
                {
                    GEN_LOG_ERROR("[Metal] swapchain layer/pass/framebuffer validation failed");
                    return false;
                }
                return true;
            }

            void destroySwapchain() override
            {
                waitIdle();
                drawable = nil;
                delete swapchain_fb;
                swapchain_fb = nullptr;
                if (metal_view)
                {
                    SDL_Metal_DestroyView(metal_view);
                    metal_view = nullptr;
                }
                layer = nil;
            }

            void resizeSwapchain(uint32_t width, uint32_t height) override
            {
                if (width == 0 || height == 0) return;
                swapchain_w = width;
                swapchain_h = height;
                if (layer)
                {
                    if (desc_.native_window)
                    {
                        int ww = 0, wh = 0;
                        SDL_GetWindowSize(static_cast<SDL_Window *>(desc_.native_window), &ww, &wh);
                        if (ww > 0) layer.contentsScale = std::max(1.0, (double)swapchain_w / (double)ww);
                    }
                    layer.drawableSize = CGSizeMake(swapchain_w, swapchain_h);
                }
                if (swapchain_fb)
                {
                    swapchain_fb->w = swapchain_w;
                    swapchain_fb->h = swapchain_h;
                }
            }

            uint32_t swapchainWidth() const override { return swapchain_w; }
            uint32_t swapchainHeight() const override { return swapchain_h; }
            PixelFormat swapchainFormat() const override { return PixelFormat::BGRA8_UNORM; }

            //--------------------------------------------------------------
            // Frame loop
            //--------------------------------------------------------------
            bool beginFrame() override
            {
                if (!device || !queue || !frame_semaphore)
                {
                    markDeviceLost(!device ? "beginFrame with a null device" :
                                   (!queue ? "beginFrame with a null command queue" : "beginFrame without a frame semaphore"));
                    return false;
                }
                if (deviceLost())
                {
                    GEN_LOG_ERROR("[Metal] beginFrame rejected because the device is lost");
                    return false;
                }
                if (in_frame)
                {
                    // The active frame still owns one semaphore signal. Do not
                    // wait or roll it back a second time.
                    GEN_LOG_ERROR("[Metal] beginFrame called while another frame is active");
                    return false;
                }
                const bool needs_drawable = !desc_.headless;
                if (needs_drawable && !validSwapchain())
                {
                    GEN_LOG_ERROR("[Metal] visible frame requires a valid swapchain layer, render pass and framebuffer");
                    return false;
                }

                Profile::measure(GS_PROFILE_SITE(Fence), [&] { dispatch_semaphore_wait(frame_semaphore, DISPATCH_TIME_FOREVER); });
                drawable = nil;
                if (needs_drawable)
                {
                    @autoreleasepool
                    {
                        Profile::measure(GS_PROFILE_SITE(Drawable), [&] { drawable = [layer nextDrawable]; });
                    }
                    if (!drawable || !drawable.texture)
                    {
                        GEN_LOG_ERROR("[Metal] drawable acquisition failed; frame skipped");
                        rollbackFrameAcquire();
                        return false;
                    }
                }

                // No frame command buffer is allocated until drawable
                // acquisition has succeeded (headless frames need no drawable).
                if (!frame_cmd)
                {
                    frame_cmd = new MTLCommandBufferRHI();
                    frame_cmd->device = this;
                    frame_cmd->frame_buffer = true;
                }
                frame_cmd->begin(CommandBufferUsage::RenderFrame);
                if (!frame_cmd->cb)
                {
                    rollbackFrameAcquire();
                    return false;
                }

                ++frame_number;
                frame_slot = (uint32_t)(frame_number % kMetalFramesInFlight);
                frame_cmd->beginTiming(device, frame_slot);
                in_frame = true;
                return true;
            }

            RHICommandBuffer *currentCommandBuffer() override
            {
                return in_frame && frame_cmd && frame_cmd->cb ? frame_cmd : nullptr;
            }
            RHIRenderPass *swapchainRenderPass() override { return drawable && validSwapchain() ? swapchain_pass : nullptr; }
            RHIFramebuffer *currentSwapchainFramebuffer() override { return drawable && validSwapchain() ? swapchain_fb : nullptr; }

            void endFrame() override
            {
                if (!in_frame) return;
                in_frame = false;
                id<CAMetalDrawable> present_drawable = drawable;
                drawable = nil;
                if (!frame_cmd || !frame_cmd->cb || !frame_semaphore)
                {
                    GEN_LOG_ERROR("[Metal] endFrame has no valid command buffer; rolling back frame");
                    markDeviceLost("endFrame with a null command buffer or semaphore");
                    if (frame_cmd)
                    {
                        frame_cmd->endEncoders();
                        frame_cmd->cb = nil;
                    }
                    if (frame_semaphore) dispatch_semaphore_signal(frame_semaphore);
                    return;
                }

                frame_cmd->endEncoders();
                id<MTLCommandBuffer> cb = frame_cmd->cb;
                frame_cmd->cb = nil;
                frame_cmd->finishTiming(device, cb);
                dispatch_semaphore_t sema = frame_semaphore;
                [cb addCompletedHandler:^(id<MTLCommandBuffer> completed) {
                    if (completed.status == MTLCommandBufferStatusError || completed.error)
                    {
                        NSError *error = completed.error;
                        GEN_LOG_ERROR("[Metal] frame command buffer failed: %s",
                                      error ? error.localizedDescription.UTF8String : "unknown error");
                        markDeviceLost("frame command buffer completion error");
                    }
                    // Exactly one release for this successful beginFrame, on
                    // both successful and error completion.
                    dispatch_semaphore_signal(sema);
                }];
                if (present_drawable) Profile::measure(GS_PROFILE_SITE(Present), [&] { [cb presentDrawable:present_drawable]; });
                [cb commit];
            }

            uint32_t currentFrameIndex() const override { return frame_slot; }
            uint64_t frameNumber() const override { return frame_number; }

            void waitIdle() override
            {
                GS_PROFILE_SCOPE(Idle);
                if (!device && !queue) return;
                // Also cover callers that discarded an unsubmitted graphics recording.
                [compute_tail waitUntilCompleted];
                compute_tail = nil;
                // The queue executes in submission order: an empty buffer that
                // completes means everything before it has completed.
                id<MTLCommandBuffer> cb = newCommandBuffer("waitIdle");
                if (!cb) return;
                [cb commit];
                [cb waitUntilCompleted];
                if (cb.status == MTLCommandBufferStatusError || cb.error)
                {
                    NSError *error = cb.error;
                    GEN_LOG_ERROR("[Metal] waitIdle command buffer failed: %s",
                                  error ? error.localizedDescription.UTF8String : "unknown error");
                    markDeviceLost("waitIdle command buffer completion error");
                }
            }

            //--------------------------------------------------------------
            // Objects
            //--------------------------------------------------------------
            RHIBuffer *createBuffer(const BufferDesc &d) override
            {
                // Apple GPUs have unified memory: shared storage is both CPU
                // writable and fast to read on the GPU.
                id<MTLBuffer> b = [device newBufferWithLength:std::max<uint64_t>(d.size, 16)
                                                      options:MTLResourceStorageModeShared];
                if (!b)
                {
                    GEN_LOG_ERROR("[Metal] createBuffer('%s', %llu bytes) failed", d.name.c_str(), (unsigned long long)d.size);
                    return nullptr;
                }
                if (!d.name.empty()) b.label = nsString(d.name);
                if (d.initial_data && d.initial_data_size)
                    std::memcpy(b.contents, d.initial_data, (size_t)std::min(d.initial_data_size, d.size));
                MTLBufferRHI *out = new MTLBufferRHI();
                out->buffer = b;
                out->desc = d;
                out->desc.initial_data = nullptr;
                buffers.push_back(out);
                return out;
            }

            RHITexture *createTexture(const TextureDesc &d) override
            {
                if (pixelFormatIsCompressed(d.format) && !info_.supportsCompressedTexture(d)) return nullptr;
                MTLTextureDescriptor *td = [[MTLTextureDescriptor alloc] init];
                const bool cube = d.type == TextureType::TexCube;
                td.textureType = cube ? MTLTextureTypeCube
                                      : (d.type == TextureType::Tex3D ? MTLTextureType3D
                                                                      : (d.array_layers > 1 ? MTLTextureType2DArray : MTLTextureType2D));
                td.pixelFormat = format(d.format);
                if (td.pixelFormat == MTLPixelFormatInvalid)
                {
                    GEN_LOG_ERROR("[Metal] texture '%s': unsupported pixel format %u", d.name.c_str(), (unsigned)d.format);
                    return nullptr;
                }
                td.width = std::max(1u, d.width);
                td.height = std::max(1u, d.height);
                td.depth = d.type == TextureType::Tex3D ? std::max(1u, d.depth) : 1;
                td.mipmapLevelCount = std::max(1u, d.mip_levels);
                td.arrayLength = cube ? std::max(1u, d.array_layers) : (d.type == TextureType::Tex3D ? 1 : std::max(1u, d.array_layers));
                td.storageMode = MTLStorageModePrivate;
                MTLTextureUsage usage = MTLTextureUsageShaderRead;
                if (d.usage & ((uint32_t)TextureUsageFlagBits::RenderTarget | (uint32_t)TextureUsageFlagBits::DepthStencil))
                    usage |= MTLTextureUsageRenderTarget;
                if (d.usage & (uint32_t)TextureUsageFlagBits::Storage) usage |= MTLTextureUsageShaderWrite;
                td.usage = usage;
                id<MTLTexture> tex = [device newTextureWithDescriptor:td];
                if (!tex)
                {
                    GEN_LOG_ERROR("[Metal] createTexture('%s') failed", d.name.c_str());
                    return nullptr;
                }
                if (!d.name.empty()) tex.label = nsString(d.name);
                MTLTextureRHI *out = new MTLTextureRHI();
                out->texture = tex;
                out->desc_ = d;
                out->desc_.mip_levels = std::max(1u, d.mip_levels);
                textures.push_back(out);
                return out;
            }

            RHISampler *createSampler(const SamplerDesc &d) override
            {
                MTLSamplerDescriptor *sd = [[MTLSamplerDescriptor alloc] init];
                sd.minFilter = d.min_filter == FilterMode::Linear ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
                sd.magFilter = d.mag_filter == FilterMode::Linear ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
                sd.mipFilter = d.mipmap_mode == MipmapMode::Linear ? MTLSamplerMipFilterLinear : MTLSamplerMipFilterNearest;
                sd.sAddressMode = mtlAddress(d.address_u);
                sd.tAddressMode = mtlAddress(d.address_v);
                sd.rAddressMode = mtlAddress(d.address_w);
                sd.lodMinClamp = d.min_lod;
                sd.lodMaxClamp = std::max(d.min_lod, d.max_lod);
                sd.maxAnisotropy = (NSUInteger)std::max(1.0f, std::min(16.0f, d.max_anisotropy));
                if (d.compare_enable) sd.compareFunction = mtlCompare(d.compare_op);
                id<MTLSamplerState> s = [device newSamplerStateWithDescriptor:sd];
                if (!s) return nullptr;
                MTLSamplerRHI *out = new MTLSamplerRHI();
                out->sampler = s;
                out->desc_ = d;
                samplers.push_back(out);
                return out;
            }

            id<MTLFunction> compileFunction(const ShaderStageDesc &sd)
            {
                if (sd.code_type != ShaderCodeType::MslSource || !sd.code)
                {
                    GEN_LOG_ERROR("[Metal] shader '%s' is not MSL source", sd.name.c_str());
                    return nil;
                }
                const std::string entry = sd.entry.empty() ? "main0" : sd.entry;
                uint64_t h = 1469598103934665603ull;
                const uint8_t *bytes = static_cast<const uint8_t *>(sd.code);
                for (size_t i = 0; i < sd.code_size; ++i)
                {
                    h ^= bytes[i];
                    h *= 1099511628211ull;
                }
                FunctionKey key{h, (size_t)sd.code_size, entry};
                auto it = function_cache.find(key);
                if (it != function_cache.end()) return it->second;
                std::string src((const char *)sd.code, (size_t)sd.code_size);
                NSError *error = nil;
                MTLCompileOptions *opts = [[MTLCompileOptions alloc] init];
                opts.languageVersion = MTLLanguageVersion2_1;
                if (@available(macOS 12.0, *))
                    if (sd.requires_inline_ray_query) opts.languageVersion = MTLLanguageVersion2_4;
                if (@available(macOS 13.0, iOS 16.0, *))
                    if (sd.stage == ShaderStageFlagBits::Mesh || sd.stage == ShaderStageFlagBits::Task ||
                        sd.requires_mesh_shader)
                        opts.languageVersion = MTLLanguageVersion3_0;
                id<MTLLibrary> lib = [device newLibraryWithSource:nsString(src) options:opts error:&error];
                if (!lib)
                {
                    GEN_LOG_ERROR("[Metal] MSL compile failed for '%s': %s", sd.name.c_str(),
                                  error ? error.localizedDescription.UTF8String : "unknown error");
                    return nil;
                }
                id<MTLFunction> fn = [lib newFunctionWithName:nsString(entry)];
                if (!fn)
                {
                    GEN_LOG_ERROR("[Metal] entry point '%s' missing in '%s'", entry.c_str(), sd.name.c_str());
                    return nil;
                }
                function_cache[key] = fn;
                return fn;
            }

            RHIShader *createShader(const ShaderStageDesc &sd) override
            {
                GS_PROFILE_SCOPE(Shader);
                id<MTLFunction> fn = compileFunction(sd);
                if (!fn) return nullptr;
                MTLShaderRHI *out = new MTLShaderRHI();
                out->function = fn;
                out->stage_ = sd.stage;
                out->name_ = sd.name;
                shaders.push_back(out);
                return out;
            }

            RHIResourceLayout *createResourceLayout(const ResourceLayoutDesc &d) override
            {
                MTLResourceLayoutRHI *out = new MTLResourceLayoutRHI();
                out->desc_ = d;
                layouts.push_back(out);
                return out;
            }

            RHIPipeline *createPipeline(const PipelineDesc &d) override
            {
                GS_PROFILE_SCOPE(Pipeline);
                if (d.is_compute)
                {
                    id<MTLFunction> fn = nil;
                    for (const ShaderStageDesc &sd : d.shaders)
                        if (sd.stage == ShaderStageFlagBits::Compute) { fn = compileFunction(sd); break; }
                    if (!fn)
                    {
                        GEN_LOG_ERROR("[Metal] compute pipeline '%s' has no compute stage", d.name.c_str());
                        return nullptr;
                    }
                    NSError *error = nil;
                    id<MTLComputePipelineState> state = [device newComputePipelineStateWithFunction:fn error:&error];
                    if (!state)
                    {
                        GEN_LOG_ERROR("[Metal] compute pipeline '%s' creation failed: %s", d.name.c_str(),
                                      error ? error.localizedDescription.UTF8String : "unknown error");
                        return nullptr;
                    }
                    MTLPipelineRHI *out = new MTLPipelineRHI();
                    out->compute_state = state;
                    out->compute_ = true;
                    out->desc_ = d;
                    out->desc_.shaders.clear();
                    pipelines.push_back(out);
                    return out;
                }
                if (d.is_mesh_pipeline)
                {
                    if (@available(macOS 13.0, iOS 16.0, *))
                    {
                        if (!info_.supports_mesh_shader)
                        {
                            GEN_LOG_ERROR("[Metal] mesh pipeline '%s' unsupported on this device", d.name.c_str());
                            return nullptr;
                        }
                        MTLMeshRenderPipelineDescriptor *mpd = [[MTLMeshRenderPipelineDescriptor alloc] init];
                        mpd.label = nsString(d.name);
                        for (const ShaderStageDesc &sd : d.shaders)
                        {
                            id<MTLFunction> fn = compileFunction(sd);
                            if (!fn) return nullptr;
                            if (sd.stage == ShaderStageFlagBits::Task) mpd.objectFunction = fn;
                            else if (sd.stage == ShaderStageFlagBits::Mesh) mpd.meshFunction = fn;
                            else if (sd.stage == ShaderStageFlagBits::Fragment) mpd.fragmentFunction = fn;
                        }
                        if (!mpd.meshFunction)
                        {
                            GEN_LOG_ERROR("[Metal] mesh pipeline '%s' has no mesh stage", d.name.c_str());
                            return nullptr;
                        }
                        const uint32_t obj_threads = std::max(1u, d.task_workgroup_x) *
                                                     std::max(1u, d.task_workgroup_y) *
                                                     std::max(1u, d.task_workgroup_z);
                        const uint32_t mesh_threads = std::max(1u, d.mesh_workgroup_x) *
                                                      std::max(1u, d.mesh_workgroup_y) *
                                                      std::max(1u, d.mesh_workgroup_z);
                        if (mpd.objectFunction && obj_threads > 0)
                            mpd.maxTotalThreadsPerObjectThreadgroup = obj_threads;
                        if (mesh_threads > 0)
                            mpd.maxTotalThreadsPerMeshThreadgroup = mesh_threads;
                        if (d.mesh_payload_size > 0)
                            mpd.payloadMemoryLength = d.mesh_payload_size;
                        uint32_t color_index = 0;
                        for (uint32_t i = 0; i < d.color_format_count && i < 8; ++i)
                        {
                            if (d.color_formats[i] == PixelFormat::Undefined) continue;
                            const BlendAttachmentState &b =
                                d.blend.attachments[std::min(i, std::max(1u, d.blend.attachment_count) - 1)];
                            MTLRenderPipelineColorAttachmentDescriptor *ca = mpd.colorAttachments[color_index++];
                            ca.pixelFormat = format(d.color_formats[i]);
                            ca.writeMask = mtlWriteMask(b.write_mask);
                            ca.blendingEnabled = b.blend_enable ? YES : NO;
                            ca.sourceRGBBlendFactor = mtlBlendFactor(b.src_color);
                            ca.destinationRGBBlendFactor = mtlBlendFactor(b.dst_color);
                            ca.rgbBlendOperation = mtlBlendOp(b.color_op);
                            ca.sourceAlphaBlendFactor = mtlBlendFactor(b.src_alpha);
                            ca.destinationAlphaBlendFactor = mtlBlendFactor(b.dst_alpha);
                            ca.alphaBlendOperation = mtlBlendOp(b.alpha_op);
                        }
                        if (d.depth_format != PixelFormat::Undefined)
                        {
                            MTLPixelFormat df = format(d.depth_format);
                            mpd.depthAttachmentPixelFormat = df;
                            if (formatHasStencil(df)) mpd.stencilAttachmentPixelFormat = df;
                        }
                        NSError *error = nil;
                        id<MTLRenderPipelineState> state = [device newRenderPipelineStateWithMeshDescriptor:mpd
                                                                                                    options:MTLPipelineOptionNone
                                                                                                 reflection:nil
                                                                                                      error:&error];
                        if (!state)
                        {
                            GEN_LOG_ERROR("[Metal] mesh pipeline '%s' creation failed: %s", d.name.c_str(),
                                          error ? error.localizedDescription.UTF8String : "unknown error");
                            return nullptr;
                        }
                        MTLDepthStencilDescriptor *dsd = [[MTLDepthStencilDescriptor alloc] init];
                        dsd.depthCompareFunction = d.depth_stencil.depth_test ? mtlCompare(d.depth_stencil.depth_compare) : MTLCompareFunctionAlways;
                        dsd.depthWriteEnabled = (d.depth_stencil.depth_test && d.depth_stencil.depth_write) ? YES : NO;
                        id<MTLDepthStencilState> depth_state = [device newDepthStencilStateWithDescriptor:dsd];
                        MTLPipelineRHI *out = new MTLPipelineRHI();
                        out->state = state;
                        out->depth_state = depth_state;
                        out->mesh_ = true;
                        out->task_wg_x = std::max(1u, d.task_workgroup_x);
                        out->task_wg_y = std::max(1u, d.task_workgroup_y);
                        out->task_wg_z = std::max(1u, d.task_workgroup_z);
                        out->mesh_wg_x = std::max(1u, d.mesh_workgroup_x);
                        out->mesh_wg_y = std::max(1u, d.mesh_workgroup_y);
                        out->mesh_wg_z = std::max(1u, d.mesh_workgroup_z);
                        out->desc_ = d;
                        out->desc_.shaders.clear();
                        out->primitive = mtlPrimitive(d.topology);
                        out->cull = d.rasterizer.cull_mode == CullMode::None    ? MTLCullModeNone
                                    : d.rasterizer.cull_mode == CullMode::Front ? MTLCullModeFront
                                                                                : MTLCullModeBack;
                        out->winding = d.rasterizer.front_face == FrontFace::CounterClockwise ? MTLWindingClockwise : MTLWindingCounterClockwise;
                        out->fill = d.rasterizer.polygon_mode == PolygonMode::Line ? MTLTriangleFillModeLines : MTLTriangleFillModeFill;
                        out->clip = d.rasterizer.depth_clamp ? MTLDepthClipModeClamp : MTLDepthClipModeClip;
                        out->stencil_reference = d.depth_stencil.stencil_reference;
                        pipelines.push_back(out);
                        return out;
                    }
                    GEN_LOG_ERROR("[Metal] mesh pipeline '%s' requires macOS 13+", d.name.c_str());
                    return nullptr;
                }
                MTLRenderPipelineDescriptor *pd = [[MTLRenderPipelineDescriptor alloc] init];
                pd.label = nsString(d.name);
                for (const ShaderStageDesc &sd : d.shaders)
                {
                    id<MTLFunction> fn = compileFunction(sd);
                    if (!fn) return nullptr;
                    if (sd.stage == ShaderStageFlagBits::Vertex) pd.vertexFunction = fn;
                    else if (sd.stage == ShaderStageFlagBits::Fragment) pd.fragmentFunction = fn;
                }
                if (!pd.vertexFunction)
                {
                    GEN_LOG_ERROR("[Metal] pipeline '%s' has no vertex stage", d.name.c_str());
                    return nullptr;
                }

                if (d.vertex_layout.valid())
                {
                    MTLVertexDescriptor *vd = [[MTLVertexDescriptor alloc] init];
                    for (const VertexAttribute &a : d.vertex_layout.attributes)
                    {
                        vd.attributes[a.location].format = mtlVertexFormat(a.format);
                        vd.attributes[a.location].offset = a.offset;
                        vd.attributes[a.location].bufferIndex = kMetalVertexBufferSlot;
                    }
                    vd.layouts[kMetalVertexBufferSlot].stride = d.vertex_layout.stride;
                    vd.layouts[kMetalVertexBufferSlot].stepFunction =
                        d.vertex_layout.per_instance ? MTLVertexStepFunctionPerInstance : MTLVertexStepFunctionPerVertex;
                    vd.layouts[kMetalVertexBufferSlot].stepRate = 1;
                    pd.vertexDescriptor = vd;
                }

                uint32_t color_index = 0;
                for (uint32_t i = 0; i < d.color_format_count && i < 8; ++i)
                {
                    if (d.color_formats[i] == PixelFormat::Undefined) continue;
                    const BlendAttachmentState &b = d.blend.attachments[std::min(i, std::max(1u, d.blend.attachment_count) - 1)];
                    MTLRenderPipelineColorAttachmentDescriptor *ca = pd.colorAttachments[color_index++];
                    ca.pixelFormat = format(d.color_formats[i]);
                    ca.writeMask = mtlWriteMask(b.write_mask);
                    ca.blendingEnabled = b.blend_enable ? YES : NO;
                    ca.sourceRGBBlendFactor = mtlBlendFactor(b.src_color);
                    ca.destinationRGBBlendFactor = mtlBlendFactor(b.dst_color);
                    ca.rgbBlendOperation = mtlBlendOp(b.color_op);
                    ca.sourceAlphaBlendFactor = mtlBlendFactor(b.src_alpha);
                    ca.destinationAlphaBlendFactor = mtlBlendFactor(b.dst_alpha);
                    ca.alphaBlendOperation = mtlBlendOp(b.alpha_op);
                }
                if (d.depth_format != PixelFormat::Undefined)
                {
                    MTLPixelFormat df = format(d.depth_format);
                    pd.depthAttachmentPixelFormat = df;
                    if (formatHasStencil(df)) pd.stencilAttachmentPixelFormat = df;
                }
                pd.inputPrimitiveTopology = (d.topology == PrimitiveTopology::LineList || d.topology == PrimitiveTopology::LineStrip)
                                                ? MTLPrimitiveTopologyClassLine
                                                : (d.topology == PrimitiveTopology::PointList ? MTLPrimitiveTopologyClassPoint
                                                                                               : MTLPrimitiveTopologyClassTriangle);

                NSError *error = nil;
                id<MTLRenderPipelineState> state = [device newRenderPipelineStateWithDescriptor:pd error:&error];
                if (!state)
                {
                    GEN_LOG_ERROR("[Metal] pipeline '%s' creation failed: %s", d.name.c_str(),
                                  error ? error.localizedDescription.UTF8String : "unknown error");
                    return nullptr;
                }

                MTLDepthStencilDescriptor *dsd = [[MTLDepthStencilDescriptor alloc] init];
                // GL/Vulkan never write depth when the depth test is disabled.
                dsd.depthCompareFunction = d.depth_stencil.depth_test ? mtlCompare(d.depth_stencil.depth_compare) : MTLCompareFunctionAlways;
                dsd.depthWriteEnabled = (d.depth_stencil.depth_test && d.depth_stencil.depth_write) ? YES : NO;
                if (d.depth_stencil.stencil_test)
                {
                    MTLStencilDescriptor *st = [[MTLStencilDescriptor alloc] init];
                    st.stencilCompareFunction = mtlCompare(d.depth_stencil.stencil_compare);
                    st.readMask = d.depth_stencil.stencil_read_mask;
                    st.writeMask = d.depth_stencil.stencil_write_mask;
                    st.depthStencilPassOperation = MTLStencilOperationReplace;
                    dsd.frontFaceStencil = st;
                    dsd.backFaceStencil = st;
                }

                MTLPipelineRHI *out = new MTLPipelineRHI();
                out->state = state;
                out->depth_state = [device newDepthStencilStateWithDescriptor:dsd];
                out->desc_ = d;
                out->desc_.shaders.clear();
                out->primitive = mtlPrimitive(d.topology);
                out->cull = d.rasterizer.cull_mode == CullMode::None    ? MTLCullModeNone
                            : d.rasterizer.cull_mode == CullMode::Front ? MTLCullModeFront
                                                                        : MTLCullModeBack;
                // The MSL vertex stages flip clip-space y (SPIRV-Cross
                // --flip-vert-y) so rows match GL/Vulkan; that mirrors the
                // winding, hence engine CCW == Metal clockwise.
                out->winding = d.rasterizer.front_face == FrontFace::CounterClockwise ? MTLWindingClockwise : MTLWindingCounterClockwise;
                out->fill = d.rasterizer.polygon_mode == PolygonMode::Line ? MTLTriangleFillModeLines : MTLTriangleFillModeFill;
                out->clip = d.rasterizer.depth_clamp ? MTLDepthClipModeClamp : MTLDepthClipModeClip;
                out->stencil_reference = d.depth_stencil.stencil_reference;
                pipelines.push_back(out);
                return out;
            }

            RHIRenderPass *createRenderPass(const RenderPassDesc &d) override
            {
                uint64_t h = 1469598103934665603ull;
                auto mix = [&](uint64_t v) { h ^= v; h *= 1099511628211ull; };
                mix(d.attachment_count);
                for (uint32_t i = 0; i < d.attachment_count; ++i)
                {
                    const AttachmentDesc &a = d.attachments[i];
                    mix((uint64_t)a.format);
                    mix((uint64_t)a.load_op);
                    mix((uint64_t)a.store_op);
                    mix((uint64_t)a.stencil_load_op);
                    mix((uint64_t)a.initial_layout);
                    mix((uint64_t)a.final_layout);
                    mix(a.is_depth_stencil ? 1 : 0);
                }
                auto it = passes.find(h);
                if (it != passes.end()) return it->second;
                MTLRenderPassRHI *out = new MTLRenderPassRHI();
                out->desc_ = d;
                out->hash = h;
                passes[h] = out;
                return out;
            }

            RHIFramebuffer *createFramebuffer(const FramebufferDesc &d) override
            {
                MTLFramebufferRHI *out = new MTLFramebufferRHI();
                out->pass = static_cast<MTLRenderPassRHI *>(createRenderPass(d.render_pass));
                out->w = std::max(1u, d.width);
                out->h = std::max(1u, d.height);
                out->name_ = d.name;
                for (const auto &a : d.attachments)
                {
                    MTLFramebufferRHI::Attachment att;
                    att.texture = static_cast<MTLTextureRHI *>(a.texture);
                    att.mip = a.mip_level;
                    att.layer = a.array_layer;
                    out->attachments.push_back(att);
                }
                framebuffers.push_back(out);
                return out;
            }

            RHIDescriptorSet *createDescriptorSet(RHIResourceLayout *layout, uint32_t set_index) override
            {
                MTLDescriptorSetRHI *out = new MTLDescriptorSetRHI();
                out->layout_ = static_cast<MTLResourceLayoutRHI *>(layout);
                out->set_index = set_index;
                sets.push_back(out);
                return out;
            }

            RHICommandBuffer *createCommandBuffer(CommandBufferUsage) override
            {
                MTLCommandBufferRHI *out = new MTLCommandBufferRHI();
                out->device = this;
                command_buffers.push_back(out);
                return out;
            }

            template <typename T>
            static bool eraseAndDelete(std::vector<T *> &list, T *p)
            {
                auto it = std::find(list.begin(), list.end(), p);
                if (it == list.end()) return false;
                list.erase(it);
                delete p;
                return true;
            }

            void destroyBuffer(RHIBuffer *p) override { if (p) eraseAndDelete(buffers, static_cast<MTLBufferRHI *>(p)); }
            void destroyTexture(RHITexture *p) override { if (p) eraseAndDelete(textures, static_cast<MTLTextureRHI *>(p)); }
            void destroySampler(RHISampler *p) override { if (p) eraseAndDelete(samplers, static_cast<MTLSamplerRHI *>(p)); }
            void destroyShader(RHIShader *p) override { if (p) eraseAndDelete(shaders, static_cast<MTLShaderRHI *>(p)); }
            void destroyResourceLayout(RHIResourceLayout *p) override { if (p) eraseAndDelete(layouts, static_cast<MTLResourceLayoutRHI *>(p)); }
            void destroyPipeline(RHIPipeline *p) override { if (p) eraseAndDelete(pipelines, static_cast<MTLPipelineRHI *>(p)); }
            void destroyFramebuffer(RHIFramebuffer *p) override { if (p) eraseAndDelete(framebuffers, static_cast<MTLFramebufferRHI *>(p)); }
            void destroyDescriptorSet(RHIDescriptorSet *p) override { if (p) eraseAndDelete(sets, static_cast<MTLDescriptorSetRHI *>(p)); }
            void destroyCommandBuffer(RHICommandBuffer *p) override
            {
                MTLCommandBufferRHI *c = static_cast<MTLCommandBufferRHI *>(p);
                if (!c) return;
                c->endEncoders();
                eraseAndDelete(command_buffers, c);
            }
            void destroyRenderPass(RHIRenderPass *p) override
            {
                MTLRenderPassRHI *rp = static_cast<MTLRenderPassRHI *>(p);
                if (!rp) return;
                auto it = passes.find(rp->hash);
                if (it != passes.end() && it->second == rp) passes.erase(it);
                if (rp == swapchain_pass) swapchain_pass = nullptr;
                delete rp;
            }

            //--------------------------------------------------------------
            // Uploads (synchronous, like the other backends)
            //--------------------------------------------------------------
            void writeBuffer(RHIBuffer *buffer, const void *data, uint64_t size, uint64_t offset) override
            {
                Profile::Scope timing(GS_PROFILE_SITE(Upload), size);
                MTLBufferRHI *b = static_cast<MTLBufferRHI *>(buffer);
                if (!b || !data || !size) return;
                if (offset + size > b->desc.size)
                {
                    GEN_LOG_ERROR("[Metal] writeBuffer('%s') out of range", b->desc.name.c_str());
                    return;
                }
                std::memcpy((uint8_t *)b->buffer.contents + offset, data, (size_t)size);
            }

            void writeTexture(RHITexture *texture, const void *data, uint64_t size, uint32_t width, uint32_t height,
                              uint32_t mip, uint32_t base_layer, uint32_t layer_count) override
            {
                Profile::Scope timing(GS_PROFILE_SITE(Upload), size);
                MTLTextureRHI *t = static_cast<MTLTextureRHI *>(texture);
                if (!t || !data || !size) return;
                const PixelFormat pf = t->format();
                const uint32_t src_bpp = pixelFormatBytesPerPixel(pf);
                const uint32_t dst_bpp = mtlBytesPerPixel(pf);
                const bool blocks = pixelFormatIsCompressed(pf);
                const size_t row_bytes = blocks ? textureLevelBytes(pf, width, 1) : size_t(width) * dst_bpp;
                const size_t layer_src = textureLevelBytes(pf, width, height);
                const size_t layer_dst = blocks ? layer_src : row_bytes * height;
                if (!layer_src || size / layer_src < layer_count) return;
                id<MTLBuffer> staging = [device newBufferWithLength:std::max<size_t>(layer_dst * layer_count, 16)
                                                            options:MTLResourceStorageModeShared];
                if (!staging)
                {
                    GEN_LOG_ERROR("[Metal] writeTexture staging buffer allocation failed");
                    return;
                }
                const uint8_t *src = static_cast<const uint8_t *>(data);
                uint8_t *dst = (uint8_t *)staging.contents;
                for (uint32_t l = 0; l < layer_count; ++l)
                {
                    if (src_bpp == dst_bpp)
                    {
                        std::memcpy(dst + l * layer_dst, src + l * layer_src, std::min(layer_src, (size_t)size - l * layer_src));
                    }
                    else
                    {
                        // RGB8 / RGB32F are stored with an alpha channel.
                        const uint32_t comp = src_bpp == 3 ? 1 : 4;
                        const uint32_t channels = 3;
                        for (size_t px = 0; px < (size_t)width * height; ++px)
                        {
                            const uint8_t *s = src + l * layer_src + px * src_bpp;
                            uint8_t *dd = dst + l * layer_dst + px * dst_bpp;
                            std::memcpy(dd, s, channels * comp);
                            if (comp == 1) dd[3] = 255;
                            else { float one = 1.0f; std::memcpy(dd + 12, &one, 4); }
                        }
                    }
                }
                id<MTLCommandBuffer> cb = newCommandBuffer("writeTexture");
                if (!cb) return;
                id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
                if (!blit)
                {
                    GEN_LOG_ERROR("[Metal] writeTexture failed to create a blit encoder");
                    return;
                }
                const bool is_3d = t->desc().type == TextureType::Tex3D;
                for (uint32_t l = 0; l < layer_count; ++l)
                {
                    [blit copyFromBuffer:staging
                             sourceOffset:l * layer_dst
                        sourceBytesPerRow:row_bytes
                      sourceBytesPerImage:layer_dst
                               sourceSize:MTLSizeMake(width, height, 1)
                                toTexture:t->texture
                         destinationSlice:is_3d ? 0 : base_layer + l
                         destinationLevel:mip
                        destinationOrigin:MTLOriginMake(0, 0, is_3d ? base_layer + l : 0)];
                }
                [blit endEncoding];
                [cb commit];
                Profile::measure(GS_PROFILE_SITE(TransferWait), [&] { [cb waitUntilCompleted]; });
                if (cb.status == MTLCommandBufferStatusError || cb.error)
                {
                    GEN_LOG_ERROR("[Metal] writeTexture command buffer failed: %s",
                                  cb.error ? cb.error.localizedDescription.UTF8String : "unknown error");
                    markDeviceLost("writeTexture command buffer completion error");
                    return;
                }
                t->setCurrentLayout(TextureLayout::ShaderReadOnlyOptimal);
            }

            void submitImmediate(void (*record_fn)(RHICommandBuffer *, void *), void *user_data) override
            {
                if (!record_fn)
                {
                    GEN_LOG_ERROR("[Metal] submitImmediate called without a record function");
                    return;
                }
                MTLCommandBufferRHI cmd;
                cmd.device = this;
                cmd.begin(CommandBufferUsage::OneTimeSubmit);
                if (!cmd.cb) return;
                record_fn(&cmd, user_data);
                cmd.end();
                [cmd.cb commit];
                Profile::measure(GS_PROFILE_SITE(TransferWait), [&] { [cmd.cb waitUntilCompleted]; });
                if (cmd.cb.status == MTLCommandBufferStatusError || cmd.cb.error)
                {
                    NSError *error = cmd.cb.error;
                    GEN_LOG_ERROR("[Metal] immediate command buffer failed: %s",
                                  error ? error.localizedDescription.UTF8String : "unknown error");
                    markDeviceLost("immediate command buffer completion error");
                }
                cmd.cb = nil;
            }

            void submitAndWait(RHICommandBuffer *c) override
            {
                MTLCommandBufferRHI *cmd = static_cast<MTLCommandBufferRHI *>(c);
                if (!cmd || !cmd->cb) return;
                cmd->endEncoders();
                [cmd->cb commit];
                Profile::measure(GS_PROFILE_SITE(TransferWait), [&] { [cmd->cb waitUntilCompleted]; });
                if (cmd->cb.status == MTLCommandBufferStatusError || cmd->cb.error)
                {
                    GEN_LOG_ERROR("[Metal] command buffer failed: %s",
                                  cmd->cb.error ? cmd->cb.error.localizedDescription.UTF8String : "unknown");
                    markDeviceLost("submitAndWait command buffer completion error");
                }
                cmd->cb = nil;
            }
        };

        //==================================================================
        // Command buffer implementation
        //==================================================================
        bool MTLCommandBufferRHI::trySubmitIndependentCompute(ComputeRecord record, void *context, ComputeConsumer)
        {
            if (!record || !cb || render || !device || !device->compute_queue || !device->compute_done ||
                device->deviceLost()) return false;
            if (@available(macOS 10.14, iOS 12.0, *))
            {
                MTLCommandBufferRHI producer;
                producer.device = device;
                producer.cb = [device->compute_queue commandBuffer];
                if (!producer.cb || !producer.computeEncoder()) return false;
                producer.cb.label = @"Genesis independent compute";
                const bool ok = record(&producer, context);
                producer.endEncoders();
                if (!ok) return false;
                const uint64_t value = ++device->compute_sequence;
                id<MTLSharedEvent> event = device->compute_done;
                [producer.cb encodeSignalEvent:event value:value];
                // An encoder fault may prevent the GPU signal. Release the waiting
                // frame even on device loss, without capturing this stack wrapper.
                MTLDeviceRHI *owner = device;
                [producer.cb addCompletedHandler:^(id<MTLCommandBuffer> completed) {
                    if (completed.status == MTLCommandBufferStatusError || completed.error)
                    {
                        owner->markDeviceLost("independent compute command buffer failed");
                        if (event.signaledValue < value) event.signaledValue = value;
                    }
                }];
                endEncoders();
                [cb encodeWaitForEvent:event value:value];
                [producer.cb commit];
                device->compute_tail = producer.cb;
                return true;
            }
            return false;
        }

        void MTLCommandBufferRHI::begin(CommandBufferUsage)
        {
            endEncoders();
            cb = nil;
            if (!device)
            {
                GEN_LOG_ERROR("[Metal] cannot begin a command buffer without a device");
                return;
            }
            cb = device->newCommandBuffer("RHICommandBuffer::begin");
            pipeline = nullptr;
            index_buffer = nullptr;
            framebuffer = nullptr;
            pass = nullptr;
            compute_bound = false;
        }

        void MTLCommandBufferRHI::end()
        {
            endEncoders();
        }

        void MTLCommandBufferRHI::beginRenderPass(RHIRenderPass *rp, RHIFramebuffer *rfb, const RenderPassBeginInfo &info)
        {
            MTLRenderPassRHI *p = static_cast<MTLRenderPassRHI *>(rp);
            MTLFramebufferRHI *fb = static_cast<MTLFramebufferRHI *>(rfb);
            if (!p || !fb || !cb)
            {
                GEN_LOG_ERROR("[Metal] beginRenderPass requires a render pass, framebuffer and command buffer");
                return;
            }
            auto passesCompatible = [](const MTLRenderPassRHI *a, const MTLRenderPassRHI *b) -> bool
            {
                if (a == b) return true;
                if (!a || !b) return false;
                if (a->desc_.attachment_count != b->desc_.attachment_count) return false;
                for (uint32_t i = 0; i < a->desc_.attachment_count; ++i)
                {
                    if (a->desc_.attachments[i].format != b->desc_.attachments[i].format ||
                        a->desc_.attachments[i].is_depth_stencil != b->desc_.attachments[i].is_depth_stencil)
                        return false;
                }
                return true;
            };
            if (!passesCompatible(fb->pass, p))
            {
                GEN_LOG_ERROR("[Metal] framebuffer/render pass mismatch in beginRenderPass");
                return;
            }
            if (fb->is_swapchain &&
                (device->desc_.headless || !device->drawable || !device->validSwapchain() ||
                 !passesCompatible(device->swapchain_pass, p) || device->swapchain_fb != fb))
            {
                GEN_LOG_ERROR("[Metal] swapchain render pass requires a visible drawable and matching layer/pass/framebuffer");
                return;
            }
            endEncoders();

            MTLRenderPassDescriptor *rpd = [MTLRenderPassDescriptor renderPassDescriptor];
            if (!rpd)
            {
                GEN_LOG_ERROR("[Metal] failed to allocate render pass descriptor");
                return;
            }
            const RenderPassDesc &d = p->desc_;
            uint32_t color_index = 0;
            for (uint32_t i = 0; i < d.attachment_count; ++i)
            {
                const AttachmentDesc &ad = d.attachments[i];
                const RenderPassBeginInfo::ClearValue cv = i < info.clear_count ? info.clears[i] : RenderPassBeginInfo::ClearValue();
                id<MTLTexture> tex = nil;
                uint32_t mip = 0, layer = 0;
                if (fb->is_swapchain)
                {
                    if (!ad.is_depth_stencil) tex = device->drawable.texture;
                }
                else if (i < fb->attachments.size() && fb->attachments[i].texture)
                {
                    tex = fb->attachments[i].texture->texture;
                    mip = fb->attachments[i].mip;
                    layer = fb->attachments[i].layer;
                }
                if (!tex) continue;
                const MTLLoadAction load = ad.load_op == LoadOp::Clear ? MTLLoadActionClear
                                           : ad.load_op == LoadOp::Load ? MTLLoadActionLoad
                                                                        : MTLLoadActionDontCare;
                const MTLStoreAction store = ad.store_op == StoreOp::Store ? MTLStoreActionStore : MTLStoreActionDontCare;
                if (ad.is_depth_stencil)
                {
                    rpd.depthAttachment.texture = tex;
                    rpd.depthAttachment.level = mip;
                    rpd.depthAttachment.slice = layer;
                    rpd.depthAttachment.loadAction = load;
                    rpd.depthAttachment.storeAction = store;
                    rpd.depthAttachment.clearDepth = cv.depth;
                    if (formatHasStencil(tex.pixelFormat))
                    {
                        rpd.stencilAttachment.texture = tex;
                        rpd.stencilAttachment.level = mip;
                        rpd.stencilAttachment.slice = layer;
                        rpd.stencilAttachment.loadAction = ad.stencil_load_op == LoadOp::Load ? MTLLoadActionLoad
                                                           : ad.stencil_load_op == LoadOp::Clear ? MTLLoadActionClear
                                                                                                 : MTLLoadActionDontCare;
                        rpd.stencilAttachment.storeAction = ad.stencil_store_op == StoreOp::Store ? MTLStoreActionStore : MTLStoreActionDontCare;
                        rpd.stencilAttachment.clearStencil = cv.stencil;
                    }
                }
                else
                {
                    MTLRenderPassColorAttachmentDescriptor *ca = rpd.colorAttachments[color_index++];
                    ca.texture = tex;
                    ca.level = mip;
                    ca.slice = layer;
                    ca.loadAction = load;
                    ca.storeAction = store;
                    ca.clearColor = MTLClearColorMake(cv.color[0], cv.color[1], cv.color[2], cv.color[3]);
                }
            }
            rate_output = nil;
            if (@available(macOS 11.0, iOS 14.0, *))
            {
                if (!info.variable_rate && fb->rate.attempted &&
                    rpd.colorAttachments[0].loadAction == MTLLoadActionClear)
                    fb->rate = {}; // disabling VRS releases its private attachments
                auto dst = rpd.colorAttachments[0].texture;
                auto z = rpd.depthAttachment.texture;
                if (info.variable_rate && device->info().supports_vrs && d.attachment_count == 2 &&
                    dst.pixelFormat == MTLPixelFormatRGBA16Float && z && rpd.stencilAttachment.texture == z &&
                    rpd.colorAttachments[0].loadAction == MTLLoadActionClear &&
                    rpd.depthAttachment.loadAction == MTLLoadActionClear &&
                    device->rate_resolve.prepare(device->device, z.pixelFormat) &&
                    fb->rate.prepare(device->device, dst, z))
                {
                    rate_output = [rpd copy];
                    rpd.rasterizationRateMap = fb->rate.map;
                    rpd.colorAttachments[0].texture = fb->rate.color;
                    rpd.depthAttachment.texture = rpd.stencilAttachment.texture = fb->rate.depth;
                }
                if (timestamps && Profile::current && Profile::current->raster &&
                    Profile::current->active_pass >= 0 && sample_count < Profile::maxPasses)
                {
                    auto a = rpd.sampleBufferAttachments[0];
                    unsigned base = sample_count * 4;
                    a.sampleBuffer = timestamps;
                    a.startOfVertexSampleIndex = base;
                    a.endOfVertexSampleIndex = base + 1;
                    a.startOfFragmentSampleIndex = base + 2;
                    a.endOfFragmentSampleIndex = base + 3;
                    indices[sample_count++] = Profile::current->active_pass;
                }
            }
            render = [cb renderCommandEncoderWithDescriptor:rpd];
            if (!render)
            {
                GEN_LOG_ERROR("[Metal] failed to begin render pass '%s'", d.name.c_str());
                return;
            }
            if (rate_output)
                *info.variable_rate = {"metal_rate_map", uint32_t(fb->rate.color.width), uint32_t(fb->rate.color.height), true};
            framebuffer = fb;
            pass = p;
            MTLViewport vp{0.0, 0.0, (double)fb->w, (double)fb->h, 0.0, 1.0};
            [render setViewport:vp];
        }

        void MTLCommandBufferRHI::endRenderPass()
        {
            if (render)
            {
                [render endEncoding];
                render = nil;
            }
            if (rate_output && framebuffer)
            {
                device->rate_resolve.encode(cb, framebuffer->rate, rate_output);
                rate_output = nil;
            }
            if (framebuffer && pass)
            {
                for (uint32_t i = 0; i < pass->desc_.attachment_count && i < framebuffer->attachments.size(); ++i)
                    if (framebuffer->attachments[i].texture)
                        framebuffer->attachments[i].texture->setCurrentLayout(pass->desc_.attachments[i].final_layout);
            }
            framebuffer = nullptr;
            pass = nullptr;
            pipeline = nullptr;
        }

        void MTLCommandBufferRHI::bindPipeline(RHIPipeline *p)
        {
            pipeline = static_cast<MTLPipelineRHI *>(p);
            if (!pipeline) return;
            if (pipeline->compute_)
            {
                id<MTLComputeCommandEncoder> enc = computeEncoder();
                if (!enc) return;
                [enc setComputePipelineState:pipeline->compute_state];
                compute_bound = true;
                return;
            }
            if (!render) return;
            [render setRenderPipelineState:pipeline->state];
            [render setDepthStencilState:pipeline->depth_state];
            [render setCullMode:pipeline->cull];
            [render setFrontFacingWinding:pipeline->winding];
            [render setTriangleFillMode:pipeline->fill];
            [render setDepthClipMode:pipeline->clip];
            [render setStencilReferenceValue:pipeline->stencil_reference];
        }

        void MTLCommandBufferRHI::bindVertexBuffer(RHIBuffer *buffer, uint64_t offset)
        {
            MTLBufferRHI *b = static_cast<MTLBufferRHI *>(buffer);
            if (!render || !b) return;
            [render setVertexBuffer:b->buffer offset:offset atIndex:kMetalVertexBufferSlot];
        }

        void MTLCommandBufferRHI::bindIndexBuffer(RHIBuffer *buffer, IndexType type, uint64_t offset)
        {
            index_buffer = static_cast<MTLBufferRHI *>(buffer);
            index_type = type;
            index_offset = offset;
        }

        void MTLCommandBufferRHI::bindDescriptorSets(RHIPipeline *, RHIDescriptorSet *const *bound, uint32_t set_count,
                                                     const uint32_t *dynamic_offsets, uint32_t offset_count)
        {
            id<MTLComputeCommandEncoder> compute_enc = (compute && compute_bound) ? compute : nil;
            if (!render && !compute_enc) return;
            uint32_t dyn = 0;
            for (uint32_t s = 0; s < set_count; ++s)
            {
                MTLDescriptorSetRHI *set = static_cast<MTLDescriptorSetRHI *>(bound[s]);
                if (!set) continue;
                for (const auto &kv : set->entries)
                {
                    const MTLDescriptorSetRHI::Entry &e = kv.second;
                    const uint32_t slot = e.texture ? flatTextureUnit(set->set_index, kv.first) : set->set_index * 8 + kv.first;
                    if (e.scene) bindMetalScene(compute_enc, e.scene, slot);
                    else if (resourceTypeIsBuffer(e.type))
                    {
                        uint64_t offset = e.offset;
                        if ((e.type == ResourceType::UniformBufferDynamic || e.type == ResourceType::StorageBufferDynamic) &&
                            dynamic_offsets && dyn < offset_count)
                            offset += dynamic_offsets[dyn++];
                        if (!e.buffer) continue;
                        if (compute_enc) [compute_enc setBuffer:e.buffer->buffer offset:offset atIndex:slot];
                        if (render)
                        {
                            if (pipeline && pipeline->mesh_)
                            {
                                if (@available(macOS 13.0, iOS 16.0, *))
                                {
                                    [render setObjectBuffer:e.buffer->buffer offset:offset atIndex:slot];
                                    [render setMeshBuffer:e.buffer->buffer offset:offset atIndex:slot];
                                }
                            }
                            else
                            {
                                [render setVertexBuffer:e.buffer->buffer offset:offset atIndex:slot];
                            }
                            [render setFragmentBuffer:e.buffer->buffer offset:offset atIndex:slot];
                        }
                    }
                    else if (e.texture)
                    {
                        if (compute_enc) [compute_enc setTexture:e.texture->texture atIndex:slot];
                        if (render)
                        {
                            if (pipeline && pipeline->mesh_)
                            {
                                if (@available(macOS 13.0, iOS 16.0, *))
                                {
                                    [render setObjectTexture:e.texture->texture atIndex:slot];
                                    [render setMeshTexture:e.texture->texture atIndex:slot];
                                }
                            }
                            else
                            {
                                [render setVertexTexture:e.texture->texture atIndex:slot];
                            }
                            [render setFragmentTexture:e.texture->texture atIndex:slot];
                        }
                        if (e.sampler && slot < 16)
                        {
                            if (compute_enc) [compute_enc setSamplerState:e.sampler->sampler atIndex:slot];
                            if (render)
                            {
                                if (pipeline && pipeline->mesh_)
                                {
                                    if (@available(macOS 13.0, iOS 16.0, *))
                                    {
                                        [render setObjectSamplerState:e.sampler->sampler atIndex:slot];
                                        [render setMeshSamplerState:e.sampler->sampler atIndex:slot];
                                    }
                                }
                                else
                                {
                                    [render setVertexSamplerState:e.sampler->sampler atIndex:slot];
                                }
                                [render setFragmentSamplerState:e.sampler->sampler atIndex:slot];
                            }
                        }
                    }
                }
            }
        }

        void MTLCommandBufferRHI::setPushConstants(const void *data, uint32_t size)
        {
            if (!data || !size) return;
            if (compute && compute_bound) [compute setBytes:data length:size atIndex:kMetalPushConstantSlot];
            if (render)
            {
                if (pipeline && pipeline->mesh_)
                {
                    if (@available(macOS 13.0, iOS 16.0, *))
                    {
                        [render setObjectBytes:data length:size atIndex:kMetalPushConstantSlot];
                        [render setMeshBytes:data length:size atIndex:kMetalPushConstantSlot];
                    }
                }
                else
                {
                    [render setVertexBytes:data length:size atIndex:kMetalPushConstantSlot];
                }
                [render setFragmentBytes:data length:size atIndex:kMetalPushConstantSlot];
            }
        }

        void MTLCommandBufferRHI::setViewport(const Viewport &vp)
        {
            if (!render) return;
            MTLViewport v{vp.x, vp.y, vp.width, vp.height, vp.min_depth, vp.max_depth};
            [render setViewport:v];
        }

        void MTLCommandBufferRHI::setScissor(const Rect2D &rect)
        {
            if (!render || !framebuffer) return;
            // Metal rejects scissor rectangles outside the attachment.
            int32_t x0 = std::max(0, rect.x), y0 = std::max(0, rect.y);
            int32_t x1 = std::min((int32_t)framebuffer->w, rect.x + (int32_t)rect.width);
            int32_t y1 = std::min((int32_t)framebuffer->h, rect.y + (int32_t)rect.height);
            MTLScissorRect r{(NSUInteger)x0, (NSUInteger)y0, (NSUInteger)std::max(0, x1 - x0), (NSUInteger)std::max(0, y1 - y0)};
            [render setScissorRect:r];
        }

        void MTLCommandBufferRHI::draw(uint32_t vertex_count, uint32_t first_vertex, uint32_t instance_count, uint32_t first_instance)
        {
            if (!render || !pipeline || !vertex_count) return;
            [render drawPrimitives:pipeline->primitive
                       vertexStart:first_vertex
                       vertexCount:vertex_count
                     instanceCount:std::max(1u, instance_count)
                      baseInstance:first_instance];
        }

        void MTLCommandBufferRHI::drawIndexed(uint32_t index_count, uint32_t first_index, int32_t vertex_offset,
                                              uint32_t instance_count, uint32_t first_instance)
        {
            if (!render || !pipeline || !index_buffer || !index_count) return;
            const uint32_t stride = index_type == IndexType::UInt32 ? 4 : 2;
            [render drawIndexedPrimitives:pipeline->primitive
                               indexCount:index_count
                                indexType:index_type == IndexType::UInt32 ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16
                              indexBuffer:index_buffer->buffer
                        indexBufferOffset:index_offset + (uint64_t)first_index * stride
                            instanceCount:std::max(1u, instance_count)
                               baseVertex:vertex_offset
                             baseInstance:first_instance];
        }

        void MTLCommandBufferRHI::drawIndirect(RHIBuffer *indirect_buffer, uint64_t offset, uint32_t draw_count,
                                               uint32_t stride)
        {
            MTLBufferRHI *b = static_cast<MTLBufferRHI *>(indirect_buffer);
            if (!render || !pipeline || !b || !draw_count) return;
            const uint32_t step = stride ? stride : (uint32_t)sizeof(DrawIndirectCommand);
            for (uint32_t i = 0; i < draw_count; ++i)
            {
                [render drawPrimitives:pipeline->primitive
                        indirectBuffer:b->buffer
                  indirectBufferOffset:(NSUInteger)(offset + (uint64_t)i * step)];
            }
        }

        void MTLCommandBufferRHI::drawIndexedIndirect(RHIBuffer *indirect_buffer, uint64_t offset, uint32_t draw_count,
                                                      uint32_t stride)
        {
            MTLBufferRHI *b = static_cast<MTLBufferRHI *>(indirect_buffer);
            if (!render || !pipeline || !index_buffer || !b || !draw_count) return;
            const uint32_t step = stride ? stride : (uint32_t)sizeof(DrawIndexedIndirectCommand);
            const MTLIndexType mtl_idx = (index_type == IndexType::UInt32) ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16;
            for (uint32_t i = 0; i < draw_count; ++i)
            {
                [render drawIndexedPrimitives:pipeline->primitive
                                    indexType:mtl_idx
                                  indexBuffer:index_buffer->buffer
                            indexBufferOffset:(NSUInteger)index_offset
                               indirectBuffer:b->buffer
                         indirectBufferOffset:(NSUInteger)(offset + (uint64_t)i * step)];
            }
        }

        void MTLCommandBufferRHI::drawMeshTasks(uint32_t group_x, uint32_t group_y, uint32_t group_z)
        {
            if (!render || !pipeline || !pipeline->mesh_ || !group_x || !group_y || !group_z) return;
            if (@available(macOS 13.0, iOS 16.0, *))
            {
                [render drawMeshThreadgroups:MTLSizeMake(group_x, group_y, group_z)
                 threadsPerObjectThreadgroup:MTLSizeMake(pipeline->task_wg_x, pipeline->task_wg_y, pipeline->task_wg_z)
                   threadsPerMeshThreadgroup:MTLSizeMake(pipeline->mesh_wg_x, pipeline->mesh_wg_y, pipeline->mesh_wg_z)];
            }
        }

        void MTLCommandBufferRHI::drawMeshTasksIndirect(RHIBuffer *indirect_buffer, uint64_t offset, uint32_t draw_count,
                                                        uint32_t stride)
        {
            MTLBufferRHI *b = static_cast<MTLBufferRHI *>(indirect_buffer);
            if (!render || !pipeline || !pipeline->mesh_ || !b || !draw_count) return;
            if (@available(macOS 13.0, iOS 16.0, *))
            {
                const uint32_t step = stride ? stride : (uint32_t)sizeof(DrawMeshTasksIndirectCommand);
                for (uint32_t i = 0; i < draw_count; ++i)
                {
                    [render drawMeshThreadgroupsWithIndirectBuffer:b->buffer
                                              indirectBufferOffset:(NSUInteger)(offset + (uint64_t)i * step)
                                       threadsPerObjectThreadgroup:MTLSizeMake(pipeline->task_wg_x, pipeline->task_wg_y, pipeline->task_wg_z)
                                         threadsPerMeshThreadgroup:MTLSizeMake(pipeline->mesh_wg_x, pipeline->mesh_wg_y, pipeline->mesh_wg_z)];
                }
            }
        }

        bool MTLCommandBufferRHI::dispatchIndirect(RHIBuffer *args, uint64_t offset)
        {
            if (!validDispatchArgs(args, offset)) return false;
            if (!compute || !compute_bound || !pipeline || !pipeline->compute_state) return false;
            const auto &desc = pipeline->desc_;
            [compute dispatchThreadgroupsWithIndirectBuffer:static_cast<MTLBufferRHI *>(args)->buffer
                                      indirectBufferOffset:offset
                                     threadsPerThreadgroup:MTLSizeMake(std::max(1u, desc.compute_workgroup_x),
                                                                       std::max(1u, desc.compute_workgroup_y),
                                                                       std::max(1u, desc.compute_workgroup_z))];
            return true;
        }

        void MTLCommandBufferRHI::dispatch(uint32_t group_x, uint32_t group_y, uint32_t group_z)
        {
            if (!compute || !compute_bound || !pipeline || !pipeline->compute_state) return;
            const uint32_t wx = std::max(1u, pipeline->desc_.compute_workgroup_x);
            const uint32_t wy = std::max(1u, pipeline->desc_.compute_workgroup_y);
            const uint32_t wz = std::max(1u, pipeline->desc_.compute_workgroup_z);
            [compute dispatchThreadgroups:MTLSizeMake(group_x, group_y, group_z)
                    threadsPerThreadgroup:MTLSizeMake(wx, wy, wz)];
        }

        void MTLCommandBufferRHI::copyBufferToBuffer(RHIBuffer *src, uint64_t src_offset, RHIBuffer *dst, uint64_t dst_offset, uint64_t size)
        {
            MTLBufferRHI *s = static_cast<MTLBufferRHI *>(src);
            MTLBufferRHI *d = static_cast<MTLBufferRHI *>(dst);
            if (!s || !d || !cb) return;
            [blitEncoder() copyFromBuffer:s->buffer sourceOffset:src_offset toBuffer:d->buffer destinationOffset:dst_offset size:size];
        }

        void MTLCommandBufferRHI::copyBufferToImage(RHIBuffer *src, RHITexture *dst, const BufferImageCopy &r)
        {
            MTLBufferRHI *s = static_cast<MTLBufferRHI *>(src);
            MTLTextureRHI *t = static_cast<MTLTextureRHI *>(dst);
            if (!s || !t || !cb) return;
            const uint32_t bpp = mtlBytesPerPixel(t->format());
            const uint32_t row_px = r.buffer_row_length ? r.buffer_row_length : r.width;
            const uint32_t rows = r.buffer_image_height ? r.buffer_image_height : r.height;
            const bool blocks = pixelFormatIsCompressed(t->format());
            const auto pitch = blocks ? textureLevelBytes(t->format(), row_px, 1) : uint64_t(row_px) * bpp;
            const auto layer = blocks ? textureLevelBytes(t->format(), row_px, rows) : pitch * rows;
            id<MTLBlitCommandEncoder> b = blitEncoder();
            for (uint32_t l = 0; l < std::max(1u, r.layer_count); ++l)
            {
                [b copyFromBuffer:s->buffer
                         sourceOffset:r.buffer_offset + (uint64_t)l * layer
                    sourceBytesPerRow:(NSUInteger)pitch
                  sourceBytesPerImage:(NSUInteger)layer
                           sourceSize:MTLSizeMake(r.width, r.height, std::max(1u, r.depth))
                            toTexture:t->texture
                     destinationSlice:r.base_layer + l
                     destinationLevel:r.mip_level
                    destinationOrigin:MTLOriginMake(r.offset_x, r.offset_y, r.offset_z)];
            }
        }

        void MTLCommandBufferRHI::copyImageToBuffer(RHITexture *src, RHIBuffer *dst, const BufferImageCopy &r)
        {
            MTLTextureRHI *t = static_cast<MTLTextureRHI *>(src);
            MTLBufferRHI *d = static_cast<MTLBufferRHI *>(dst);
            if (!t || !d || !cb) return;
            const uint32_t bpp = mtlBytesPerPixel(t->format());
            const uint32_t row_px = r.buffer_row_length ? r.buffer_row_length : r.width;
            const uint32_t rows = r.buffer_image_height ? r.buffer_image_height : r.height;
            const bool blocks = pixelFormatIsCompressed(t->format());
            const auto pitch = blocks ? textureLevelBytes(t->format(), row_px, 1) : uint64_t(row_px) * bpp;
            const auto layer = blocks ? textureLevelBytes(t->format(), row_px, rows) : pitch * rows;
            id<MTLBlitCommandEncoder> b = blitEncoder();
            for (uint32_t l = 0; l < std::max(1u, r.layer_count); ++l)
            {
                [b copyFromTexture:t->texture
                                 sourceSlice:r.base_layer + l
                                 sourceLevel:r.mip_level
                                sourceOrigin:MTLOriginMake(r.offset_x, r.offset_y, r.offset_z)
                                  sourceSize:MTLSizeMake(r.width, r.height, std::max(1u, r.depth))
                                    toBuffer:d->buffer
                           destinationOffset:r.buffer_offset + (uint64_t)l * layer
                      destinationBytesPerRow:(NSUInteger)pitch
                    destinationBytesPerImage:(NSUInteger)layer];
            }
        }

        void MTLCommandBufferRHI::generateMipmaps(RHITexture *texture)
        {
            MTLTextureRHI *t = static_cast<MTLTextureRHI *>(texture);
            if (!t || !cb || t->mipLevels() < 2) return;
            [blitEncoder() generateMipmapsForTexture:t->texture];
            t->setCurrentLayout(TextureLayout::ShaderReadOnlyOptimal);
        }

        void MTLCommandBufferRHI::blitImage(RHITexture *src, uint32_t src_mip, RHITexture *dst, uint32_t dst_mip,
                                            uint32_t src_layer, uint32_t dst_layer, uint32_t layer_count, bool)
        {
            MTLTextureRHI *s = static_cast<MTLTextureRHI *>(src);
            MTLTextureRHI *d = static_cast<MTLTextureRHI *>(dst);
            if (!s || !d || !cb) return;
            const uint32_t sw = std::max(1u, s->width() >> src_mip), sh = std::max(1u, s->height() >> src_mip);
            const uint32_t dw = std::max(1u, d->width() >> dst_mip), dh = std::max(1u, d->height() >> dst_mip);
            if (sw != dw || sh != dh)
            {
                GEN_LOG_WARN("[Metal] blitImage only supports equal sizes (%ux%u -> %ux%u); use a render pass to scale",
                             sw, sh, dw, dh);
                return;
            }
            id<MTLBlitCommandEncoder> b = blitEncoder();
            for (uint32_t l = 0; l < layer_count; ++l)
            {
                [b copyFromTexture:s->texture
                          sourceSlice:src_layer + l
                          sourceLevel:src_mip
                         sourceOrigin:MTLOriginMake(0, 0, 0)
                           sourceSize:MTLSizeMake(sw, sh, 1)
                            toTexture:d->texture
                     destinationSlice:dst_layer + l
                     destinationLevel:dst_mip
                    destinationOrigin:MTLOriginMake(0, 0, 0)];
            }
        }

        bool MTLCommandBufferRHI::readImagePixels(RHITexture *src, uint32_t mip, uint32_t layer, void *dst, uint32_t dst_size_bytes)
        {
            GS_PROFILE_SCOPE(Readback);
            MTLTextureRHI *t = static_cast<MTLTextureRHI *>(src);
            if (!t || pixelFormatIsCompressed(t->format()) || !dst) return false;
            if (render)
            {
                GEN_LOG_ERROR("[Metal] readImagePixels called inside a render pass");
                return false;
            }
            const uint32_t w = std::max(1u, t->width() >> mip), h = std::max(1u, t->height() >> mip);
            const uint32_t bpp = pixelFormatBytesPerPixel(t->format());
            const uint32_t mtl_bpp = mtlBytesPerPixel(t->format());
            if (dst_size_bytes < w * h * bpp)
            {
                GEN_LOG_ERROR("[Metal] readImagePixels: destination too small");
                return false;
            }
            id<MTLBuffer> staging = [device->device newBufferWithLength:(NSUInteger)w * h * mtl_bpp options:MTLResourceStorageModeShared];
            if (!staging)
            {
                GEN_LOG_ERROR("[Metal] readImagePixels staging buffer allocation failed");
                return false;
            }
            id<MTLCommandBuffer> once = device->newCommandBuffer("readImagePixels");
            if (!once) return false;
            id<MTLBlitCommandEncoder> b = [once blitCommandEncoder];
            if (!b)
            {
                GEN_LOG_ERROR("[Metal] readImagePixels failed to create a blit encoder");
                return false;
            }
            const bool is_3d = (t->desc().type == TextureType::Tex3D);
            [b copyFromTexture:t->texture
                             sourceSlice:is_3d ? 0 : layer
                             sourceLevel:mip
                            sourceOrigin:MTLOriginMake(0, 0, is_3d ? layer : 0)
                              sourceSize:MTLSizeMake(w, h, 1)
                                toBuffer:staging
                       destinationOffset:0
                  destinationBytesPerRow:(NSUInteger)w * mtl_bpp
                destinationBytesPerImage:(NSUInteger)w * h * mtl_bpp];
            [b endEncoding];
            [once commit];
            Profile::measure(GS_PROFILE_SITE(TransferWait), [&] { [once waitUntilCompleted]; });
            if (once.status == MTLCommandBufferStatusError || once.error)
            {
                GEN_LOG_ERROR("[Metal] readImagePixels command buffer failed: %s",
                              once.error ? once.error.localizedDescription.UTF8String : "unknown error");
                device->markDeviceLost("readImagePixels command buffer completion error");
                return false;
            }
            if (bpp == mtl_bpp)
            {
                std::memcpy(dst, staging.contents, (size_t)w * h * bpp);
            }
            else
            {
                const uint8_t *s = (const uint8_t *)staging.contents;
                uint8_t *d = static_cast<uint8_t *>(dst);
                for (size_t px = 0; px < (size_t)w * h; ++px) std::memcpy(d + px * bpp, s + px * mtl_bpp, bpp);
            }
            return true;
        }

        RHIDevice *createMetalDevice() { return new MTLDeviceRHI(); }

    } // namespace RHI
} // namespace Genesis
