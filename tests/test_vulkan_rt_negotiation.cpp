#include "test_framework.hpp"
#if GENESIS_RHI_VULKAN
#include "rhi/vulkan/vk_rt_negotiation.hpp"

using namespace Genesis::RHI;

namespace
{
    DeviceProbes adapter(bool query, bool pipeline, bool indirect)
    {
        DeviceProbes p;
        p.compute = p.acceleration = p.rt_dependencies = {ProbeState::Exposed, "available"};
        auto bit = [](bool on) { return Probe{on ? ProbeState::Exposed : ProbeState::DriverLimited, "bit"}; };
        p.inline_query = bit(query);
        p.trace_rays = bit(pipeline);
        p.indirect_rays = bit(indirect);
        return p;
    }

    void checkRequest(const VkDeviceCreateInfo &ci, uint32_t version, VulkanRayFeatures mode)
    {
        VulkanRT::Extensions extensions(ci.ppEnabledExtensionNames, ci.ppEnabledExtensionNames + ci.enabledExtensionCount);
        CHECK(extensions.size() == ci.enabledExtensionCount);
        CHECK(extensions.count(VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 1);
        CHECK(extensions.count(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME) == mode.acceleration());
        CHECK(extensions.count(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME) == mode.acceleration());
        CHECK(extensions.count(VK_KHR_RAY_QUERY_EXTENSION_NAME) == mode.query);
        CHECK(extensions.count(VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME) == mode.pipeline);
        for (auto name : VulkanRT::dependencies11)
            CHECK(extensions.count(name) == (mode.acceleration() && version < VK_API_VERSION_1_2));
        bool address = false, structures = false, pipeline = false, query = false;
        for (auto *s = static_cast<const VkBaseInStructure *>(ci.pNext); s; s = s->pNext)
        {
            switch (s->sType)
            {
            case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES_KHR:
                address = reinterpret_cast<const VkPhysicalDeviceBufferDeviceAddressFeaturesKHR *>(s)->bufferDeviceAddress;
                break;
            case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR:
                structures = reinterpret_cast<const VkPhysicalDeviceAccelerationStructureFeaturesKHR *>(s)->accelerationStructure;
                break;
            case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR:
                CHECK(mode.query);
                query = reinterpret_cast<const VkPhysicalDeviceRayQueryFeaturesKHR *>(s)->rayQuery;
                break;
            case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR:
            {
                CHECK(mode.pipeline);
                const auto *rt = reinterpret_cast<const VkPhysicalDeviceRayTracingPipelineFeaturesKHR *>(s);
                pipeline = rt->rayTracingPipeline;
                CHECK(rt->rayTracingPipelineTraceRaysIndirect == mode.indirect);
                break;
            }
            default: CHECK(false);
            }
        }
        CHECK(address == mode.acceleration() && structures == mode.acceleration());
        CHECK(query == mode.query && pipeline == mode.pipeline);
        const auto stages = VulkanRT::consumers(mode);
        CHECK(bool(stages & VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT) == mode.query);
        CHECK(bool(stages & VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR) == mode.pipeline);
    }

    VkDeviceCreateInfo baseRequest()
    {
        static const char *swapchain = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
        VkDeviceCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        ci.enabledExtensionCount = 1;
        ci.ppEnabledExtensionNames = &swapchain;
        return ci;
    }
}

TEST(vulkan_rt_negotiation, prefer_one_queue_for_graphics_and_compute)
{
    std::vector<VkQueueFamilyProperties> families(4);
    families[0].queueFlags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
    families[1].queueFlags = VK_QUEUE_COMPUTE_BIT;
    families[1].queueCount = 1;
    CHECK(VulkanRT::graphicsFamily(families) == UINT32_MAX);
    families[2].queueFlags = VK_QUEUE_GRAPHICS_BIT;
    families[2].queueCount = 1;
    CHECK(VulkanRT::graphicsFamily(families) == 2);
    families[3].queueFlags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
    families[3].queueCount = 1;
    CHECK(VulkanRT::graphicsFamily(families) == 3);
    families[0].queueCount = 1;
    CHECK(VulkanRT::graphicsFamily(families) == 0);
}

TEST(vulkan_rt_negotiation, query_only_diagnostics_never_request_pipeline_or_fake_support)
{
    for (bool exposed : {false, true})
    for (bool reject : {false, true})
    {
        auto p = adapter(exposed, true, true);
        p.vulkan_query_only = true;
        int calls = 0;
        const auto result = VulkanRT::createDevice(baseRequest(), VK_API_VERSION_1_2, p,
            [&](const auto &ci, auto mode) {
                checkRequest(ci, VK_API_VERSION_1_2, mode);
                CHECK(!mode.pipeline && !mode.indirect);
                CHECK(mode.query == (exposed && calls == 0));
                ++calls;
                return mode.query && reject ? VK_ERROR_FEATURE_NOT_PRESENT : VK_SUCCESS;
            });
        CHECK(result == VK_SUCCESS && calls == 1 + (exposed && reject));
        CHECK(p.vulkan_enabled.query == (exposed && !reject));
        CHECK(p.query_init_failed == (exposed && reject));
        CHECK(!p.pipeline_init_failed && !p.indirect_init_failed);
        CHECK(p.trace_rays.state == ProbeState::Exposed && p.indirect_rays.state == ProbeState::Exposed);
    }
}

TEST(vulkan_rt_negotiation, shared_prerequisites_and_promotions)
{
    auto p = adapter(true, true, true);
    VulkanRT::Extensions ext{VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME};
    auto supported = [&](uint32_t version, bool address = true) {
        p.rt_dependencies = VulkanRT::dependencies(ext, version, p, address);
        if (p.rt_dependencies.state == ProbeState::Exposed) return true;
        CHECK(VulkanRT::candidates(p).size() == 1);
        CHECK(!VulkanRT::candidates(p).front().acceleration());
        return false;
    };
    CHECK(!supported(VK_API_VERSION_1_0));
    CHECK(supported(VK_API_VERSION_1_2));
    CHECK(!supported(VK_API_VERSION_1_2, false));
    for (auto name : VulkanRT::dependencies11)
    {
        CHECK(!supported(VK_API_VERSION_1_1));
        ext.insert(name);
    }
    CHECK(supported(VK_API_VERSION_1_1));
    ext.erase(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
    CHECK(!supported(VK_API_VERSION_1_2));
    ext.insert(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
    p.acceleration.state = ProbeState::DriverLimited;
    CHECK(!supported(VK_API_VERSION_1_2));
    p.acceleration.state = ProbeState::Exposed;
    p.compute.state = ProbeState::DriverLimited;
    CHECK(!supported(VK_API_VERSION_1_2));
}

TEST(vulkan_rt_negotiation, minimal_extensions_and_feature_chains)
{
    for (auto version : {VK_API_VERSION_1_1, VK_API_VERSION_1_2})
    for (bool query : {false, true})
    for (bool pipeline : {false, true})
    for (bool indirect : {false, true})
    {
        auto p = adapter(query, pipeline, indirect);
        auto result = VulkanRT::createDevice(baseRequest(), version, p, [&](const auto &ci, auto mode) {
            checkRequest(ci, version, mode);
            CHECK(mode.pipeline == pipeline && mode.query == query);
            CHECK(mode.indirect == (pipeline && indirect));
            return VK_SUCCESS;
        });
        CHECK(result == VK_SUCCESS);
        CHECK(p.vulkan_enabled.query == query && p.vulkan_enabled.pipeline == pipeline);
        CHECK(!p.rt_init_failed && !p.query_init_failed && !p.pipeline_init_failed);
    }
}

TEST(vulkan_rt_negotiation, optional_entry_points_do_not_block_queries)
{
    int pipelines = 0, indirects = 0;
    auto failPipeline = [&] { ++pipelines; return false; };
    auto failIndirect = [&] { ++indirects; return false; };
    auto query = VulkanRT::resolveProvider({true, false, false}, failPipeline, failIndirect);
    CHECK(query.query && !query.pipeline && !query.indirect);
    CHECK(pipelines == 0 && indirects == 0);
    auto partial = VulkanRT::resolveProvider({true, true, true}, failPipeline, failIndirect);
    CHECK(partial.query && !partial.pipeline && !partial.indirect);
    CHECK(pipelines == 1 && indirects == 0);
    auto direct = VulkanRT::resolveProvider({true, true, true}, [] { return true; }, failIndirect);
    CHECK(direct.query && direct.pipeline && !direct.indirect);
    CHECK(indirects == 1);
    auto disabled = VulkanRT::resolveProvider({false, true, true}, failPipeline, failIndirect);
    CHECK(!disabled.acceleration() && !disabled.indirect);
    CHECK(pipelines == 2 && indirects == 1);
}

TEST(vulkan_rt_negotiation, recover_from_each_rejected_combination)
{
    const VulkanRayFeatures expected[] = {
        {true, true, true}, {true, true, false}, {true, false, false},
        {false, true, true}, {false, true, false}, {}
    };
    for (int accept = 0; accept < 6; ++accept)
    {
        auto p = adapter(true, true, true);
        int calls = 0;
        const auto base = baseRequest();
        auto result = VulkanRT::createDevice(base, VK_API_VERSION_1_1, p, [&](const auto &ci, auto mode) {
            checkRequest(ci, VK_API_VERSION_1_1, mode);
            const auto want = expected[calls];
            CHECK(mode.query == want.query && mode.pipeline == want.pipeline && mode.indirect == want.indirect);
            return calls++ == accept ? VK_SUCCESS : VK_ERROR_FEATURE_NOT_PRESENT;
        });
        CHECK(result == VK_SUCCESS && calls == accept + 1);
        CHECK(!base.pNext && base.enabledExtensionCount == 1);
        CHECK(p.vulkan_enabled.query == expected[accept].query);
        CHECK(p.vulkan_enabled.pipeline == expected[accept].pipeline);
        CHECK(p.vulkan_enabled.indirect == expected[accept].indirect);
        CHECK(p.query_init_failed == !expected[accept].query);
        CHECK(p.pipeline_init_failed == !expected[accept].pipeline);
        CHECK(p.indirect_init_failed == !expected[accept].indirect);
        CHECK(p.rt_init_failed == !expected[accept].acceleration());
    }
    for (auto fatal : {VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_DEVICE_LOST})
    {
        auto p = adapter(true, true, true);
        int calls = 0;
        auto result = VulkanRT::createDevice(baseRequest(), VK_API_VERSION_1_2, p,
            [&](const auto &, auto) { ++calls; return fatal; });
        CHECK(result == fatal && calls == 1 && !p.vulkan_enabled.acceleration());
    }
}
#endif
