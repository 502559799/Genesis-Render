/*
 * Genesis Render - RHI descriptor structs
 *
 * Plain-data descriptions of every GPU object the engine can create.
 * Both backends (OpenGL / Vulkan) consume exactly these structs, so renderer
 * code never mentions a native API type.
 */
#ifndef __GENESIS_RHI_DESC_HPP__
#define __GENESIS_RHI_DESC_HPP__

#include "rhi_enums.hpp"
#include "capabilities.hpp"
#include <string>
#include <vector>

namespace Genesis
{
    namespace RHI
    {
        //------------------------------------------------------------------
        // Buffer
        //------------------------------------------------------------------
        struct BufferDesc
        {
            uint64_t size = 0;
            BufferUsageFlags usage = (uint32_t)BufferUsageFlagBits::Vertex;
            MemoryUsage memory_usage = MemoryUsage::GpuOnly;
            const void *initial_data = nullptr;
            uint64_t initial_data_size = 0;
            std::string name;
            // Explicit opt-in for producer buffers used from both graphics and compute.
            bool allow_async_compute = false;
            // CPU-owned append-only frame regions. May coalesce host flushes
            // until queue submission. Never opt in GPU-written buffers.
            bool frame_upload = false;
        };

        //------------------------------------------------------------------
        // Sampler
        //------------------------------------------------------------------
        struct SamplerDesc
        {
            FilterMode min_filter = FilterMode::Linear;
            FilterMode mag_filter = FilterMode::Linear;
            MipmapMode mipmap_mode = MipmapMode::Linear;
            AddressMode address_u = AddressMode::Repeat;
            AddressMode address_v = AddressMode::Repeat;
            AddressMode address_w = AddressMode::Repeat;
            CompareOp compare_op = CompareOp::Always;
            bool compare_enable = false;
            float min_lod = 0.0f;
            float max_lod = 16.0f;
            float border_color[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            float max_anisotropy = 1.0f;
            std::string name;
        };

        //------------------------------------------------------------------
        // Texture
        //------------------------------------------------------------------
        struct TextureDesc
        {
            TextureType type = TextureType::Tex2D;
            PixelFormat format = PixelFormat::RGBA8_UNORM;
            uint32_t width = 1;
            uint32_t height = 1;
            uint32_t depth = 1;
            uint32_t array_layers = 1; // 6 for cubemaps
            uint32_t mip_levels = 1;
            uint32_t sample_count = 1;
            TextureUsageFlags usage = (uint32_t)TextureUsageFlagBits::Sampled;
            MemoryUsage memory_usage = MemoryUsage::GpuOnly;
            bool generate_mipmaps = false;
            std::string name;

            uint32_t layerCount() const
            {
                return type == TextureType::TexCube ? 6u * array_layers : array_layers;
            }
        };

        //------------------------------------------------------------------
        // Shader
        //------------------------------------------------------------------
        struct ShaderStageDesc
        {
            ShaderStageFlagBits stage = ShaderStageFlagBits::Vertex;
            ShaderCodeType code_type = ShaderCodeType::GlslSource;
            const void *code = nullptr; // GLSL source (NUL terminated) or SPIR-V words
            uint64_t code_size = 0;     // bytes
            std::string entry = "main";
            std::string name;
            bool requires_inline_ray_query = false;
            bool requires_mesh_shader = false;
        };

        //------------------------------------------------------------------
        // Vertex layout
        //------------------------------------------------------------------
        struct VertexAttribute
        {
            uint32_t location = 0;
            VertexFormat format = VertexFormat::Float3;
            uint32_t offset = 0;
        };

        struct VertexLayout
        {
            std::vector<VertexAttribute> attributes;
            uint32_t stride = 0;
            bool per_instance = false; // for instanced attribute streams

            bool valid() const { return stride > 0 && !attributes.empty(); }
        };

        //------------------------------------------------------------------
        // Resource (descriptor) layout
        //
        // `name` is mandatory for the OpenGL backend: it is the uniform block
        // name (buffers) or the sampler uniform name (images) used in GLSL.
        // The Vulkan backend uses set/binding only and ignores the name.
        //------------------------------------------------------------------
        struct ResourceBinding
        {
            uint32_t set = 0;
            uint32_t binding = 0;
            ResourceType type = ResourceType::UniformBuffer;
            ShaderStageFlags stages = (uint32_t)ShaderStageFlagBits::Vertex;
            uint32_t count = 1;
            std::string name;
            // Raw float/depth reads paired with a nearest-only sampler.
            bool unfilterable_float = false;
            // Storage buffer bound read-only (required by WebGPU in vertex/fragment stages).
            bool read_only = false;
        };

