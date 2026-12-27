/*
 * Genesis Render - WebGPU backend: enum / format conversion helpers.
 */
#ifndef __GENESIS_WEBGPU_CONVERT_HPP__
#define __GENESIS_WEBGPU_CONVERT_HPP__

#include "rhi/rhi.hpp"
#include "rhi/webgpu/webgpu_platform.h" // vendor-correct webgpu.h (+ wgpu.h on native)

namespace Genesis
{
    namespace RHI
    {
        inline WGPUTextureFormat wgTextureFormat(PixelFormat f)
        {
            switch (f)
            {
            case PixelFormat::R8_UNORM: return WGPUTextureFormat_R8Unorm;
            case PixelFormat::RG8_UNORM: return WGPUTextureFormat_RG8Unorm;
            // WebGPU has no 3-channel 8-bit texture format; expand to RGBA8.
            case PixelFormat::RGB8_UNORM: return WGPUTextureFormat_RGBA8Unorm;
            case PixelFormat::RGBA8_UNORM: return WGPUTextureFormat_RGBA8Unorm;
            case PixelFormat::ETC2_RGB8_UNORM: return WGPUTextureFormat_ETC2RGB8Unorm;
            case PixelFormat::ETC2_RGB8_SRGB: return WGPUTextureFormat_ETC2RGB8UnormSrgb;
            case PixelFormat::ETC2_RGBA8_UNORM: return WGPUTextureFormat_ETC2RGBA8Unorm;
            case PixelFormat::ETC2_RGBA8_SRGB: return WGPUTextureFormat_ETC2RGBA8UnormSrgb;
            case PixelFormat::ASTC_4x4_UNORM: return WGPUTextureFormat_ASTC4x4Unorm;
            case PixelFormat::ASTC_4x4_SRGB: return WGPUTextureFormat_ASTC4x4UnormSrgb;
            case PixelFormat::ASTC_6x6_UNORM: return WGPUTextureFormat_ASTC6x6Unorm;
            case PixelFormat::ASTC_6x6_SRGB: return WGPUTextureFormat_ASTC6x6UnormSrgb;
            case PixelFormat::ASTC_8x8_UNORM: return WGPUTextureFormat_ASTC8x8Unorm;
            case PixelFormat::ASTC_8x8_SRGB: return WGPUTextureFormat_ASTC8x8UnormSrgb;
            case PixelFormat::RGBA8_SRGB: return WGPUTextureFormat_RGBA8UnormSrgb;
            case PixelFormat::BGRA8_UNORM: return WGPUTextureFormat_BGRA8Unorm;
            case PixelFormat::R16_SFLOAT: return WGPUTextureFormat_R16Float;
            case PixelFormat::RG16_SFLOAT: return WGPUTextureFormat_RG16Float;
            case PixelFormat::RGBA16_SFLOAT: return WGPUTextureFormat_RGBA16Float;
            case PixelFormat::R32_SFLOAT: return WGPUTextureFormat_R32Float;
            case PixelFormat::RG32_SFLOAT: return WGPUTextureFormat_RG32Float;
            // No 3-component 32-bit float texture format in WebGPU.
            case PixelFormat::RGB32_SFLOAT: return WGPUTextureFormat_RGBA32Float;
            case PixelFormat::RGBA32_SFLOAT: return WGPUTextureFormat_RGBA32Float;
            case PixelFormat::RGBA32_UINT: return WGPUTextureFormat_RGBA32Uint;
            case PixelFormat::R32_UINT: return WGPUTextureFormat_R32Uint;
            case PixelFormat::D16_UNORM: return WGPUTextureFormat_Depth16Unorm;
            case PixelFormat::D24_UNORM_S8_UINT: return WGPUTextureFormat_Depth24PlusStencil8;
            case PixelFormat::D32_SFLOAT: return WGPUTextureFormat_Depth32Float;
            case PixelFormat::D32_SFLOAT_S8_UINT: return WGPUTextureFormat_Depth32FloatStencil8;
            default: return WGPUTextureFormat_Undefined;
            }
        }

        // Reverse mapping for the surface configuration format (the swapchain
        // is always an 8-bit UNORM color target in this engine).
        inline PixelFormat wgColorFormatToPixel(WGPUTextureFormat f)
        {
            switch (f)
            {
            case WGPUTextureFormat_RGBA8Unorm:
            case WGPUTextureFormat_RGBA8UnormSrgb:
                return PixelFormat::RGBA8_UNORM;
            case WGPUTextureFormat_BGRA8Unorm:
            case WGPUTextureFormat_BGRA8UnormSrgb:
            default:
                return PixelFormat::BGRA8_UNORM;
            }
        }

