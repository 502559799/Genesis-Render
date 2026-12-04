// Private Objective-C++ interface shared by the Metal device and query adapter.
#pragma once
#import <Metal/Metal.h>
#include "rhi/rhi_raytracing.hpp"

namespace Genesis::RHI {
IRHIRayTracing *createMetalRayQueries(id<MTLDevice> device, id<MTLCommandQueue> queue);
void bindMetalScene(id<MTLComputeCommandEncoder> encoder, RHIAccelerationStructure *scene, NSUInteger index);
}