        struct ResourceLayoutDesc
        {
            std::vector<ResourceBinding> bindings;
            uint32_t push_constant_size = 0;
            ShaderStageFlags push_constant_stages = (uint32_t)ShaderStageFlagBits::Vertex |
                                                    (uint32_t)ShaderStageFlagBits::Fragment;
            std::string name;
        };

        //------------------------------------------------------------------
        // Pipeline state
        //------------------------------------------------------------------
        struct RasterizerState
        {
            CullMode cull_mode = CullMode::Back;
            FrontFace front_face = FrontFace::CounterClockwise;
            PolygonMode polygon_mode = PolygonMode::Fill;
            float line_width = 1.0f;
            bool depth_clamp = false;
        };

        struct DepthStencilState
        {
            bool depth_test = true;
            bool depth_write = true;
            CompareOp depth_compare = CompareOp::LessOrEqual;
            bool stencil_test = false;
            CompareOp stencil_compare = CompareOp::Always;
            uint32_t stencil_reference = 0;
            uint32_t stencil_read_mask = 0xff;
            uint32_t stencil_write_mask = 0xff;
        };

        struct BlendAttachmentState
        {
            bool blend_enable = false;
            BlendFactor src_color = BlendFactor::SrcAlpha;
            BlendFactor dst_color = BlendFactor::OneMinusSrcAlpha;
            BlendOp color_op = BlendOp::Add;
            BlendFactor src_alpha = BlendFactor::One;
            BlendFactor dst_alpha = BlendFactor::OneMinusSrcAlpha;
            BlendOp alpha_op = BlendOp::Add;
            ColorComponentFlags write_mask = (uint32_t)ColorComponentFlagBits::All;
        };

        struct BlendState
        {
            BlendAttachmentState attachments[8];
            uint32_t attachment_count = 1;
            float blend_constant[4] = {0, 0, 0, 0};
        };

        struct PipelineDesc
        {
            std::vector<ShaderStageDesc> shaders;
            VertexLayout vertex_layout;
            PrimitiveTopology topology = PrimitiveTopology::TriangleList;
            RasterizerState rasterizer;
            DepthStencilState depth_stencil;
            BlendState blend;
            ResourceLayoutDesc resource_layout; // inlined; the backend caches shared layouts
            bool is_compute = false;
            uint32_t compute_workgroup_x = 1;
            uint32_t compute_workgroup_y = 1;
            uint32_t compute_workgroup_z = 1;
            // Mesh / Task (Object) graphics pipeline (replaces Vertex Input + Vertex stage).
            bool is_mesh_pipeline = false;
            uint32_t task_workgroup_x = 1;
            uint32_t task_workgroup_y = 1;
            uint32_t task_workgroup_z = 1;
            uint32_t mesh_workgroup_x = 1;
            uint32_t mesh_workgroup_y = 1;
            uint32_t mesh_workgroup_z = 1;
            uint32_t mesh_payload_size = 0;

            // Render-pass compatibility (formats the pipeline will be used with)
            PixelFormat color_formats[8] = {PixelFormat::Undefined};
            uint32_t color_format_count = 1;
            PixelFormat depth_format = PixelFormat::Undefined;
            std::string name;
        };

        //------------------------------------------------------------------
        // Render pass / framebuffer
        //------------------------------------------------------------------
        struct AttachmentDesc
        {
            PixelFormat format = PixelFormat::Undefined;
            LoadOp load_op = LoadOp::Clear;
            StoreOp store_op = StoreOp::Store;
            LoadOp stencil_load_op = LoadOp::DontCare;
            StoreOp stencil_store_op = StoreOp::DontCare;
            TextureLayout initial_layout = TextureLayout::Undefined;
            TextureLayout final_layout = TextureLayout::ColorAttachmentOptimal;
            float clear_color[4] = {0.0f, 0.0f, 0.0f, 1.0f};
            float clear_depth = 1.0f;
            uint32_t clear_stencil = 0;
            bool is_depth_stencil = false;
        };

        struct RenderPassDesc
        {
            AttachmentDesc attachments[9]; // up to 8 color + 1 depth
            uint32_t attachment_count = 0;
            std::string name;

            uint32_t colorAttachmentCount() const
            {
                uint32_t n = 0;
                for (uint32_t i = 0; i < attachment_count; ++i)
                    if (!attachments[i].is_depth_stencil) ++n;
                return n;
            }
        };

        struct FramebufferDesc
        {
            RenderPassDesc render_pass; // matched by value; backends cache the pass object
            struct Attachment
            {
                void *texture = nullptr; // RHITexture* (avoids include cycle)
                uint32_t mip_level = 0;
                uint32_t array_layer = 0;
            };
            std::vector<Attachment> attachments;
            uint32_t width = 1;
            uint32_t height = 1;
            std::string name;
        };

