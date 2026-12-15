#include "rhi/capabilities.hpp"
#include "rhi/rhi_raytracing.hpp"

namespace Genesis::RHI
{
    const char *supportName(Support level)
    {
        switch (level)
        {
        case Support::Full: return "full";
        case Support::Degraded: return "degraded";
        case Support::Unavailable: return "unavailable";
        }
        return "unknown";
    }

    namespace
    {
        const RayTracingCapabilities *caps(IRHIRayTracing *provider)
        {
            return provider ? &provider->capabilities() : nullptr;
        }

        Feature flag(const char *id, const char *label, bool available, const char *reason)
        {
            return {id, label, available ? Support::Full : Support::Unavailable,
                    available ? "supported" : "none", available ? "" : reason};
        }
    }

    HybridDecision selectHybrid(const DeviceInfo &info, const RayTracingCapabilities *primary,
                                const RayTracingCapabilities *portable)
    {
        constexpr auto id = "hybrid_trace";
        constexpr auto label = "Hybrid ray query";
        if (primary && primary->hardware_ray_tracing && primary->inline_ray_query &&
            primary->acceleration_structures && info.supports_compute)
            return {HybridPath::NativeInline, {id, label, Support::Full, "inline_query", ""}};

        if (!portable || !portable->acceleration_structures || !portable->software_fallback)
            return {HybridPath::Unavailable, {id, label, Support::Unavailable, "none",
                    "No usable native inline query or portable BVH provider."}};
        if (info.supports_compute && portable->portable_compute_dispatch)
            return {HybridPath::ComputeBVH, {id, label, Support::Degraded, "compute_bvh",
                    "Native inline query unavailable. Compute shader traverses the portable BVH."}};
        if (!info.supports_compute && info.backend == BackendType::OpenGL)
            return {HybridPath::FragmentBVH, {id, label, Support::Degraded, "fragment_bvh",
                    "No compute shaders. OpenGL uses texture buffers and fragment passes."}};
        return {HybridPath::Unavailable, {id, label, Support::Unavailable, "none",
                "Portable dispatch unavailable. Fragment BVH requires the OpenGL compatibility path."}};
    }

    HybridDecision selectHybrid(RHIDevice &device)
    {
        return selectHybrid(device.info(), caps(device.rayTracing()), caps(device.portableRayTracing()));
    }

    Feature sphereTrace(bool gpu)
    {
        return {"ray_trace", "Sphere ray tracer", gpu ? Support::Full : Support::Degraded,
                gpu ? "compute" : "cpu_upload", gpu ? "" : "Compute unavailable. CPU traces and uploads the image."};
    }

    std::vector<Feature> capabilityMatrix(RHIDevice &device)
    {
        const auto &info = device.info();
        const RayTracingCapabilities missing{};
        const auto *p = caps(device.rayTracing());
        const auto &rt = p ? *p : missing;
        const auto *cpu = caps(device.portableRayTracing());
        const bool native_as = rt.acceleration_structures && rt.hardware_ray_tracing;
        const bool bvh = cpu && cpu->software_fallback && cpu->acceleration_structures;
        return {
            selectHybrid(device).feature,
            sphereTrace(info.supports_compute),
            flag("compute", "Compute shaders", info.supports_compute, "Compute dispatch unavailable on this device."),
            {"acceleration_structures", "BLAS / TLAS", native_as ? Support::Full :
                bvh ? Support::Degraded : Support::Unavailable,
                native_as ? "hardware" : bvh ? "cpu_bvh" : "none",
                native_as ? "" : bvh ? "Portable CPU BVH replaces native structures." : "No acceleration provider."},
            flag("inline_query", "Native inline query", native_as && rt.inline_ray_query,
                 "The active provider has no native inline triangle queries."),
            flag("trace_rays", "TraceRays pipeline", rt.trace_rays, "No RT pipeline dispatch. Inline queries are separate."),
            flag("ray_queue", "Indirect ray dispatch", rt.ray_queue, "Indirect RT commands unavailable."),
            flag("cpu_query", "CPU ray query", bvh && cpu->ray_query, "No portable CPU query provider."),
            {"hybrid_queues", "Hybrid queue overlap", Support::Degraded, "serial_replay",
             "Graphics, compute and ray passes replay on one physical queue."},
            flag("mesh_shader", "Mesh shaders", info.supports_mesh_shader, "Not exposed by this RHI device."),
            flag("task_shader", "Task shaders", info.supports_task_shader, "Not exposed by this RHI device."),
            flag("vrs", "Variable rate shading", info.supports_vrs, "Not exposed by this RHI device."),
            flag("virtual_textures", "Virtual textures", info.supports_virtual_textures, "Not exposed by this RHI device.")
        };
    }
}
