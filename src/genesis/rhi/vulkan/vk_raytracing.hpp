/*
 * Genesis Render - native Vulkan KHR ray tracing sub-interface
 *
 * The factory always returns an interface so callers can inspect capabilities.
 * A device without a fully enabled native RT stack reports hardware=false; this
 * header never substitutes the software implementation.
 */
#ifndef __GENESIS_VK_RAY_TRACING_HPP__
#define __GENESIS_VK_RAY_TRACING_HPP__

#include "rhi/rhi_raytracing.hpp"

namespace Genesis
{
    namespace RHI
    {
        class VkDeviceRHI;

        /*
         * VkDeviceRHI's public API exposes native handles, but not the enabled
         * VkDevice extension/feature lists. Vulkan physical-device queries only
         * report support, not what was enabled at vkCreateDevice. Consequently
         * native RT is conservatively disabled unless the device integration
         * explicitly defines GENESIS_VULKAN_RT_DEVICE_ENABLED=1 in every Vulkan
         * RT translation unit. Doing so is a contract that:
         *
         *  - VK_KHR_acceleration_structure, VK_KHR_ray_tracing_pipeline,
         *    VK_KHR_deferred_host_operations, VK_KHR_buffer_device_address and
         *    their dependencies were enabled on this exact logical device;
         *  - accelerationStructure, rayTracingPipeline and bufferDeviceAddress
         *    features were enabled (and rayTracingPipelineTraceRaysIndirect when
         *    RayQueue is advertised);
         *  - VMA was created with VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT;
         *  - shared buffers tagged AccelerationStructureInput were created with
         *    SHADER_DEVICE_ADDRESS and ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY
         *    usage, and indirect trace buffers have SHADER_DEVICE_ADDRESS usage.
         *
         * The default remains zero because the current VkDeviceRHI creates a
         * non-RT logical device. Physical-device support, loaded entry points and
         * properties are still checked at runtime when the contract is enabled.
         */
#ifndef GENESIS_VULKAN_RT_DEVICE_ENABLED
#define GENESIS_VULKAN_RT_DEVICE_ENABLED 0
#endif

        // The caller/device owner retains ownership of the returned interface.
        // Unsupported creation/build/dispatch operations fail and set lastError.
        // Synchronous AS Build/Update/Compact require cmd == nullptr and use a
        // private one-shot submission/fence. Non-null cmd is explicitly rejected:
        // the common backend has no external-submission fence hook, so it cannot
        // preserve command order or publish completion safely. Use Async for
        // overlapped builds. TraceRay/RayQueue do record into the supplied cmd;
        // their referenced resources must stay alive until submission/completion.
        IRHIRayTracing *createVulkanRayTracing(VkDeviceRHI *device);

    } // namespace RHI
} // namespace Genesis

#endif // __GENESIS_VK_RAY_TRACING_HPP__
