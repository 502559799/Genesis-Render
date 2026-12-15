#pragma once

#include <vector>

namespace Genesis::RHI
{
    class RHIDevice;
    struct DeviceInfo;
    struct RayTracingCapabilities;
    enum class Support { Full, Degraded, Unavailable };
    const char *supportName(Support level);

    // A device route is a preflight decision. Actual execution can still fail
    // (resource allocation, shader compilation, missing scene input, etc.).
    struct Feature
    {
        const char *id = "";
        const char *label = "";
        Support support = Support::Unavailable;
        const char *path = "none";
        const char *reason = "";
    };

    enum class HybridPath { NativeInline, ComputeBVH, FragmentBVH, Unavailable };
    struct HybridDecision
    {
        HybridPath path;
        Feature feature;
    };

    HybridDecision selectHybrid(const DeviceInfo &, const RayTracingCapabilities *primary,
                                const RayTracingCapabilities *portable);
    HybridDecision selectHybrid(RHIDevice &device);
    Feature sphereTrace(bool gpu);
    std::vector<Feature> capabilityMatrix(RHIDevice &device);
}
