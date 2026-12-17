#pragma once

#include <vulkan/vulkan.h>
#include <vector>

namespace Genesis::RHI
{
    struct VulkanComputeQueue
    {
        uint32_t family = UINT32_MAX;
        uint32_t index = 0;
        bool dedicated = false;
        bool available() const { return family != UINT32_MAX; }
    };

    // Retain a graphics + compute queue for serial fallback. Do not alias a
    // separate present queue at index zero. Prefer a compute-only family.
    inline VulkanComputeQueue selectComputeQueue(const std::vector<VkQueueFamilyProperties> &families,
                                                 uint32_t graphics, uint32_t present)
    {
        if (graphics >= families.size() || !(families[graphics].queueFlags & VK_QUEUE_COMPUTE_BIT))
            return {};
        VulkanComputeQueue best;
        for (uint32_t i = 0; i < families.size(); ++i)
        {
            const auto &f = families[i];
            const uint32_t index = i == graphics || i == present ? 1u : 0u;
            if (!(f.queueFlags & VK_QUEUE_COMPUTE_BIT) || index >= f.queueCount) continue;
            if (!(f.queueFlags & VK_QUEUE_GRAPHICS_BIT)) return {i, index, true};
            if (!best.available() || i == graphics) best = {i, index, false};
        }
        return best;
    }
}