        // Some depth formats are optional WebGPU features; the device picks a
        // guaranteed renderable substitute when the exact one is unavailable.
        inline PixelFormat wgResolveDepthFormat(PixelFormat wanted, bool has_d32s8)
        {
            if (wanted == PixelFormat::D32_SFLOAT_S8_UINT && !has_d32s8)
                return PixelFormat::D24_UNORM_S8_UINT;
            return wanted;
        }

        inline bool wgFormatHasStencil(PixelFormat f)
        {
            return f == PixelFormat::D24_UNORM_S8_UINT || f == PixelFormat::D32_SFLOAT_S8_UINT;
        }

        inline WGPUVertexFormat wgVertexFormat(VertexFormat f)
        {
            switch (f)
            {
            case VertexFormat::Float1: return WGPUVertexFormat_Float32;
            case VertexFormat::Float2: return WGPUVertexFormat_Float32x2;
            case VertexFormat::Float3: return WGPUVertexFormat_Float32x3;
            case VertexFormat::Float4: return WGPUVertexFormat_Float32x4;
            case VertexFormat::UByte4: return WGPUVertexFormat_Uint8x4;
            case VertexFormat::UByte4Norm: return WGPUVertexFormat_Unorm8x4;
            case VertexFormat::Short2: return WGPUVertexFormat_Sint16x2;
            case VertexFormat::Short4: return WGPUVertexFormat_Sint16x4;
            case VertexFormat::Short2Norm: return WGPUVertexFormat_Snorm16x2;
            case VertexFormat::Short4Norm: return WGPUVertexFormat_Snorm16x4;
            case VertexFormat::UInt1: return WGPUVertexFormat_Uint32;
            case VertexFormat::UInt2: return WGPUVertexFormat_Uint32x2;
            case VertexFormat::UInt4: return WGPUVertexFormat_Uint32x4;
            default: return WGPUVertexFormat_Float32x3;
            }
        }

        inline WGPUPrimitiveTopology wgTopology(PrimitiveTopology t)
        {
            switch (t)
            {
            case PrimitiveTopology::TriangleList: return WGPUPrimitiveTopology_TriangleList;
            case PrimitiveTopology::TriangleStrip: return WGPUPrimitiveTopology_TriangleStrip;
            case PrimitiveTopology::LineList: return WGPUPrimitiveTopology_LineList;
            case PrimitiveTopology::LineStrip: return WGPUPrimitiveTopology_LineStrip;
            case PrimitiveTopology::PointList: return WGPUPrimitiveTopology_PointList;
            }
            return WGPUPrimitiveTopology_TriangleList;
        }

        inline WGPUCullMode wgCullMode(CullMode c)
        {
            switch (c)
            {
            case CullMode::None: return WGPUCullMode_None;
            case CullMode::Front: return WGPUCullMode_Front;
            case CullMode::Back: return WGPUCullMode_Back;
            case CullMode::FrontAndBack: return WGPUCullMode_None; // no direct equivalent
            }
            return WGPUCullMode_Back;
        }

        // The backend injects a gl_Position.y negation into vertex shaders to
        // emulate Vulkan's downward clip Y on top of WebGPU's upward NDC.
        // That reflection reverses triangle winding, so use the same front
        // face mapping as the Vulkan backend (engine CCW -> native CW).
        inline WGPUFrontFace wgFrontFace(FrontFace f)
        {
            return f == FrontFace::CounterClockwise ? WGPUFrontFace_CW : WGPUFrontFace_CCW;
        }

        inline WGPUCompareFunction wgCompare(CompareOp op)
        {
            switch (op)
            {
            case CompareOp::Never: return WGPUCompareFunction_Never;
            case CompareOp::Less: return WGPUCompareFunction_Less;
            case CompareOp::Equal: return WGPUCompareFunction_Equal;
            case CompareOp::LessOrEqual: return WGPUCompareFunction_LessEqual;
            case CompareOp::Greater: return WGPUCompareFunction_Greater;
            case CompareOp::NotEqual: return WGPUCompareFunction_NotEqual;
            case CompareOp::GreaterOrEqual: return WGPUCompareFunction_GreaterEqual;
            case CompareOp::Always: return WGPUCompareFunction_Always;
            }
            return WGPUCompareFunction_LessEqual;
        }

