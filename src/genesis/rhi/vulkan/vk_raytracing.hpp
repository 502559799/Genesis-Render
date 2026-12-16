/*
 * Genesis Render - native Vulkan KHR ray tracing sub-interface
 *
 * The factory always returns an interface so callers can inspect capabilities.
 * A device without a usable AS consumer reports hardware=false. This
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

        // The build switch enables the implementation. Runtime authorization
        // comes exclusively from VkDeviceRHI::enabledRays(), after device and
        // VMA creation. AS + BDA support query and pipeline independently.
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