        // Optional synchronous result of encoding a variable-rate scene pass.
        // Physical extents are raster storage, not a count of shader invocations.
        struct ShadingRateResult
        {
            const char *path = "off";
            uint32_t physical_width = 0, physical_height = 0;
            bool active = false;
        };

        struct RenderPassBeginInfo
        {
            struct ClearValue
            {
                float color[4] = {0, 0, 0, 1};
                float depth = 1.0f;
                uint32_t stencil = 0;
            };
            ShadingRateResult *variable_rate = nullptr;
            ClearValue clears[9];
            uint32_t clear_count = 0;
        };

        //------------------------------------------------------------------
        // Descriptor writes
        //------------------------------------------------------------------
        struct DescriptorBufferInfo
        {
            void *buffer = nullptr; // RHIBuffer*
            uint64_t offset = 0;
            uint64_t range = 0; // 0 == whole buffer
        };

        struct DescriptorImageInfo
        {
            void *texture = nullptr; // RHITexture*
            void *sampler = nullptr; // RHISampler* (optional for SampledImage)
            TextureLayout layout = TextureLayout::ShaderReadOnlyOptimal;
            uint32_t mip_level = 0;
            uint32_t base_array_layer = 0;
            uint32_t layer_count = 1;
        };

        struct DescriptorAccelerationStructureInfo
        {
            void *acceleration_structure = nullptr; // RHIAccelerationStructure*
        };

        struct WriteDescriptorSet
        {
            uint32_t binding = 0;
            uint32_t array_element = 0;
            uint32_t count = 1;
            ResourceType type = ResourceType::UniformBuffer;
            const DescriptorBufferInfo *buffer_info = nullptr;
            const DescriptorImageInfo *image_info = nullptr;
            const DescriptorAccelerationStructureInfo *acceleration_structure_info = nullptr;
        };

        //------------------------------------------------------------------
        // Device creation
        //------------------------------------------------------------------
        struct DeviceDesc
        {
            BackendType backend = BackendType::OpenGL;
            void *native_window = nullptr; // SDL_Window*
            uint32_t width = 1280;
            uint32_t height = 720;
            bool enable_validation = false;
            bool headless = false; // no swapchain presentation (offscreen rendering / tests)
            bool vsync = true;
            bool srgb_backbuffer = false;
            std::string app_name = "Genesis";
        };

        // Snapshot from this instance and selected adapter. No driver queries during frame rendering.
        struct VulkanRuntimeInfo
        {
            std::string loader_api, requested_api, effective_api;
            std::string driver_name, driver_info, driver_path;
            uint32_t driver_version_raw = 0;
            bool moltenvk = false;
        };

        struct DeviceInfo
        {
            BackendType backend = BackendType::OpenGL;
            std::string device_name = "unknown";
            std::string api_version = "0.0";
            uint32_t max_texture_size = 4096;
            uint32_t max_uniform_buffer_bindings = 36;
            uint32_t max_texture_image_units = 16;
            uint64_t max_uniform_buffer_range = 16384;
            uint64_t min_uniform_buffer_offset_alignment = 256;
            uint64_t non_coherent_atom_size = 1; // host writes sharing an atom cannot race a GPU access
            uint32_t max_push_constant_size = 128;
            // Conservative defaults for the GL 4.3 compute path.
            uint64_t max_storage_buffer_range = 128ull << 20;
            uint32_t max_compute_threads_x = 256;
            uint32_t max_compute_storage_buffers = 8;
            bool supports_compute = false;
            bool supports_async_compute = false; // a distinct queue and GPU-side synchronization are available
            bool dedicated_compute_family = false; // Vulkan compute-only family, not proof of physical overlap
            bool supports_geometry_shader = false;
            bool supports_tessellation = false;
            bool supports_multisample = true;
            bool supports_astc_ldr = false;
            bool supports_etc2 = false;
            bool supportsTexture2D(PixelFormat format, uint32_t w, uint32_t h) const
            {
                if (!w || !h || w > max_texture_size || h > max_texture_size) return false;
                if (!pixelFormatIsCompressed(format)) return true;
                const auto side = pixelBlock(format).side;
                if (backend == BackendType::WebGPU && (w % side || h % side)) return false;
                return format >= PixelFormat::ASTC_4x4_UNORM ? supports_astc_ldr : supports_etc2;
            }
            bool supportsCompressedTexture(const TextureDesc &d) const
            {
                constexpr auto invalid = uint32_t(TextureUsageFlagBits::RenderTarget) |
                                         uint32_t(TextureUsageFlagBits::DepthStencil) |
                                         uint32_t(TextureUsageFlagBits::Storage);
                return d.type == TextureType::Tex2D && d.depth == 1 && d.array_layers == 1 &&
                       d.sample_count == 1 && !d.generate_mipmaps && !(d.usage & invalid) &&
                       d.mip_levels > 0 && d.mip_levels <= 32 && ((d.width | d.height) >> (d.mip_levels - 1)) &&
                       supportsTexture2D(d.format, d.width, d.height);
            }
            bool supports_srgb_framebuffer = true;
            bool supports_mesh_shader = false;
            bool supports_task_shader = false;
            bool supports_vrs = false;
            bool supports_virtual_textures = false;
            bool supports_indirect_draw = false;
            bool supports_multi_draw_indirect = false;
            DeviceProbes probes;

