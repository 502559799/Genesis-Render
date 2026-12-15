#pragma once

#include <vector>

namespace Genesis::RHI
{
    class RHIDevice;
    struct DeviceInfo;
    struct RayTracingCapabilities;
    enum class Support { Full, Degraded, Unavailable };
    const char *supportName(Support level);

    // Probe the prerequisite independently of whether the renderer implements
    // it or the logical device enabled it. All strings refer to static literals.
    enum class ProbeState { Unknown, Exposed, ApiLimited, DriverLimited, HardwareUnsupported };
    struct Probe
    {
        ProbeState state = ProbeState::Unknown;
        const char *evidence = "";
    };
    struct DeviceProbes
    {
        Probe compute, acceleration, inline_query, trace_rays, indirect_rays;
        Probe mesh, task, rate_map, sparse_2d;
        bool rt_init_failed = false;
    };

    enum class Implementation { None, Native, Portable, Emulated, Fallback, External };
    enum class Cause { None, EngineMissing, ApiLimited, DriverLimited, HardwareUnsupported,
                       Unknown, NotEnabled, RuntimeFailure, SceneInput };
    const char *probeName(ProbeState);
    const char *implementationName(Implementation);
    const char *causeName(Cause);

    // A device route is a preflight decision. Actual execution can still fail
    // (resource allocation, shader compilation, missing scene input, etc.).
    struct Feature
    {
        const char *id = "";
        const char *label = "";
        Support support = Support::Unavailable;
        const char *path = "none";
        const char *reason = "";
        Implementation implementation = Implementation::None;
        Cause cause = Cause::Unknown;
        Probe prerequisite{};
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
    Feature sphereTrace(bool gpu, Probe compute = {});
    std::vector<Feature> capabilityMatrix(const DeviceInfo &, const RayTracingCapabilities *primary,
                                          const RayTracingCapabilities *portable);
    std::vector<Feature> capabilityMatrix(RHIDevice &device);
}
