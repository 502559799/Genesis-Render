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
        bool missing_extension = false;
    };
    // Logical enablement is distinct from physical probes and from a
    // provider that has finished loading entry points and validating limits.
    struct VulkanRayFeatures
    {
        bool query = false, pipeline = false, indirect = false;
        bool acceleration() const { return query || pipeline; }
    };

    struct DeviceProbes
    {
        Probe compute, async_compute, acceleration, inline_query, trace_rays, indirect_rays;
        Probe mesh, task, rate_map, sparse_2d;
        Probe indirect_draw, multi_draw_indirect;
        bool rt_init_failed = false;
        Probe rt_dependencies;
        VulkanRayFeatures vulkan_enabled;
        bool vulkan_query_only = false; // Diagnostic restriction, never changes physical probes.
        bool query_init_failed = false, pipeline_init_failed = false, indirect_init_failed = false;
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

    bool translationLimited(const DeviceInfo &, const Feature &);

    enum class HybridPath { NativeInline, ComputeBVH, FragmentBVH, Unavailable };
    struct HybridDecision
    {
        HybridPath path;
        Feature feature;
    };

    HybridDecision selectHybrid(const DeviceInfo &, const RayTracingCapabilities *primary,
                                const RayTracingCapabilities *portable);
    HybridDecision selectHybrid(RHIDevice &device);
    Feature computeQueues(const DeviceInfo &info);
    Feature gpuDriven(const DeviceInfo &info);
    Feature meshletPipeline(const DeviceInfo &info);
    Feature sphereTrace(bool gpu, Probe compute = {});
    std::vector<Feature> capabilityMatrix(const DeviceInfo &, const RayTracingCapabilities *primary,
                                          const RayTracingCapabilities *portable);
    std::vector<Feature> capabilityMatrix(RHIDevice &device);
}
