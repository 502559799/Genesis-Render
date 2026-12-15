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

    const char *probeName(ProbeState state)
    {
        switch (state)
        {
        case ProbeState::Exposed: return "exposed";
        case ProbeState::ApiLimited: return "api_limited";
        case ProbeState::DriverLimited: return "driver_limited";
        case ProbeState::HardwareUnsupported: return "hardware_unsupported";
        case ProbeState::Unknown: return "unknown";
        }
        return "unknown";
    }

    const char *implementationName(Implementation kind)
    {
        switch (kind)
        {
        case Implementation::None: return "none";
        case Implementation::Native: return "native";
        case Implementation::Portable: return "portable";
        case Implementation::Emulated: return "emulated";
        case Implementation::Fallback: return "fallback";
        case Implementation::External: return "external";
        }
        return "unknown";
    }

    const char *causeName(Cause cause)
    {
        switch (cause)
        {
        case Cause::None: return "none";
        case Cause::EngineMissing: return "engine_missing";
        case Cause::ApiLimited: return "api_limited";
        case Cause::DriverLimited: return "driver_limited";
        case Cause::HardwareUnsupported: return "hardware_unsupported";
        case Cause::NotEnabled: return "not_enabled";
        case Cause::RuntimeFailure: return "runtime_failure";
        case Cause::SceneInput: return "scene_input";
        case Cause::Unknown: return "unknown";
        }
        return "unknown";
    }

    namespace
    {
        Cause limitation(Probe p, bool failed = false)
        {
            switch (p.state)
            {
            case ProbeState::ApiLimited: return Cause::ApiLimited;
            case ProbeState::DriverLimited: return Cause::DriverLimited;
            case ProbeState::HardwareUnsupported: return Cause::HardwareUnsupported;
            case ProbeState::Exposed: return failed ? Cause::RuntimeFailure : Cause::NotEnabled;
            case ProbeState::Unknown: return Cause::Unknown;
            }
            return Cause::Unknown;
        }
        const RayTracingCapabilities *caps(IRHIRayTracing *provider)
        {
            return provider ? &provider->capabilities() : nullptr;
        }

        Feature flag(const char *id, const char *label, bool available, Probe probe,
                     const char *reason, bool init_failed = false)
        {
            if (available)
                return {id, label, Support::Full, "supported", "", Implementation::Native, Cause::None, probe};
            auto cause = limitation(probe, init_failed);
            if (cause == Cause::RuntimeFailure) reason = "RT device or provider initialization failed.";
            else if (cause == Cause::NotEnabled) reason = "Advertised but not enabled by the current device configuration.";
            else if (cause == Cause::ApiLimited && *probe.evidence) reason = probe.evidence;
            return {id, label, Support::Unavailable, "none", reason, Implementation::None, cause, probe};
        }

        Feature optionalStage(const char *id, const char *label, bool enabled, Probe probe, const char *missing)
        {
            if (!enabled && probe.state == ProbeState::Exposed)
                return {id, label, Support::Unavailable, "none", missing, Implementation::None,
                        Cause::EngineMissing, probe};
            return flag(id, label, enabled, probe, probe.state == ProbeState::Unknown ?
                "Prerequisite not verified. No engine path." : "Required feature not exposed. No engine path.");
        }
    }

    HybridDecision selectHybrid(const DeviceInfo &info, const RayTracingCapabilities *primary,
                                const RayTracingCapabilities *portable)
    {
        constexpr auto id = "hybrid_trace";
        constexpr auto label = "Hybrid ray query";
        const auto &p = info.probes;
        const auto query = p.inline_query;
        if (primary && primary->hardware_ray_tracing && primary->inline_ray_query &&
            primary->acceleration_structures && info.supports_compute)
            return {HybridPath::NativeInline, {id, label, Support::Full, "inline_query", "",
                    Implementation::Native, Cause::None, query}};

        if (!portable || !portable->acceleration_structures || !portable->software_fallback)
            return {HybridPath::Unavailable, {id, label, Support::Unavailable, "none",
                    "No usable native inline query or portable BVH provider.", Implementation::None,
                    limitation(query, p.rt_init_failed), query}};
        if (info.supports_compute && portable->portable_compute_dispatch)
        {
            const auto cause = limitation(query, p.rt_init_failed);
            const auto *why = cause == Cause::RuntimeFailure ? "Native RT initialization failed. Using compute BVH." :
                              cause == Cause::NotEnabled ? "Inline query advertised but not enabled. Using compute BVH." :
                              "Native inline query unavailable. Compute shader traverses the portable BVH.";
            return {HybridPath::ComputeBVH, {id, label, Support::Degraded, "compute_bvh", why,
                    Implementation::Portable, cause, query}};
        }
        if (!info.supports_compute && info.backend == BackendType::OpenGL)
            return {HybridPath::FragmentBVH, {id, label, Support::Degraded, "fragment_bvh",
                    "No compute shaders. OpenGL uses texture buffers and fragment passes.",
                    Implementation::Fallback, limitation(p.compute), p.compute}};
        return {HybridPath::Unavailable, {id, label, Support::Unavailable, "none",
                "Portable dispatch unavailable. Fragment BVH requires the OpenGL compatibility path.",
                Implementation::None, limitation(p.compute), p.compute}};
    }

    HybridDecision selectHybrid(RHIDevice &device)
    {
        return selectHybrid(device.info(), caps(device.rayTracing()), caps(device.portableRayTracing()));
    }

    Feature sphereTrace(bool gpu, Probe compute)
    {
        return {"ray_trace", "Sphere ray tracer", gpu ? Support::Full : Support::Degraded,
                gpu ? "compute" : "cpu_upload", gpu ? "" : "Compute unavailable. CPU traces and uploads the image.",
                gpu ? Implementation::Native : Implementation::Fallback,
                gpu ? Cause::None : limitation(compute, true), compute};
    }

    std::vector<Feature> capabilityMatrix(RHIDevice &device)
    {
        return capabilityMatrix(device.info(), caps(device.rayTracing()), caps(device.portableRayTracing()));
    }

    std::vector<Feature> capabilityMatrix(const DeviceInfo &info, const RayTracingCapabilities *primary,
                                          const RayTracingCapabilities *cpu)
    {
        const auto &p = info.probes;
        const RayTracingCapabilities missing{};
        const auto &rt = primary ? *primary : missing;
        const bool native_as = rt.acceleration_structures && rt.hardware_ray_tracing;
        const bool bvh = cpu && cpu->software_fallback && cpu->acceleration_structures;
        auto structures = flag("acceleration_structures", "BLAS / TLAS", native_as, p.acceleration,
                               "No acceleration provider.", p.rt_init_failed);
        if (native_as) structures.path = "hardware";
        else if (bvh)
        {
            structures.path = "cpu_bvh";
            structures.support = Support::Degraded;
            structures.implementation = Implementation::Emulated;
            structures.reason = "Portable CPU BVH replaces native structures.";
        }
        auto cpu_query = flag("cpu_query", "CPU ray query", bvh && cpu->ray_query, {}, "No portable CPU query provider.");
        if (cpu_query.support == Support::Full) cpu_query.implementation = Implementation::Portable;
        auto inline_query = flag("inline_query", "Native inline query", native_as && rt.inline_ray_query, p.inline_query,
                                 "The active provider has no native inline triangle queries.", p.rt_init_failed);
        if (inline_query.cause == Cause::NotEnabled && info.backend == BackendType::Vulkan && !rt.trace_rays)
            inline_query.reason = "Genesis currently enables rayQuery only with the full Vulkan RT pipeline.";
        auto textures = optionalStage("virtual_textures", "Virtual textures", info.supports_virtual_textures,
                                      p.sparse_2d, "Sparse backing only. No page cache or streaming.");
        // Sparse residency is optional. A software atlas would also be possible.
        if (!info.supports_virtual_textures && p.sparse_2d.state != ProbeState::Exposed)
        {
            textures.cause = Cause::EngineMissing;
            textures.reason = "No page cache or streaming. Sparse backing is optional.";
        }
        return {
            selectHybrid(info, primary, cpu).feature,
            sphereTrace(info.supports_compute, p.compute),
            flag("compute", "Compute shaders", info.supports_compute, p.compute, "Compute dispatch unavailable."),
            structures,
            inline_query,
            flag("trace_rays", "TraceRays pipeline", rt.trace_rays, p.trace_rays,
                 "No RT pipeline dispatch. Inline queries are separate.", p.rt_init_failed),
            flag("ray_queue", "Indirect ray dispatch", rt.ray_queue, p.indirect_rays,
                 "Indirect RT commands unavailable.", p.rt_init_failed),
            cpu_query,
            {"hybrid_queues", "Hybrid queue overlap", Support::Degraded, "serial_replay",
             "Scheduler replays all passes on one physical queue.", Implementation::Fallback, Cause::EngineMissing},
            optionalStage("mesh_shader", "Mesh shaders", info.supports_mesh_shader, p.mesh,
                          "Mesh stage exposed. Genesis uses vertex draws."),
            optionalStage("task_shader", "Task shaders", info.supports_task_shader, p.task,
                          "Task/object stage exposed. No mesh dispatch."),
            optionalStage("vrs", "Variable rate shading", info.supports_vrs, p.rate_map,
                          "Rate control exposed. No render pass integration."),
            textures
        };
    }
}
