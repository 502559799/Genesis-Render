#pragma once
#import <Metal/Metal.h>

namespace Genesis::RHI
{
    // One physical surface per framebuffer. Metal retains referenced resources
    // until command completion, including during resolution changes.
    struct MetalRateMap
    {
        id<MTLRasterizationRateMap> map = nil;
        id<MTLTexture> color = nil, depth = nil;
        id<MTLBuffer> parameters = nil;
        bool attempted = false;

        bool prepare(id<MTLDevice> device, id<MTLTexture> dst, id<MTLTexture> z)
        {
            if (attempted) return color && depth && parameters;
            attempted = true;
            // A central plateau keeps fine details near the reticle at 1:1.
            const float rates[] = {0.35f, 0.55f, 1.f, 1.f, 1.f, 0.55f, 0.35f};
            auto layer = [[MTLRasterizationRateLayerDescriptor alloc]
                initWithSampleCount:MTLSizeMake(7, 7, 1) horizontal:rates vertical:rates];
            auto desc = [MTLRasterizationRateMapDescriptor rasterizationRateMapDescriptorWithScreenSize:
                         MTLSizeMake(dst.width, dst.height, 1) layer:layer];
            map = [device newRasterizationRateMapWithDescriptor:desc];
            if (!map) return false;
            MTLSize size = [map physicalSizeForLayer:0];
            if (!size.width || !size.height || size.width * size.height >= dst.width * dst.height) return false;
            parameters = [device newBufferWithLength:map.parameterBufferSizeAndAlign.size options:MTLResourceStorageModeShared];
            if (!parameters) return false;
            [map copyParameterDataToBuffer:parameters offset:0];
            auto surface = [&](MTLPixelFormat format) {
                auto td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format width:size.width
                                                                            height:size.height mipmapped:NO];
                td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
                td.storageMode = MTLStorageModePrivate;
                return [device newTextureWithDescriptor:td];
            };
            color = surface(dst.pixelFormat);
            depth = surface(z.pixelFormat);
            return color && depth;
        }
    };

    struct MetalRateResolve
    {
        id<MTLRenderPipelineState> pipeline = nil;
        id<MTLDepthStencilState> depth_state = nil;
        bool attempted = false;

        bool prepare(id<MTLDevice> device, MTLPixelFormat depth)
        {
            if (attempted) return pipeline && depth_state;
            attempted = true;
            static const char *source = R"MSL(
#include <metal_stdlib>
using namespace metal;
vertex float4 vrsVertex(uint i [[vertex_id]]) {
    return float4(i == 1 ? 3.f : -1.f, i == 2 ? 3.f : -1.f, 0.f, 1.f);
}
struct Output {
    half4 color [[color(0)]];
    float z [[depth(any)]];
};
fragment Output vrsResolve(float4 pos [[position]], texture2d<half> image [[texture(0)]],
                           depth2d<float> depth [[texture(1)]],
                           constant rasterization_rate_map_data &data [[buffer(0)]]) {
    rasterization_rate_map_decoder map(data);
    float2 p = map.map_screen_to_physical_coordinates(pos.xy, 0);
    constexpr sampler linearSampler(coord::pixel, address::clamp_to_edge, filter::linear);
    constexpr sampler pointSampler(coord::pixel, address::clamp_to_edge, filter::nearest);
    return {image.sample(linearSampler, p), depth.sample(pointSampler, p)};
}
)MSL";
            NSError *error = nil;
            auto lib = [device newLibraryWithSource:[NSString stringWithUTF8String:source] options:nil error:&error];
            if (lib)
            {
                auto pd = [MTLRenderPipelineDescriptor new];
                pd.label = @"VRS / reconstruct HDR and depth";
                pd.vertexFunction = [lib newFunctionWithName:@"vrsVertex"];
                pd.fragmentFunction = [lib newFunctionWithName:@"vrsResolve"];
                pd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA16Float;
                pd.depthAttachmentPixelFormat = pd.stencilAttachmentPixelFormat = depth;
                pipeline = [device newRenderPipelineStateWithDescriptor:pd error:&error];
            }
            if (!pipeline)
            {
                GEN_LOG_WARN("[Metal] VRS resolve unavailable: %s", error.localizedDescription.UTF8String);
                return false;
            }
            auto ds = [MTLDepthStencilDescriptor new];
            ds.depthCompareFunction = MTLCompareFunctionAlways;
            ds.depthWriteEnabled = YES;
            depth_state = [device newDepthStencilStateWithDescriptor:ds];
            return depth_state != nil;
        }

        void encode(id<MTLCommandBuffer> cb, const MetalRateMap &rate, MTLRenderPassDescriptor *dst)
        {
            auto enc = [cb renderCommandEncoderWithDescriptor:dst];
            enc.label = @"VRS / reconstruct HDR and depth";
            [enc setRenderPipelineState:pipeline];
            [enc setDepthStencilState:depth_state];
            [enc setFragmentTexture:rate.color atIndex:0];
            [enc setFragmentTexture:rate.depth atIndex:1];
            [enc setFragmentBuffer:rate.parameters offset:0 atIndex:0];
            [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            [enc endEncoding];
        }
    };
}