        inline WGPUBlendFactor wgBlendFactor(BlendFactor f)
        {
            switch (f)
            {
            case BlendFactor::Zero: return WGPUBlendFactor_Zero;
            case BlendFactor::One: return WGPUBlendFactor_One;
            case BlendFactor::SrcColor: return WGPUBlendFactor_Src;
            case BlendFactor::OneMinusSrcColor: return WGPUBlendFactor_OneMinusSrc;
            case BlendFactor::DstColor: return WGPUBlendFactor_Dst;
            case BlendFactor::OneMinusDstColor: return WGPUBlendFactor_OneMinusDst;
            case BlendFactor::SrcAlpha: return WGPUBlendFactor_SrcAlpha;
            case BlendFactor::OneMinusSrcAlpha: return WGPUBlendFactor_OneMinusSrcAlpha;
            case BlendFactor::DstAlpha: return WGPUBlendFactor_DstAlpha;
            case BlendFactor::OneMinusDstAlpha: return WGPUBlendFactor_OneMinusDstAlpha;
            case BlendFactor::ConstantColor: return WGPUBlendFactor_Constant;
            case BlendFactor::OneMinusConstantColor: return WGPUBlendFactor_OneMinusConstant;
            }
            return WGPUBlendFactor_One;
        }

        inline WGPUBlendOperation wgBlendOp(BlendOp op)
        {
            switch (op)
            {
            case BlendOp::Add: return WGPUBlendOperation_Add;
            case BlendOp::Subtract: return WGPUBlendOperation_Subtract;
            case BlendOp::ReverseSubtract: return WGPUBlendOperation_ReverseSubtract;
            case BlendOp::Min: return WGPUBlendOperation_Min;
            case BlendOp::Max: return WGPUBlendOperation_Max;
            }
            return WGPUBlendOperation_Add;
        }

        inline WGPUColorWriteMask wgColorWriteMask(uint32_t mask)
        {
            WGPUColorWriteMask out = WGPUColorWriteMask_None;
            if (mask & (uint32_t)ColorComponentFlagBits::R) out |= WGPUColorWriteMask_Red;
            if (mask & (uint32_t)ColorComponentFlagBits::G) out |= WGPUColorWriteMask_Green;
            if (mask & (uint32_t)ColorComponentFlagBits::B) out |= WGPUColorWriteMask_Blue;
            if (mask & (uint32_t)ColorComponentFlagBits::A) out |= WGPUColorWriteMask_Alpha;
            return out;
        }

        inline WGPUFilterMode wgFilter(FilterMode m)
        {
            return m == FilterMode::Linear ? WGPUFilterMode_Linear : WGPUFilterMode_Nearest;
        }

        inline WGPUMipmapFilterMode wgMipFilter(MipmapMode m)
        {
            return m == MipmapMode::Linear ? WGPUMipmapFilterMode_Linear : WGPUMipmapFilterMode_Nearest;
        }

        inline WGPUAddressMode wgAddress(AddressMode m, bool border_supported)
        {
            switch (m)
            {
            case AddressMode::Repeat: return WGPUAddressMode_Repeat;
            case AddressMode::MirroredRepeat: return WGPUAddressMode_MirrorRepeat;
            case AddressMode::ClampToEdge: return WGPUAddressMode_ClampToEdge;
            case AddressMode::ClampToBorder:
                // ClampToBorder is a wgpu-native extension; fall back to edge.
                return border_supported ? (WGPUAddressMode)0x00000004 /* ClampToBorder native */
                                        : WGPUAddressMode_ClampToEdge;
            }
            return WGPUAddressMode_Repeat;
        }

        inline WGPULoadOp wgLoadOp(LoadOp op)
        {
            switch (op)
            {
            case LoadOp::Load: return WGPULoadOp_Load;
            case LoadOp::Clear: return WGPULoadOp_Clear;
            case LoadOp::DontCare: return WGPULoadOp_Clear; // safe explicit clear
            }
            return WGPULoadOp_Clear;
        }

        inline WGPUStoreOp wgStoreOp(StoreOp op)
        {
            return op == StoreOp::Store ? WGPUStoreOp_Store : WGPUStoreOp_Discard;
        }

        inline WGPUShaderStage wgStageFlags(ShaderStageFlags flags)
        {
            WGPUShaderStage out = WGPUShaderStage_None;
            if (flags & (uint32_t)ShaderStageFlagBits::Vertex) out |= WGPUShaderStage_Vertex;
            if (flags & (uint32_t)ShaderStageFlagBits::Fragment) out |= WGPUShaderStage_Fragment;
            if (flags & (uint32_t)ShaderStageFlagBits::Compute) out |= WGPUShaderStage_Compute;
            // Geometry/tessellation have no WebGPU stage; fold into vertex.
            if (flags & ((uint32_t)ShaderStageFlagBits::Geometry)) out |= WGPUShaderStage_Vertex;
            return out;
        }

        inline WGPUIndexFormat wgIndexFormat(IndexType t)
        {
            return t == IndexType::UInt32 ? WGPUIndexFormat_Uint32 : WGPUIndexFormat_Uint16;
        }

    } // namespace RHI
} // namespace Genesis

#endif // __GENESIS_WEBGPU_CONVERT_HPP__