            // Conventions the renderer must honour (never infer them from the
            // backend type):
            //  * clip_depth_zero_to_one: NDC depth range [0,1] (Vulkan/Metal)
            //    instead of [-1,1] (OpenGL).
            //  * present_row0_top: row 0 of the swapchain image is displayed at
            //    the top of the window (Vulkan/Metal) or at the bottom (the GL
            //    default framebuffer).  Offscreen targets always rasterise NDC
            //    y=-1 into row 0 on every backend.
            //  * depth_format: depth-stencil format guaranteed to be renderable
            //    (D24S8 where available, D32S8 on Apple GPUs).
            //  * frames_in_flight: how many frames the CPU may record ahead of
            //    the GPU; per-frame transient data must be ring-buffered by it.
            bool clip_depth_zero_to_one = false;
            bool present_row0_top = false;
            PixelFormat depth_format = PixelFormat::D24_UNORM_S8_UINT;
            uint32_t frames_in_flight = 1;
            VulkanRuntimeInfo vulkan;
        };

        //------------------------------------------------------------------
        // Viewport / scissor
        //------------------------------------------------------------------
        struct Viewport
        {
            float x = 0.0f;
            float y = 0.0f;
            float width = 1.0f;
            float height = 1.0f;
            float min_depth = 0.0f;
            float max_depth = 1.0f;
        };

        struct Rect2D
        {
            int32_t x = 0;
            int32_t y = 0;
            uint32_t width = 1;
            uint32_t height = 1;
        };

        //------------------------------------------------------------------
        // Image barriers / copies
        //------------------------------------------------------------------
        struct TextureBarrier
        {
            void *texture = nullptr;
            TextureLayout old_layout = TextureLayout::Undefined;
            TextureLayout new_layout = TextureLayout::ShaderReadOnlyOptimal;
            uint32_t base_mip = 0;
            uint32_t mip_count = ~0u;
            uint32_t base_layer = 0;
            uint32_t layer_count = ~0u;
        };

        struct BufferImageCopy
        {
            uint64_t buffer_offset = 0;
            uint32_t buffer_row_length = 0;   // 0 == tightly packed
            uint32_t buffer_image_height = 0; // 0 == tightly packed
            uint32_t mip_level = 0;
            uint32_t base_layer = 0;
            uint32_t layer_count = 1;
            uint32_t offset_x = 0;
            uint32_t offset_y = 0;
            uint32_t offset_z = 0;
            uint32_t width = 1;
            uint32_t height = 1;
            uint32_t depth = 1;
        };

        //------------------------------------------------------------------
        // Indirect draw argument structs
        //
        // Binary layout matches VkDrawIndirectCommand / VkDrawIndexedIndirectCommand,
        // MTLDrawPrimitivesIndirectArguments / MTLDrawIndexedPrimitivesIndirectArguments,
        // WebGPU drawIndirect / drawIndexedIndirect, and OpenGL DrawArrays/ElementsIndirect.
        //------------------------------------------------------------------
        struct DrawIndirectCommand
        {
            uint32_t vertex_count = 0;
            uint32_t instance_count = 0;
            uint32_t first_vertex = 0;
            uint32_t first_instance = 0;
        };
        static_assert(sizeof(DrawIndirectCommand) == 16, "DrawIndirectCommand must be 16 bytes");

        struct DrawIndexedIndirectCommand
        {
            uint32_t index_count = 0;
            uint32_t instance_count = 0;
            uint32_t first_index = 0;
            int32_t vertex_offset = 0;
            uint32_t first_instance = 0;
        };
        static_assert(sizeof(DrawIndexedIndirectCommand) == 20, "DrawIndexedIndirectCommand must be 20 bytes");

        // Binary layout matches VkDrawMeshTasksIndirectCommandEXT and Metal
        // MTLDispatchThreadgroupsIndirectArguments.
        struct DrawMeshTasksIndirectCommand
        {
            uint32_t group_count_x = 0;
            uint32_t group_count_y = 1;
            uint32_t group_count_z = 1;
        };
        static_assert(sizeof(DrawMeshTasksIndirectCommand) == 12, "DrawMeshTasksIndirectCommand must be 12 bytes");

    } // namespace RHI
} // namespace Genesis

#endif /* __GENESIS_RHI_DESC_HPP__ */
