#pragma once

#include "rhi/capabilities.hpp"
#include <vulkan/vulkan.h>
#include <string>
#include <unordered_set>
#include <vector>

namespace Genesis::RHI::VulkanRT
{
    using Extensions = std::unordered_set<std::string>;

    // Hybrid replays graphics and compute on one queue. A separate compute
    // family cannot supply dispatch support on a graphics-only queue.
    inline uint32_t graphicsFamily(const std::vector<VkQueueFamilyProperties> &families)
    {
        uint32_t fallback = UINT32_MAX;
        for (uint32_t i = 0; i < families.size(); ++i)
        {
            const auto &family = families[i];
            if (!family.queueCount || !(family.queueFlags & VK_QUEUE_GRAPHICS_BIT)) continue;
            if (family.queueFlags & VK_QUEUE_COMPUTE_BIT) return i;
            if (fallback == UINT32_MAX) fallback = i;
        }
        return fallback;
    }

    // Vulkan 1.2 promotes descriptor indexing, buffer addresses, SPIR-V 1.4
    // and shader float controls. The three KHR ray extensions remain separate.
    inline constexpr const char *dependencies11[] = {
        VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME, VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME,
        VK_KHR_SPIRV_1_4_EXTENSION_NAME, VK_KHR_SHADER_FLOAT_CONTROLS_EXTENSION_NAME
    };

    inline Probe dependencies(const Extensions &extensions, uint32_t version, const DeviceProbes &p,
                              bool buffer_address)
    {
        if (version < VK_API_VERSION_1_1) return {ProbeState::ApiLimited, "Vulkan 1.1 required"};
        if (p.compute.state != ProbeState::Exposed) return {p.compute.state, "Selected graphics queue lacks compute support"};
        if (p.acceleration.state != ProbeState::Exposed) return p.acceleration;
        if (!extensions.count(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME))
            return {ProbeState::DriverLimited, "Missing VK_KHR_deferred_host_operations", true};
        if (version < VK_API_VERSION_1_2)
            for (const char *extension : dependencies11)
                if (!extensions.count(extension)) return {ProbeState::DriverLimited, extension, true};
        if (!buffer_address) return {ProbeState::DriverLimited, "bufferDeviceAddress feature unavailable"};
        return {ProbeState::Exposed, version >= VK_API_VERSION_1_2 ?
            "Compute queue + AS + BDA + deferred host operations (Vulkan 1.2 core dependencies)" :
            "Compute queue + AS + BDA + deferred host operations (Vulkan 1.1 extensions)"};
    }

    inline VulkanRayFeatures requested(const DeviceProbes &p)
    {
        if (p.rt_dependencies.state != ProbeState::Exposed) return {};
        const bool pipeline = !p.vulkan_query_only && p.trace_rays.state == ProbeState::Exposed;
        return {p.inline_query.state == ProbeState::Exposed, pipeline,
                pipeline && p.indirect_rays.state == ProbeState::Exposed};
    }

    inline std::vector<VulkanRayFeatures> candidates(const DeviceProbes &p)
    {
        std::vector<VulkanRayFeatures> modes;
        const auto want = requested(p);
        auto addPipeline = [&](bool with_query) {
            if (want.indirect) modes.push_back({with_query, true, true});
            modes.push_back({with_query, true, false});
        };
        if (want.query && want.pipeline) addPipeline(true);
        if (want.query) modes.push_back({true, false, false});
        if (want.pipeline) addPipeline(false);
        modes.push_back({}); // Last resort keeps ordinary rendering and portable BVH.
        return modes;
    }

    // The callback must consume the pointers synchronously. Rebuild the
    // extension list and a minimal, zeroed pNext chain on every retry.
    template<class Create>
    VkResult createDevice(const VkDeviceCreateInfo &base, uint32_t version, DeviceProbes &probes,
                          Create create)
    {
        probes.vulkan_enabled = {};
        for (auto mode : candidates(probes))
        {
            VkDeviceCreateInfo ci = base;
            std::vector<const char *> names;
            VkPhysicalDeviceBufferDeviceAddressFeaturesKHR address{};
            VkPhysicalDeviceAccelerationStructureFeaturesKHR structures{};
            VkPhysicalDeviceRayQueryFeaturesKHR query{};
            VkPhysicalDeviceRayTracingPipelineFeaturesKHR pipeline{};
            if (mode.acceleration())
            {
                if (base.enabledExtensionCount)
                    names.assign(base.ppEnabledExtensionNames, base.ppEnabledExtensionNames + base.enabledExtensionCount);
                names.push_back(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
                names.push_back(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
                if (version < VK_API_VERSION_1_2)
                    for (const char *extension : dependencies11) names.push_back(extension);
                address.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES_KHR;
                address.bufferDeviceAddress = VK_TRUE;
                address.pNext = const_cast<void *>(base.pNext);
                structures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
                structures.accelerationStructure = VK_TRUE;
                structures.pNext = &address;
                void *chain = &structures;
                if (mode.query)
                {
                    names.push_back(VK_KHR_RAY_QUERY_EXTENSION_NAME);
                    query.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
                    query.rayQuery = VK_TRUE;
                    query.pNext = chain;
                    chain = &query;
                }
                if (mode.pipeline)
                {
                    names.push_back(VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME);
                    pipeline.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR;
                    pipeline.rayTracingPipeline = VK_TRUE;
                    pipeline.rayTracingPipelineTraceRaysIndirect = mode.indirect;
                    pipeline.pNext = chain;
                    chain = &pipeline;
                }
                ci.pNext = chain;
                ci.enabledExtensionCount = uint32_t(names.size());
                ci.ppEnabledExtensionNames = names.data();
            }
            const VkResult result = create(ci, mode);
            if (result == VK_SUCCESS)
            {
                probes.vulkan_enabled = mode;
                const auto want = requested(probes);
                probes.query_init_failed = want.query && !mode.query;
                probes.pipeline_init_failed = want.pipeline && !mode.pipeline;
                probes.indirect_init_failed = want.indirect && !mode.indirect;
                probes.rt_init_failed = !mode.acceleration() && (probes.query_init_failed || probes.pipeline_init_failed);
                return result;
            }
            if (!mode.acceleration() || result == VK_ERROR_OUT_OF_HOST_MEMORY ||
                result == VK_ERROR_OUT_OF_DEVICE_MEMORY || result == VK_ERROR_DEVICE_LOST) return result;
        }
        return VK_ERROR_INITIALIZATION_FAILED;
    }

    // Called after validating AS/BDA. Pipeline limits and dispatch functions
    // cannot disqualify an inline query, which only uses a compute shader.
    template<class LoadPipeline, class LoadIndirect>
    VulkanRayFeatures resolveProvider(VulkanRayFeatures enabled, LoadPipeline loadPipeline, LoadIndirect loadIndirect)
    {
        const bool pipeline = enabled.pipeline && loadPipeline();
        return {enabled.query, pipeline, pipeline && enabled.indirect && loadIndirect()};
    }

    inline VkPipelineStageFlags consumers(VulkanRayFeatures mode)
    {
        VkPipelineStageFlags stages = VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
        if (mode.query) stages |= VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        if (mode.pipeline) stages |= VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR;
        return stages;
    }
}
