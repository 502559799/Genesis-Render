/*
 * Genesis Render - RHI enum helpers
 */
#include "rhi_enums.hpp"

namespace Genesis
{
    namespace RHI
    {
        const char *backendTypeName(BackendType type)
        {
            switch (type)
            {
            case BackendType::OpenGL: return "OpenGL";
            case BackendType::Vulkan: return "Vulkan";
            case BackendType::Metal: return "Metal";
            case BackendType::WebGPU: return "WebGPU";
            }
            return "Unknown";
        }

        const char *pixelFormatName(PixelFormat format)
        {
            static const char *names[] = {"Undefined", "R8_UNORM", "RG8_UNORM", "RGB8_UNORM", "RGBA8_UNORM", "RGBA8_SRGB",
                                          "BGRA8_UNORM", "R16_SFLOAT", "RG16_SFLOAT", "RGBA16_SFLOAT", "R32_SFLOAT",
                                          "RG32_SFLOAT", "RGB32_SFLOAT", "RGBA32_SFLOAT", "RGBA32_UINT", "R32_UINT",
                                          "D16_UNORM", "D24_UNORM_S8_UINT", "D32_SFLOAT", "D32_SFLOAT_S8_UINT",
                                          "ETC2_RGB8_UNORM", "ETC2_RGB8_SRGB",
                                          "ETC2_RGBA8_UNORM", "ETC2_RGBA8_SRGB",
                                          "ASTC_4x4_UNORM", "ASTC_4x4_SRGB",
                                          "ASTC_6x6_UNORM", "ASTC_6x6_SRGB",
                                          "ASTC_8x8_UNORM", "ASTC_8x8_SRGB"};
            static_assert(sizeof(names) / sizeof(names[0]) == (unsigned)PixelFormat::Count, "pixel format names");
            return (uint32_t)format < (uint32_t)PixelFormat::Count ? names[(uint32_t)format] : "Unknown";
        }

        uint32_t pixelFormatBytesPerPixel(PixelFormat format)
        {
            switch (format)
            {
            case PixelFormat::R8_UNORM: return 1;
            case PixelFormat::R16_SFLOAT:
            case PixelFormat::RG8_UNORM:
            case PixelFormat::D16_UNORM: return 2;
            case PixelFormat::RGB8_UNORM: return 3;
            case PixelFormat::RGBA8_UNORM:
            case PixelFormat::RGBA8_SRGB:
            case PixelFormat::BGRA8_UNORM:
            case PixelFormat::RG16_SFLOAT:
            case PixelFormat::R32_SFLOAT:
            case PixelFormat::R32_UINT:
            case PixelFormat::D24_UNORM_S8_UINT:
            case PixelFormat::D32_SFLOAT: return 4;
            case PixelFormat::RGBA16_SFLOAT:
            case PixelFormat::RG32_SFLOAT:
            case PixelFormat::D32_SFLOAT_S8_UINT: return 8;
            case PixelFormat::RGB32_SFLOAT: return 12;
            case PixelFormat::RGBA32_UINT:
            case PixelFormat::RGBA32_SFLOAT: return 16;
            default: break;
            }
            return 0;
        }

        bool pixelFormatIsCompressed(PixelFormat format)
        {
            return format >= PixelFormat::ETC2_RGB8_UNORM && format < PixelFormat::Count;
        }

        PixelBlock pixelBlock(PixelFormat f)
        {
            if (!pixelFormatIsCompressed(f)) return {1, pixelFormatBytesPerPixel(f)};
            if (f <= PixelFormat::ETC2_RGB8_SRGB) return {4, 8};
            if (f <= PixelFormat::ASTC_4x4_SRGB) return {4, 16};
            return f <= PixelFormat::ASTC_6x6_SRGB ? PixelBlock{6, 16} : PixelBlock{8, 16};
        }

        uint64_t textureLevelBytes(PixelFormat f, uint32_t w, uint32_t h)
        {
            const auto b = pixelBlock(f);
            return ((uint64_t(w) + b.side - 1) / b.side) * ((uint64_t(h) + b.side - 1) / b.side) * b.bytes;
        }

