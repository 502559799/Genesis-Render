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

        // Preserve the adapter's individual bit for inspection even when a
        // shared prerequisite prevents enabling it on the logical device.
        bool blocked(const DeviceProbes &p, Probe bit)
        {
            return bit.state == ProbeState::Exposed && p.rt_dependencies.state != ProbeState::Unknown &&
                   p.rt_dependencies.state != ProbeState::Exposed;
        }

        Feature rayFlag(const DeviceProbes &p, const char *id, const char *label, bool available,
                        Probe bit, const char *reason, bool failed = false)
        {
            if (!available && blocked(p, bit))
                return {id, label, Support::Unavailable, "none", p.rt_dependencies.evidence,
                        Implementation::None, limitation(p.rt_dependencies), bit};
            return flag(id, label, available, bit, reason, p.rt_init_failed || failed);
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

    bool translationLimited(const DeviceInfo &info, const Feature &f)
    {
        if (info.backend != BackendType::Vulkan || !info.vulkan.moltenvk ||
            f.cause != Cause::DriverLimited) return false;
        // Missing extensions identify the Vulkan interface boundary. A false
        // feature bit or a queue restriction alone cannot identify its source.
        return f.prerequisite.missing_extension ||
               (blocked(info.probes, f.prerequisite) && info.probes.rt_dependencies.missing_extension);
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

        const auto query_cause = blocked(p, query) ? limitation(p.rt_dependencies) :
                                 limitation(query, p.rt_init_failed || p.query_init_failed);
        if (!portable || !portable->acceleration_structures || !portable->software_fallback)
            return {HybridPath::Unavailable, {id, label, Support::Unavailable, "none",
                    "No usable native inline query or portable BVH provider.", Implementation::None,
                    query_cause, query}};
        if (info.supports_compute && portable->portable_compute_dispatch)
        {
            const auto cause = query_cause;
            const auto *why = cause == Cause::RuntimeFailure ? "Inline query initialization failed. Using compute BVH." :
                              blocked(p, query) ? p.rt_dependencies.evidence :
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

    Feature computeQueues(const DeviceInfo &info)
    {
        constexpr auto id = "hybrid_queues"; // stable Editor / MCP identifier
        constexpr auto label = "Asynchronous compute queues";
        const Probe probe = info.probes.async_compute;
        if (info.supports_compute && info.supports_async_compute)
            return {id, label, Support::Full,
                    info.backend == BackendType::Metal ? "metal_event" :
                    info.dedicated_compute_family ? "vk_compute_family" : "vk_second_queue",
                    "Independent buffer dispatches can signal graphics on GPU. Overlap depends on scheduling.",
                    Implementation::Native, Cause::None, probe};
        return {id, label, Support::Degraded, "serial_replay",
                probe.state == ProbeState::Exposed ? "Extra queue or synchronization setup failed. Using graphics." :
                *probe.evidence ? probe.evidence : "No independent compute queue. Using serial playback.",
                Implementation::Fallback, limitation(probe, true), probe};
    }

    Feature gpuDriven(const DeviceInfo &info)
    {
        constexpr auto id = "gpu_driven";
        constexpr auto label = "GPU Driven indirect culling";
        const auto &p = info.probes;
        if (info.supports_compute && info.supports_indirect_draw)
        {
            const char *detail = info.supports_multi_draw_indirect
                ? "Compute culling + native multi-draw indirect."
                : "Compute culling + indirect draw commands.";
            return {id, label, Support::Full, "gpu_compute_indirect", detail,
                    Implementation::Native, Cause::None, p.indirect_draw};
        }
        if (info.supports_indirect_draw)
        {
            return {id, label, Support::Degraded, "cpu_cull_indirect",
                    "Compute shaders unavailable. CPU frustum culling feeds indirect UBO-chunk draws.",
                    Implementation::Fallback, limitation(p.compute), p.compute};
        }
        return {id, label, Support::Unavailable, "none",
                "Indirect draw commands unavailable on this backend.",
                Implementation::None, limitation(p.indirect_draw), p.indirect_draw};
    }

    Feature meshletPipeline(const DeviceInfo &info)
    {
        constexpr auto id = "meshlet_pipeline";
        constexpr auto label = "Meshlet rendering";
        const auto &p = info.probes;
        if (info.supports_mesh_shader && info.supports_task_shader)
        {
            const char *path = (info.backend == BackendType::Metal) ? "metal_mesh_task" : "vk_mesh_task";
            return {id, label, Support::Full, path,
                    "Native hardware Task/Object + Mesh shader culling and rasterization.",
                    Implementation::Native, Cause::None, p.mesh};
        }
        if (info.supports_compute && info.supports_indirect_draw)
        {
            return {id, label, Support::Degraded, "compute_meshlet_cull",
                    "Hardware mesh shaders unavailable. Compute meshlet frustum+cone culling feeds indirect draws.",
                    Implementation::Fallback, limitation(p.mesh), p.mesh};
        }
        if (info.supports_indirect_draw)
        {
            return {id, label, Support::Degraded, "cpu_meshlet_cull",
                    "Hardware mesh and compute shaders unavailable. CPU meshlet culling feeds indirect draws.",
                    Implementation::Fallback, limitation(p.mesh), p.mesh};
        }
        return {id, label, Support::Unavailable, "none",
                "Meshlet rendering requires mesh shaders or indirect draw fallback.",
                Implementation::None, limitation(p.mesh), p.mesh};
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
        auto structures = rayFlag(p, "acceleration_structures", "BLAS / TLAS", native_as, p.acceleration,
                               "No acceleration provider.");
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
        auto inline_query = rayFlag(p, "inline_query", "Native inline query", native_as && rt.inline_ray_query,
                                    p.inline_query, "No native inline triangle queries.", p.query_init_failed);
        if (inline_query.cause == Cause::RuntimeFailure && rt.trace_rays)
            inline_query.reason = "Inline query initialization failed. TraceRays remains available.";
        auto pipelineFlag = [&](const char *id, const char *label, bool available, Probe bit,
                                const char *reason, bool failed) {
            if (p.vulkan_query_only && bit.state == ProbeState::Exposed && !available)
                return Feature{id, label, Support::Unavailable, "none", "Disabled by GENESIS_VK_QUERY_ONLY.",
                               Implementation::None, Cause::NotEnabled, bit};
            return rayFlag(p, id, label, available, bit, reason, failed);
        };
        auto trace = pipelineFlag("trace_rays", "TraceRays pipeline", rt.trace_rays, p.trace_rays,
                                  "No RT pipeline dispatch. Inline queries are separate.", p.pipeline_init_failed);
        if (trace.cause == Cause::RuntimeFailure && rt.inline_ray_query)
            trace.reason = "TraceRays initialization failed. Inline queries remain available.";
        const auto hybrid = selectHybrid(info, primary, cpu);
        Feature textures{"virtual_textures", "Virtual textures", Support::Full, "paged_atlas",
                         "Streamed base color pages. Sparse residency is optional.",
                         Implementation::Portable, Cause::None, p.sparse_2d};
        return {
            hybrid.feature,
            sphereTrace(info.supports_compute, p.compute),
            gpuDriven(info),
            meshletPipeline(info),
            flag("compute", "Compute shaders", info.supports_compute, p.compute, "Compute dispatch unavailable."),
            structures,
            inline_query,
            trace,
            pipelineFlag("ray_queue", "Native TraceRaysIndirect", rt.ray_queue, p.indirect_rays,
                         "Indirect RT commands unavailable.", p.indirect_init_failed || p.pipeline_init_failed),
            hybrid.path == HybridPath::NativeInline || hybrid.path == HybridPath::ComputeBVH ?
                Feature{"hybrid_ray_queue", "Hybrid GPU ray queue", Support::Full,
                        "indirect_tiles", "GPU-generated 8x8 tile queue. Independent of TraceRaysIndirect.",
                        Implementation::Portable, Cause::None, p.compute} :
                Feature{"hybrid_ray_queue", "Hybrid GPU ray queue", Support::Unavailable,
                        "none", "Requires compute and a compatible Hybrid ray query path.",
                        Implementation::None, info.supports_compute ? hybrid.feature.cause : limitation(p.compute), p.compute},
            cpu_query,
            computeQueues(info),
            optionalStage("mesh_shader", "Mesh shaders", info.supports_mesh_shader, p.mesh,
                          "Mesh stage exposed. Genesis uses vertex draws."),
            optionalStage("task_shader", "Task shaders", info.supports_task_shader, p.task,
                          "Task/object stage exposed. No mesh dispatch."),
            info.supports_vrs ?
                Feature{"vrs", "Variable rate shading", Support::Full,
                        info.backend == BackendType::Metal ? "metal_rate_map" : "vk_pipeline_2x2",
                        "Opaque scene and sky only", Implementation::Native, Cause::None, p.rate_map} :
                optionalStage("vrs", "Variable rate shading", false, p.rate_map,
                              "Exposed rate control has no enabled pipeline on this device."),
            textures,
            (info.supports_astc_ldr || info.supports_etc2) ?
                Feature{"ktx2", "KTX2 / Basis Universal", Support::Full,
                        info.supports_astc_ldr ? (info.supports_etc2 ? "ASTC + ETC2" : "ASTC") : "ETC2",
                        "2D LDR. See Material Texture Maps for the format selected per texture.",
                        Implementation::Native, Cause::None, {ProbeState::Exposed, "Enabled texture compression"}} :
                Feature{"ktx2", "KTX2 / Basis Universal", Support::Degraded, "RGBA8",
                        "Neither ETC2 nor ASTC LDR is exposed by this backend. Decode on the CPU.",
                        Implementation::Fallback, Cause::ApiLimited, {ProbeState::ApiLimited, "No enabled texture compression"}}
        };
    }
}