        uint64_t textureMipBytes(PixelFormat format, uint32_t width, uint32_t height, uint32_t levels)
        {
            uint64_t bytes = 0;
            for (uint32_t mip = 0; mip < levels; ++mip)
            {
                bytes += textureLevelBytes(format, width, height);
                if (width > 1) width >>= 1;
                if (height > 1) height >>= 1;
            }
            return bytes;
        }

        uint32_t pixelFormatComponentCount(PixelFormat format)
        {
            switch (format)
            {
            case PixelFormat::R8_UNORM:
            case PixelFormat::R16_SFLOAT:
            case PixelFormat::R32_SFLOAT:
            case PixelFormat::R32_UINT:
            case PixelFormat::D16_UNORM:
            case PixelFormat::D24_UNORM_S8_UINT:
            case PixelFormat::D32_SFLOAT:
            case PixelFormat::D32_SFLOAT_S8_UINT: return 1;
            case PixelFormat::RG8_UNORM:
            case PixelFormat::RG16_SFLOAT:
            case PixelFormat::RG32_SFLOAT: return 2;
            case PixelFormat::RGB8_UNORM:
            case PixelFormat::ETC2_RGB8_UNORM:
            case PixelFormat::ETC2_RGB8_SRGB:
            case PixelFormat::RGB32_SFLOAT: return 3;
            default: return 4;
            }
        }

        bool pixelFormatIsDepth(PixelFormat format)
        {
            switch (format)
            {
            case PixelFormat::D16_UNORM:
            case PixelFormat::D24_UNORM_S8_UINT:
            case PixelFormat::D32_SFLOAT:
            case PixelFormat::D32_SFLOAT_S8_UINT: return true;
            default: return false;
            }
        }

        bool pixelFormatIsFloat(PixelFormat format)
        {
            switch (format)
            {
            case PixelFormat::R16_SFLOAT:
            case PixelFormat::RG16_SFLOAT:
            case PixelFormat::RGBA16_SFLOAT:
            case PixelFormat::R32_SFLOAT:
            case PixelFormat::RG32_SFLOAT:
            case PixelFormat::RGB32_SFLOAT:
            case PixelFormat::RGBA32_SFLOAT:
            case PixelFormat::D32_SFLOAT:
            case PixelFormat::D32_SFLOAT_S8_UINT: return true;
            default: return false;
            }
        }

        bool pixelFormatIsSRGB(PixelFormat format)
        {
            return format == PixelFormat::RGBA8_SRGB ||
                   (pixelFormatIsCompressed(format) && ((uint32_t(format) - uint32_t(PixelFormat::ETC2_RGB8_UNORM)) & 1u));
        }

        uint32_t vertexFormatSize(VertexFormat format)
        {
            switch (format)
            {
            case VertexFormat::Float1: return 4;
            case VertexFormat::Float2: return 8;
            case VertexFormat::Float3: return 12;
            case VertexFormat::Float4: return 16;
            case VertexFormat::UByte4:
            case VertexFormat::UByte4Norm: return 4;
            case VertexFormat::Short2:
            case VertexFormat::Short2Norm: return 4;
            case VertexFormat::Short4:
            case VertexFormat::Short4Norm: return 8;
            case VertexFormat::UInt1: return 4;
            case VertexFormat::UInt2: return 8;
            case VertexFormat::UInt4: return 16;
            default: return 0;
            }
        }

        bool resourceTypeIsBuffer(ResourceType type)
        {
            switch (type)
            {
            case ResourceType::UniformBuffer:
            case ResourceType::UniformBufferDynamic:
            case ResourceType::StorageBuffer:
            case ResourceType::StorageBufferDynamic: return true;
            default: return false;
            }
        }

        bool resourceTypeIsImage(ResourceType type)
        {
            switch (type)
            {
            case ResourceType::SampledImage:
            case ResourceType::Sampler:
            case ResourceType::CombinedImageSampler:
            case ResourceType::StorageImage: return true;
            default: return false;
            }
        }

    } // namespace RHI
} // namespace Genesis
