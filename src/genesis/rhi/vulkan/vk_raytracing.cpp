/*
 * Genesis Render - native Vulkan KHR ray tracing sub-interface
 *
 * All native handles and VMA types are confined to this translation unit. The
 * implementation deliberately has no software fallback: when the logical device
 * does not satisfy the enablement contract, every hardware operation fails.
 */
#include "rhi/vulkan/vk_raytracing.hpp"
#include "rhi/vulkan/vk_backend.hpp"

#include "external/vk_mem_alloc.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Genesis
{
    namespace RHI
    {
        namespace
        {
            constexpr uint64_t kMaxUint24 = 0x00ffffffull;
            constexpr VkDeviceSize kAccelerationStructureOffsetAlignment = 256;

            bool checkedAdd(uint64_t a, uint64_t b, uint64_t &out)
            {
                if (a > std::numeric_limits<uint64_t>::max() - b) return false;
                out = a + b;
                return true;
            }

            bool checkedMul(uint64_t a, uint64_t b, uint64_t &out)
            {
                if (a != 0 && b > std::numeric_limits<uint64_t>::max() / a) return false;
                out = a * b;
                return true;
            }

            bool isPowerOfTwo(uint64_t value)
            {
                return value != 0 && (value & (value - 1)) == 0;
            }

            VmaAllocator rtVmaAllocator(void *allocator)
            {
                return reinterpret_cast<VmaAllocator>(allocator);
            }

            VmaAllocation rtVmaAllocation(void *allocation)
            {
                return reinterpret_cast<VmaAllocation>(allocation);
            }

            bool checkedAlignUp(uint64_t value, uint64_t alignment, uint64_t &out)
            {
                if (!isPowerOfTwo(alignment)) return false;
                const uint64_t mask = alignment - 1;
                if (!checkedAdd(value, mask, out)) return false;
                out &= ~mask;
                return true;
            }

            bool hasShader(const ShaderStageDesc &stage)
            {
                return stage.code != nullptr || stage.code_size != 0;
            }

            bool opacityRequested(const OpacityMicromapDesc &desc)
            {
                return desc.data != nullptr || desc.data_offset != 0 || desc.subdivision_level != 0 ||
                       desc.format != 0 || !desc.name.empty();
            }

            VkShaderStageFlagBits rtShaderStage(ShaderStageFlagBits stage)
            {
                switch (stage)
                {
                case ShaderStageFlagBits::RayGeneration: return VK_SHADER_STAGE_RAYGEN_BIT_KHR;
                case ShaderStageFlagBits::AnyHit: return VK_SHADER_STAGE_ANY_HIT_BIT_KHR;
                case ShaderStageFlagBits::ClosestHit: return VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR;
                case ShaderStageFlagBits::Miss: return VK_SHADER_STAGE_MISS_BIT_KHR;
                case ShaderStageFlagBits::Intersection: return VK_SHADER_STAGE_INTERSECTION_BIT_KHR;
                case ShaderStageFlagBits::Callable: return VK_SHADER_STAGE_CALLABLE_BIT_KHR;
                default: return static_cast<VkShaderStageFlagBits>(0);
                }
            }

            VkShaderStageFlags rtShaderStageMask(ShaderStageFlags flags)
            {
                VkShaderStageFlags out = 0;
                if (flags & (uint32_t)ShaderStageFlagBits::Vertex) out |= VK_SHADER_STAGE_VERTEX_BIT;
                if (flags & (uint32_t)ShaderStageFlagBits::Fragment) out |= VK_SHADER_STAGE_FRAGMENT_BIT;
                if (flags & (uint32_t)ShaderStageFlagBits::Compute) out |= VK_SHADER_STAGE_COMPUTE_BIT;
                if (flags & (uint32_t)ShaderStageFlagBits::Geometry) out |= VK_SHADER_STAGE_GEOMETRY_BIT;
                if (flags & (uint32_t)ShaderStageFlagBits::RayGeneration) out |= VK_SHADER_STAGE_RAYGEN_BIT_KHR;
                if (flags & (uint32_t)ShaderStageFlagBits::AnyHit) out |= VK_SHADER_STAGE_ANY_HIT_BIT_KHR;
                if (flags & (uint32_t)ShaderStageFlagBits::ClosestHit) out |= VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR;
                if (flags & (uint32_t)ShaderStageFlagBits::Miss) out |= VK_SHADER_STAGE_MISS_BIT_KHR;
                if (flags & (uint32_t)ShaderStageFlagBits::Intersection) out |= VK_SHADER_STAGE_INTERSECTION_BIT_KHR;
                if (flags & (uint32_t)ShaderStageFlagBits::Callable) out |= VK_SHADER_STAGE_CALLABLE_BIT_KHR;
                return out;
            }

            VkDescriptorType rtDescriptorType(ResourceType type)
            {
                switch (type)
                {
                case ResourceType::UniformBuffer: return VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
                case ResourceType::UniformBufferDynamic: return VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
                case ResourceType::StorageBuffer: return VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                case ResourceType::StorageBufferDynamic: return VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC;
                case ResourceType::SampledImage: return VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
                case ResourceType::Sampler: return VK_DESCRIPTOR_TYPE_SAMPLER;
                case ResourceType::CombinedImageSampler: return VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                case ResourceType::StorageImage: return VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
                case ResourceType::AccelerationStructure: return VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
                }
                return VK_DESCRIPTOR_TYPE_MAX_ENUM;
            }

            VkBuildAccelerationStructureFlagsKHR rtBuildFlags(AccelerationStructureBuildFlags flags)
            {
                VkBuildAccelerationStructureFlagsKHR out = 0;
                if (flags & (uint32_t)AccelerationStructureBuildFlagBits::AllowUpdate)
                    out |= VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;
                if (flags & (uint32_t)AccelerationStructureBuildFlagBits::AllowCompaction)
                    out |= VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR;
                if (flags & (uint32_t)AccelerationStructureBuildFlagBits::PreferFastTrace)
                    out |= VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
                if (flags & (uint32_t)AccelerationStructureBuildFlagBits::PreferFastBuild)
                    out |= VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR;
                if (flags & (uint32_t)AccelerationStructureBuildFlagBits::MinimizeMemory)
                    out |= VK_BUILD_ACCELERATION_STRUCTURE_LOW_MEMORY_BIT_KHR;
                // DynamicGeometry is an engine hint, not NV motion-blur AS.
                return out;
            }

            struct VulkanRTFunctions
            {
                PFN_vkGetBufferDeviceAddressKHR getBufferDeviceAddress = nullptr;
                PFN_vkCreateAccelerationStructureKHR createAccelerationStructure = nullptr;
                PFN_vkDestroyAccelerationStructureKHR destroyAccelerationStructure = nullptr;
                PFN_vkGetAccelerationStructureBuildSizesKHR getAccelerationStructureBuildSizes = nullptr;
                PFN_vkCmdBuildAccelerationStructuresKHR cmdBuildAccelerationStructures = nullptr;
                PFN_vkGetAccelerationStructureDeviceAddressKHR getAccelerationStructureDeviceAddress = nullptr;
                PFN_vkCmdWriteAccelerationStructuresPropertiesKHR cmdWriteAccelerationStructuresProperties = nullptr;
                PFN_vkCmdCopyAccelerationStructureKHR cmdCopyAccelerationStructure = nullptr;
                PFN_vkCreateRayTracingPipelinesKHR createRayTracingPipelines = nullptr;
                PFN_vkGetRayTracingShaderGroupHandlesKHR getRayTracingShaderGroupHandles = nullptr;
                PFN_vkCmdTraceRaysKHR cmdTraceRays = nullptr;
                PFN_vkCmdTraceRaysIndirectKHR cmdTraceRaysIndirect = nullptr;
                PFN_vkCreateDeferredOperationKHR createDeferredOperation = nullptr;
                PFN_vkDestroyDeferredOperationKHR destroyDeferredOperation = nullptr;
            };

            template <typename Function>
            bool loadDeviceFunction(VkDevice device, const char *name, Function &function)
            {
                function = reinterpret_cast<Function>(vkGetDeviceProcAddr(device, name));
                return function != nullptr;
            }

            class VulkanRayTracing;

            struct OwnedBuffer
            {
                VkBufferRHI *rhi = nullptr;
                VkDeviceAddress address = 0; // aligned logical start
                VkDeviceSize offset = 0;     // aligned start inside rhi->buffer
                VkDeviceSize size = 0;       // logical bytes, excluding alignment padding
                VkDeviceSize allocation_size = 0;
            };

            class VulkanAccelerationStructure final : public RHIAccelerationStructure
            {
            public:
                VulkanRayTracing *owner = nullptr;
                AccelerationStructureDesc description;
                std::vector<AccelerationStructureInstance> instances;
                OwnedBuffer storage;
                OwnedBuffer scratch;
                OwnedBuffer instance_buffer;
                VkAccelerationStructureKHR handle = VK_NULL_HANDLE;
                VkDeviceAddress address = 0;
                VkQueryPool compacted_size_query = VK_NULL_HANDLE;
                RHIBuildTicket active_ticket = 0;
                uint64_t size_bytes = 0;
                uint64_t queried_compacted_size = 0;
                uint64_t revision = 0;
                uint32_t built_instance_count = 0;
                bool is_ready = false;
                bool is_compacted = false;
                bool query_pending = false;

                AccelerationStructureType type() const override { return description.type; }
                const std::string &name() const override { return description.name; }
                bool ready() const override { return is_ready; }
                bool compacted() const override { return is_compacted; }
                uint64_t sizeBytes() const override { return size_bytes; }
                uint64_t compactedSizeBytes() const override { return is_compacted ? queried_compacted_size : 0; }
                uint64_t buildRevision() const override { return revision; }
                RHIBuffer *sharedVertexBuffer() const override { return description.vertex_buffer; }
                RHIBuffer *sharedIndexBuffer() const override { return description.index_buffer; }
                RHIBuffer *metadataBuffer() const override { return nullptr; }
                RHIBuffer *primitiveBuffer() const override { return nullptr; }
                RHIBuffer *instanceBuffer() const override { return instance_buffer.rhi; }
                void *nativeHandle() const override { return reinterpret_cast<void *>(handle); }
            };

            enum class SBTGroupKind : uint32_t
            {
                RayGeneration,
                Miss,
                Hit,
                Callable,
            };

            class VulkanRayTracingPipeline final : public RHIRayTracingPipeline
            {
            public:
                VulkanRayTracing *owner = nullptr;
                RayTracingPipelineDesc description;
                VkPipeline handle = VK_NULL_HANDLE;
                VkResourceLayoutRHI *layout = nullptr;
                std::vector<VkShaderModule> modules;
                std::vector<SBTGroupKind> group_kinds;
                std::vector<uint8_t> group_handles;

                const std::string &name() const override { return description.name; }
                bool hardware() const override { return handle != VK_NULL_HANDLE; }
                const RayTracingPipelineDesc &desc() const override { return description; }
                RHIResourceLayout *resourceLayout() const override { return layout; }
                RHIPipeline *portableComputePipeline() const override { return nullptr; }
                void *nativeHandle() const override { return reinterpret_cast<void *>(handle); }
            };

            class VulkanSBTPool;

            class VulkanShaderBindingTable final : public RHIShaderBindingTable
            {
            public:
                VulkanSBTPool *pool = nullptr;
                VulkanRayTracingPipeline *pipeline = nullptr;
                VkBufferRHI *storage = nullptr;
                VkDeviceAddress base_address = 0;
                uint64_t offsets[4] = {0, 0, 0, 0};
                uint32_t counts[4] = {0, 0, 0, 0};
                uint64_t record_stride = 0;
                uint32_t group_count = 0;

                RHIBuffer *buffer() const override { return storage; }
                uint64_t rayGenOffset() const override { return offsets[0]; }
                uint64_t missOffset() const override { return offsets[1]; }
                uint64_t hitOffset() const override { return offsets[2]; }
                uint64_t callableOffset() const override { return offsets[3]; }
                uint64_t stride() const override { return record_stride; }
                uint32_t groupCount() const override { return group_count; }
            };

            class VulkanSBTPool final : public RHIShaderBindingTablePool
            {
            public:
                VulkanRayTracing *owner = nullptr;
                VulkanRayTracingPipeline *pipeline = nullptr;
                OwnedBuffer storage;
                std::vector<std::unique_ptr<VulkanShaderBindingTable>> allocations;
                uint64_t record_stride = 0;
                uint32_t capacity_groups = 0;
                uint32_t used_groups = 0;

                RHIShaderBindingTable *allocate(uint32_t first_group, uint32_t group_count) override;
                void reset() override;
                uint32_t capacity() const override { return capacity_groups; }
            };

            struct BuildJob
            {
                RHIBuildTicket ticket = 0;
                VulkanAccelerationStructure *structure = nullptr;
                VkCommandBuffer command_buffer = VK_NULL_HANDLE;
                VkFence fence = VK_NULL_HANDLE;
                bool read_compacted_size = false;
                bool update = false;
            };

            struct RetiredAccelerationStructure
            {
                VkAccelerationStructureKHR handle = VK_NULL_HANDLE;
                OwnedBuffer storage;
            };

            struct PreparedBuild
            {
                VkAccelerationStructureBuildGeometryInfoKHR info{};
                VkAccelerationStructureGeometryKHR geometry{};
                VkAccelerationStructureBuildRangeInfoKHR range{};
                bool update = false;
                bool changed_handle = false;
                bool write_compacted_size = false;
            };

            struct OneShot
            {
                VkCommandBuffer command_buffer = VK_NULL_HANDLE;
                VkFence fence = VK_NULL_HANDLE;
            };

            class VulkanRayTracing final : public IRHIRayTracing
            {
            public:
                explicit VulkanRayTracing(VkDeviceRHI *device);
                ~VulkanRayTracing() override;

                const RayTracingCapabilities &capabilities() const override { return capabilities_; }
                const char *lastError() const override { return error_.c_str(); }

                RHIAccelerationStructure *CreateAccelerationStructure(const AccelerationStructureDesc &desc) override;
                void DestroyAccelerationStructure(RHIAccelerationStructure *as) override;
                bool BuildAccelStructure(RHICommandBuffer *cmd, RHIAccelerationStructure *as,
                                         AccelerationStructureBuildMode mode) override;
                RHIBuildTicket BuildAccelStructureAsync(RHIAccelerationStructure *as,
                                                        AccelerationStructureBuildMode mode) override;
                bool IsBuildComplete(RHIBuildTicket ticket) override;
                bool WaitForBuild(RHIBuildTicket ticket) override;
                bool CompactAccelStructure(RHICommandBuffer *cmd, RHIAccelerationStructure *as) override;
                bool UpdateTLAS(RHICommandBuffer *cmd, RHIAccelerationStructure *tlas,
                                const AccelerationStructureInstance *instances, uint32_t instance_count,
                                AccelerationStructureBuildMode mode) override;

                RHIRayTracingPipeline *CreateRayTracingPipeline(const RayTracingPipelineDesc &desc) override;
                void DestroyRayTracingPipeline(RHIRayTracingPipeline *pipeline) override;
                RHIShaderBindingTablePool *CreateShaderBindingTablePool(RHIRayTracingPipeline *pipeline,
                                                                       uint32_t capacity) override;
                void DestroyShaderBindingTablePool(RHIShaderBindingTablePool *pool) override;
                bool TraceRay(RHICommandBuffer *cmd, RHIRayTracingPipeline *pipeline,
                              RHIShaderBindingTable *sbt, const RayDispatchDesc &dispatch) override;
                bool RayQueue(RHICommandBuffer *cmd, RHIRayTracingPipeline *pipeline,
                              RHIShaderBindingTable *sbt, const RayDispatchDesc &dispatch) override;
                bool RayQuery(const RHIAccelerationStructure *tlas, const RT::Ray &ray, RT::Hit &hit) override;
                bool RayAny(const RHIAccelerationStructure *tlas, const RT::Ray &ray) override;

            private:
                friend class VulkanSBTPool;

                bool fail(const char *message);
                bool fail(const char *operation, VkResult result);
                bool requireHardware();
                void disable(const std::string &reason);
                void initialize();
                [[maybe_unused]] bool loadFunctions();

                bool ownsStructure(const VulkanAccelerationStructure *as) const;
                bool ownsPipeline(const VulkanRayTracingPipeline *pipeline) const;
                bool ownsPool(const VulkanSBTPool *pool) const;
                VkCommandBufferRHI *commandBuffer(RHICommandBuffer *cmd);
                VkDeviceAddress bufferAddress(VkBufferRHI *buffer);

                bool createBuffer(OwnedBuffer &out, uint64_t size, uint64_t alignment,
                                  VkBufferUsageFlags usage, BufferUsageFlags rhi_usage,
                                  MemoryUsage memory_usage, const std::string &name);
                void destroyBuffer(OwnedBuffer &buffer);
                bool flushBuffer(const OwnedBuffer &buffer);
                bool uploadBuffer(const OwnedBuffer &buffer, const void *data, uint64_t size);
                bool waitIdle();
                bool reclaimRetired(bool force = false);

                bool validateBLAS(const AccelerationStructureDesc &desc,
                                  VkDeviceAddress *vertex_address = nullptr,
                                  VkDeviceAddress *index_address = nullptr);
                bool validateInstances(const std::vector<AccelerationStructureInstance> &instances,
                                       bool require_ready);
                bool ensureInstanceBuffer(VulkanAccelerationStructure *as);
                bool packInstances(const std::vector<AccelerationStructureInstance> &instances,
                                   std::vector<VkAccelerationStructureInstanceKHR> &packed,
                                   bool require_ready);
                bool uploadInstances(VulkanAccelerationStructure *as);
                void markDependentsNotReady(const VulkanAccelerationStructure *blas);

                bool createAccelerationStorage(VulkanAccelerationStructure *as, uint64_t size,
                                               OwnedBuffer &storage, VkAccelerationStructureKHR &handle,
                                               VkDeviceAddress &address);
                void releaseAccelerationStorage(VkAccelerationStructureKHR handle, OwnedBuffer &storage);
                void retireAccelerationStorage(VkAccelerationStructureKHR handle, OwnedBuffer &storage);
                bool prepareBuild(VulkanAccelerationStructure *as, AccelerationStructureBuildMode mode,
                                  PreparedBuild &prepared);
                void recordBuild(VkCommandBuffer cmd, VulkanAccelerationStructure *as,
                                 const PreparedBuild &prepared);
                void commitBuildState(VulkanAccelerationStructure *as, const PreparedBuild &prepared);
                void invalidateFailedBuild(VulkanAccelerationStructure *as, const PreparedBuild &prepared);
                bool readCompactedSize(VulkanAccelerationStructure *as);
                bool waitForStructure(VulkanAccelerationStructure *as);

                bool beginOneShot(OneShot &one_shot);
                bool submitOneShot(OneShot &one_shot);
                void destroyOneShot(OneShot &one_shot);
                void destroyBuildJob(BuildJob &job, bool wait_on_error);
                RHIBuildTicket allocateTicket() const;

                bool createPipelineLayout(VulkanRayTracingPipeline *pipeline);
                void destroyPipelineLayout(VkResourceLayoutRHI *layout);
                bool recordTrace(RHICommandBuffer *cmd, RHIRayTracingPipeline *pipeline,
                                 RHIShaderBindingTable *sbt, const RayDispatchDesc &dispatch,
                                 bool indirect);
                bool destroyPool(VulkanSBTPool *pool, bool force = false);
                void destroyStructure(VulkanAccelerationStructure *as, bool force);

                VkDeviceRHI *device_ = nullptr;
                VkDevice native_device_ = VK_NULL_HANDLE;
                VmaAllocator allocator_ = nullptr;
                VulkanRTFunctions vk_{};
                RayTracingCapabilities capabilities_{};
                VkPhysicalDeviceAccelerationStructurePropertiesKHR as_properties_{};
                VkPhysicalDeviceRayTracingPipelinePropertiesKHR rt_properties_{};
                VkCommandPool build_command_pool_ = VK_NULL_HANDLE;
                uint64_t sbt_record_stride_ = 0;
                uint32_t max_ray_dispatch_invocation_count_ = 0;
                std::string disabled_reason_;
                std::string error_;

                std::vector<VulkanAccelerationStructure *> structures_;
                std::vector<VulkanRayTracingPipeline *> pipelines_;
                std::vector<VulkanSBTPool *> pools_;
                std::unordered_map<RHIBuildTicket, std::unique_ptr<BuildJob>> build_jobs_;
                std::vector<RetiredAccelerationStructure> retired_structures_;
                RHIBuildTicket next_ticket_ = 1;
            };

            VulkanRayTracing::VulkanRayTracing(VkDeviceRHI *device) : device_(device)
            {
                initialize();
            }

            bool VulkanRayTracing::fail(const char *message)
            {
                error_ = message ? message : "unknown Vulkan ray tracing error";
                return false;
            }

            bool VulkanRayTracing::fail(const char *operation, VkResult result)
            {
                error_ = std::string(operation ? operation : "Vulkan RT operation") +
                         " failed with VkResult " + std::to_string(static_cast<int>(result));
                return false;
            }

            void VulkanRayTracing::disable(const std::string &reason)
            {
                capabilities_ = RayTracingCapabilities{};
                disabled_reason_ = reason;
                error_ = reason;
            }

            bool VulkanRayTracing::requireHardware()
            {
                if (capabilities_.hardware_ray_tracing) return true;
                return fail(disabled_reason_.empty()
                                ? "native Vulkan ray tracing is unavailable on this logical device"
                                : disabled_reason_.c_str());
            }

            bool VulkanRayTracing::loadFunctions()
            {
                bool ok = true;
#define GENESIS_LOAD_VK_RT(member, name) \
                ok = loadDeviceFunction(native_device_, name, vk_.member) && ok
                GENESIS_LOAD_VK_RT(getBufferDeviceAddress, "vkGetBufferDeviceAddressKHR");
                GENESIS_LOAD_VK_RT(createAccelerationStructure, "vkCreateAccelerationStructureKHR");
                GENESIS_LOAD_VK_RT(destroyAccelerationStructure, "vkDestroyAccelerationStructureKHR");
                GENESIS_LOAD_VK_RT(getAccelerationStructureBuildSizes, "vkGetAccelerationStructureBuildSizesKHR");
                GENESIS_LOAD_VK_RT(cmdBuildAccelerationStructures, "vkCmdBuildAccelerationStructuresKHR");
                GENESIS_LOAD_VK_RT(getAccelerationStructureDeviceAddress, "vkGetAccelerationStructureDeviceAddressKHR");
                GENESIS_LOAD_VK_RT(cmdWriteAccelerationStructuresProperties, "vkCmdWriteAccelerationStructuresPropertiesKHR");
                GENESIS_LOAD_VK_RT(cmdCopyAccelerationStructure, "vkCmdCopyAccelerationStructureKHR");
                GENESIS_LOAD_VK_RT(createRayTracingPipelines, "vkCreateRayTracingPipelinesKHR");
                GENESIS_LOAD_VK_RT(getRayTracingShaderGroupHandles, "vkGetRayTracingShaderGroupHandlesKHR");
                GENESIS_LOAD_VK_RT(cmdTraceRays, "vkCmdTraceRaysKHR");
                GENESIS_LOAD_VK_RT(createDeferredOperation, "vkCreateDeferredOperationKHR");
                GENESIS_LOAD_VK_RT(destroyDeferredOperation, "vkDestroyDeferredOperationKHR");
#undef GENESIS_LOAD_VK_RT
                return ok;
            }

            void VulkanRayTracing::initialize()
            {
                if (!device_)
                {
                    disable("createVulkanRayTracing received a null VkDeviceRHI");
                    return;
                }

                native_device_ = device_->device();
                allocator_ = rtVmaAllocator(device_->vmaAllocator());
                if (!native_device_ || !device_->physicalDevice() || !device_->graphicsQueue() ||
                    !allocator_ || !device_->transientCommandPool())
                {
                    disable("VkDeviceRHI is not initialized with native device, queue, command pool and VMA handles");
                    return;
                }

#if !GENESIS_VULKAN_RT_DEVICE_ENABLED
                disable("native Vulkan RT is not enabled on VkDeviceRHI: the logical device/VM allocator enablement "
                        "contract is false (GENESIS_VULKAN_RT_DEVICE_ENABLED=0); hardware will not be inferred from "
                        "physical-device support");
                return;
#else
                uint32_t extension_count = 0;
                VkResult result = vkEnumerateDeviceExtensionProperties(device_->physicalDevice(), nullptr,
                                                                       &extension_count, nullptr);
                if (result != VK_SUCCESS)
                {
                    fail("vkEnumerateDeviceExtensionProperties(count)", result);
                    disabled_reason_ = error_;
                    capabilities_ = RayTracingCapabilities{};
                    return;
                }
                std::vector<VkExtensionProperties> extensions(extension_count);
                if (extension_count)
                {
                    result = vkEnumerateDeviceExtensionProperties(device_->physicalDevice(), nullptr,
                                                                  &extension_count, extensions.data());
                    if (result != VK_SUCCESS)
                    {
                        fail("vkEnumerateDeviceExtensionProperties(list)", result);
                        disabled_reason_ = error_;
                        return;
                    }
                    extensions.resize(extension_count);
                }
                std::unordered_set<std::string> extension_names;
                for (const auto &extension : extensions) extension_names.insert(extension.extensionName);
                const char *required_extensions[] = {
                    VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,
                    VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME,
                    VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME,
                    VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME,
                    VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME,
                    VK_KHR_SPIRV_1_4_EXTENSION_NAME,
                    VK_KHR_SHADER_FLOAT_CONTROLS_EXTENSION_NAME,
                };
                for (const char *required : required_extensions)
                {
                    if (extension_names.find(required) == extension_names.end())
                    {
                        disable(std::string("required Vulkan RT device extension is not enabled/available: ") + required);
                        return;
                    }
                }

                VkPhysicalDeviceBufferDeviceAddressFeaturesKHR address_features{};
                address_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES_KHR;
                VkPhysicalDeviceAccelerationStructureFeaturesKHR as_features{};
                as_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
                as_features.pNext = &address_features;
                VkPhysicalDeviceRayTracingPipelineFeaturesKHR rt_features{};
                rt_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR;
                rt_features.pNext = &as_features;
                VkPhysicalDeviceFeatures2 features{};
                features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
                features.pNext = &rt_features;
                vkGetPhysicalDeviceFeatures2(device_->physicalDevice(), &features);
                if (!address_features.bufferDeviceAddress || !as_features.accelerationStructure ||
                    !rt_features.rayTracingPipeline)
                {
                    disable("required bufferDeviceAddress, accelerationStructure or rayTracingPipeline feature is unsupported");
                    return;
                }

                as_properties_.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR;
                rt_properties_.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_PROPERTIES_KHR;
                rt_properties_.pNext = &as_properties_;
                VkPhysicalDeviceProperties2 properties{};
                properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
                properties.pNext = &rt_properties_;
                vkGetPhysicalDeviceProperties2(device_->physicalDevice(), &properties);
                if (!rt_properties_.shaderGroupHandleSize ||
                    !isPowerOfTwo(rt_properties_.shaderGroupHandleAlignment) ||
                    !isPowerOfTwo(rt_properties_.shaderGroupBaseAlignment) ||
                    !isPowerOfTwo(as_properties_.minAccelerationStructureScratchOffsetAlignment) ||
                    !rt_properties_.maxRayRecursionDepth ||
                    !rt_properties_.maxRayDispatchInvocationCount)
                {
                    disable("invalid Vulkan RT alignment, recursion or dispatch properties");
                    return;
                }
                const uint64_t record_alignment = std::max<uint64_t>(rt_properties_.shaderGroupHandleAlignment,
                                                                     rt_properties_.shaderGroupBaseAlignment);
                if (!checkedAlignUp(rt_properties_.shaderGroupHandleSize, record_alignment, sbt_record_stride_) ||
                    sbt_record_stride_ > rt_properties_.maxShaderGroupStride)
                {
                    disable("Vulkan RT shader group stride overflows or exceeds maxShaderGroupStride");
                    return;
                }

                uint32_t queue_family_count = 0;
                vkGetPhysicalDeviceQueueFamilyProperties(device_->physicalDevice(), &queue_family_count, nullptr);
                std::vector<VkQueueFamilyProperties> queue_families(queue_family_count);
                if (queue_family_count)
                    vkGetPhysicalDeviceQueueFamilyProperties(device_->physicalDevice(), &queue_family_count,
                                                             queue_families.data());
                if (device_->graphicsQueueFamily() >= queue_families.size() ||
                    !(queue_families[device_->graphicsQueueFamily()].queueFlags & VK_QUEUE_COMPUTE_BIT))
                {
                    disable("VkDeviceRHI graphics queue family cannot execute acceleration-structure builds");
                    return;
                }

                if (!loadFunctions())
                {
                    disable("one or more required Vulkan KHR RT/deferred-host/BDA entry points are not loaded; "
                            "the extensions/features must be enabled on the logical device");
                    return;
                }
                if (rt_features.rayTracingPipelineTraceRaysIndirect)
                {
                    loadDeviceFunction(native_device_, "vkCmdTraceRaysIndirectKHR", vk_.cmdTraceRaysIndirect);
                }

                VkCommandPoolCreateInfo pool_info{};
                pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
                pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
                pool_info.queueFamilyIndex = device_->graphicsQueueFamily();
                result = vkCreateCommandPool(native_device_, &pool_info, nullptr, &build_command_pool_);
                if (result != VK_SUCCESS)
                {
                    fail("vkCreateCommandPool(Vulkan RT builds)", result);
                    disabled_reason_ = error_;
                    return;
                }

                capabilities_.hardware_ray_tracing = true;
                capabilities_.software_fallback = false;
                capabilities_.acceleration_structures = true;
                capabilities_.inline_ray_query = device_->nativeInlineQueryEnabled();
                capabilities_.ray_query = capabilities_.inline_ray_query;
                capabilities_.trace_rays = true;
                capabilities_.ray_queue = rt_features.rayTracingPipelineTraceRaysIndirect &&
                                          vk_.cmdTraceRaysIndirect != nullptr;
                capabilities_.portable_compute_dispatch = false;
                capabilities_.async_build = true;
                capabilities_.compaction = true;
                capabilities_.incremental_update = true;
                capabilities_.opacity_micromaps = false; // deliberately not implemented
                capabilities_.shader_execution_reordering = false; // deliberately not implemented
                capabilities_.cluster_acceleration_structures = false;
                capabilities_.dedicated_compute_queue = false;
                capabilities_.max_recursion_depth = rt_properties_.maxRayRecursionDepth;
                capabilities_.shader_group_handle_size = rt_properties_.shaderGroupHandleSize;
                capabilities_.shader_group_alignment = rt_properties_.shaderGroupBaseAlignment;
                capabilities_.min_scratch_offset_alignment = as_properties_.minAccelerationStructureScratchOffsetAlignment;
                max_ray_dispatch_invocation_count_ = rt_properties_.maxRayDispatchInvocationCount;
                disabled_reason_.clear();
                error_.clear();
#endif
            }

            bool VulkanRayTracing::ownsStructure(const VulkanAccelerationStructure *as) const
            {
                return as && std::find(structures_.begin(), structures_.end(), as) != structures_.end();
            }

            bool VulkanRayTracing::ownsPipeline(const VulkanRayTracingPipeline *pipeline) const
            {
                return pipeline && std::find(pipelines_.begin(), pipelines_.end(), pipeline) != pipelines_.end();
            }

            bool VulkanRayTracing::ownsPool(const VulkanSBTPool *pool) const
            {
                return pool && std::find(pools_.begin(), pools_.end(), pool) != pools_.end();
            }

            VkCommandBufferRHI *VulkanRayTracing::commandBuffer(RHICommandBuffer *cmd)
            {
                auto *vk_cmd = static_cast<VkCommandBufferRHI *>(cmd);
                if (!vk_cmd || !vk_cmd->cmd || vk_cmd->device != device_)
                {
                    fail("Vulkan RT requires a VkCommandBufferRHI belonging to the same device");
                    return nullptr;
                }
                if (vk_cmd->inside_pass)
                {
                    fail("Vulkan RT build/trace commands cannot be recorded inside a render pass");
                    return nullptr;
                }
                return vk_cmd;
            }

            VkDeviceAddress VulkanRayTracing::bufferAddress(VkBufferRHI *buffer)
            {
                if (!buffer || !buffer->buffer || !vk_.getBufferDeviceAddress)
                {
                    fail("cannot obtain a Vulkan buffer device address from an invalid buffer");
                    return 0;
                }
                VkBufferDeviceAddressInfo info{};
                info.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
                info.buffer = buffer->buffer;
                const VkDeviceAddress address = vk_.getBufferDeviceAddress(native_device_, &info);
                if (!address) fail("vkGetBufferDeviceAddressKHR returned a null address (check enabled BDA usage/feature)");
                return address;
            }

            bool VulkanRayTracing::createBuffer(OwnedBuffer &out, uint64_t size, uint64_t alignment,
                                                VkBufferUsageFlags usage, BufferUsageFlags rhi_usage,
                                                MemoryUsage memory_usage, const std::string &name)
            {
                if (!size || !isPowerOfTwo(alignment)) return fail("invalid native Vulkan RT buffer size/alignment");
                uint64_t allocation_size = 0;
                if (!checkedAdd(size, alignment - 1, allocation_size) ||
                    allocation_size > std::numeric_limits<VkDeviceSize>::max())
                {
                    return fail("native Vulkan RT buffer allocation size overflow");
                }

                VkBufferCreateInfo buffer_info{};
                buffer_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
                buffer_info.size = static_cast<VkDeviceSize>(allocation_size);
                buffer_info.usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
                buffer_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

                VmaAllocationCreateInfo allocation_info{};
                switch (memory_usage)
                {
                case MemoryUsage::GpuOnly:
                    allocation_info.usage = VMA_MEMORY_USAGE_GPU_ONLY;
                    break;
                case MemoryUsage::CpuToGpu:
                    allocation_info.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
                    allocation_info.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;
                    break;
                case MemoryUsage::GpuToCpu:
                    allocation_info.usage = VMA_MEMORY_USAGE_GPU_TO_CPU;
                    allocation_info.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;
                    break;
                }

                std::unique_ptr<VkBufferRHI> buffer(new (std::nothrow) VkBufferRHI());
                if (!buffer) return fail("out of memory allocating VkBufferRHI metadata");
                VmaAllocation allocation = VK_NULL_HANDLE;
                VmaAllocationInfo allocation_details{};
                const VkResult result = vmaCreateBuffer(allocator_, &buffer_info, &allocation_info,
                                                        &buffer->buffer, &allocation, &allocation_details);
                buffer->allocation = allocation;
                if (result != VK_SUCCESS) return fail(("vmaCreateBuffer(" + name + ")").c_str(), result);
                buffer->mapped = allocation_details.pMappedData;
                buffer->persistently_mapped = buffer->mapped != nullptr;
                if (memory_usage != MemoryUsage::GpuOnly && !buffer->mapped)
                {
                    vmaDestroyBuffer(allocator_, buffer->buffer, allocation);
                    return fail("VMA did not return persistent storage for a host-visible Vulkan RT buffer");
                }

                const VkDeviceAddress base_address = bufferAddress(buffer.get());
                if (!base_address)
                {
                    vmaDestroyBuffer(allocator_, buffer->buffer, allocation);
                    return false;
                }
                uint64_t aligned_address = 0;
                if (!checkedAlignUp(base_address, alignment, aligned_address))
                {
                    vmaDestroyBuffer(allocator_, buffer->buffer, allocation);
                    return fail("Vulkan RT buffer device address alignment overflow");
                }
                const uint64_t offset = aligned_address - base_address;
                if (offset > allocation_size || size > allocation_size - offset)
                {
                    vmaDestroyBuffer(allocator_, buffer->buffer, allocation);
                    return fail("Vulkan RT buffer alignment padding exceeds its allocation");
                }

                buffer->desc_.size = allocation_size;
                buffer->desc_.usage = rhi_usage;
                buffer->desc_.memory_usage = memory_usage;
                buffer->desc_.name = name;
                out.rhi = buffer.release();
                out.address = aligned_address;
                out.offset = offset;
                out.size = size;
                out.allocation_size = allocation_size;
                return true;
            }

            void VulkanRayTracing::destroyBuffer(OwnedBuffer &buffer)
            {
                if (buffer.rhi && allocator_)
                    vmaDestroyBuffer(allocator_, buffer.rhi->buffer, rtVmaAllocation(buffer.rhi->allocation));
                delete buffer.rhi;
                buffer = OwnedBuffer{};
            }

            bool VulkanRayTracing::flushBuffer(const OwnedBuffer &buffer)
            {
                if (!buffer.rhi || !buffer.rhi->mapped)
                    return fail("attempted to flush a non-host-visible Vulkan RT buffer");
                const VkResult result = vmaFlushAllocation(allocator_, rtVmaAllocation(buffer.rhi->allocation),
                                                           0, VK_WHOLE_SIZE);
                return result == VK_SUCCESS || fail("vmaFlushAllocation(Vulkan RT)", result);
            }

            bool VulkanRayTracing::uploadBuffer(const OwnedBuffer &buffer, const void *data, uint64_t size)
            {
                if (!data || size > buffer.size || !buffer.rhi || !buffer.rhi->mapped ||
                    buffer.offset > std::numeric_limits<size_t>::max() ||
                    size > std::numeric_limits<size_t>::max())
                {
                    return fail("invalid Vulkan RT host buffer upload range");
                }
                std::memcpy(static_cast<uint8_t *>(buffer.rhi->mapped) + static_cast<size_t>(buffer.offset),
                            data, static_cast<size_t>(size));
                return flushBuffer(buffer);
            }

            bool VulkanRayTracing::waitIdle()
            {
                if (!native_device_) return true;
                const VkResult result = vkDeviceWaitIdle(native_device_);
                return result == VK_SUCCESS || fail("vkDeviceWaitIdle(Vulkan RT lifetime)", result);
            }

            bool VulkanRayTracing::reclaimRetired(bool force)
            {
                if (retired_structures_.empty()) return true;
                const bool idle = waitIdle();
                if (!idle && !force) return false;
                for (auto &retired : retired_structures_)
                {
                    if (retired.handle && vk_.destroyAccelerationStructure)
                        vk_.destroyAccelerationStructure(native_device_, retired.handle, nullptr);
                    destroyBuffer(retired.storage);
                }
                retired_structures_.clear();
                return idle;
            }

            bool VulkanRayTracing::validateBLAS(const AccelerationStructureDesc &desc,
                                                VkDeviceAddress *vertex_address,
                                                VkDeviceAddress *index_address)
            {
                auto *vertices = static_cast<VkBufferRHI *>(desc.vertex_buffer);
                auto *indices = static_cast<VkBufferRHI *>(desc.index_buffer);
                if (!vertices || !indices || !vertices->buffer || !indices->buffer ||
                    !desc.vertex_count || !desc.index_count || desc.index_count % 3 != 0 ||
                    desc.vertex_stride < sizeof(float) * 3 || desc.vertex_stride % sizeof(float) != 0 ||
                    desc.position_format != VertexFormat::Float3)
                {
                    return fail("native BLAS requires Float3 positions, non-empty triangle indices and a 4-byte vertex stride");
                }
                const BufferUsageFlags input_flag = (uint32_t)BufferUsageFlagBits::AccelerationStructureInput;
                if (!(vertices->desc_.usage & input_flag) || !(indices->desc_.usage & input_flag))
                {
                    return fail("shared BLAS vertex/index buffers must declare AccelerationStructureInput usage");
                }
                const uint64_t primitive_count = desc.index_count / 3;
                if (primitive_count > as_properties_.maxPrimitiveCount)
                    return fail("BLAS primitive count exceeds the Vulkan device limit");

                uint64_t vertex_span = 0;
                uint64_t vertex_end = 0;
                if (!checkedMul(static_cast<uint64_t>(desc.vertex_count - 1), desc.vertex_stride, vertex_span) ||
                    !checkedAdd(vertex_span, sizeof(float) * 3, vertex_span) ||
                    !checkedAdd(desc.vertex_offset, vertex_span, vertex_end) ||
                    vertex_end > vertices->desc_.size)
                {
                    return fail("shared BLAS vertex range overflows or exceeds its buffer");
                }
                const uint64_t index_size = desc.index_type == IndexType::UInt32 ? sizeof(uint32_t) : sizeof(uint16_t);
                uint64_t index_bytes = 0;
                uint64_t index_end = 0;
                if ((desc.index_type != IndexType::UInt16 && desc.index_type != IndexType::UInt32) ||
                    desc.vertex_offset % sizeof(float) != 0 || desc.index_offset % index_size != 0 ||
                    !checkedMul(desc.index_count, index_size, index_bytes) ||
                    !checkedAdd(desc.index_offset, index_bytes, index_end) || index_end > indices->desc_.size)
                {
                    return fail("shared BLAS index range/alignment is invalid or exceeds its buffer");
                }

                const VkDeviceAddress vertex_base = bufferAddress(vertices);
                if (!vertex_base) return false;
                const VkDeviceAddress index_base = bufferAddress(indices);
                if (!index_base) return false;
                uint64_t adjusted_vertex = 0;
                uint64_t adjusted_index = 0;
                if (!checkedAdd(vertex_base, desc.vertex_offset, adjusted_vertex) ||
                    !checkedAdd(index_base, desc.index_offset, adjusted_index))
                {
                    return fail("shared BLAS device address overflow");
                }
                if (adjusted_vertex % sizeof(float) != 0 || adjusted_index % index_size != 0)
                    return fail("shared BLAS absolute vertex/index device addresses are misaligned");
                if (vertex_address) *vertex_address = adjusted_vertex;
                if (index_address) *index_address = adjusted_index;
                return true;
            }

            bool VulkanRayTracing::validateInstances(const std::vector<AccelerationStructureInstance> &instances,
                                                     bool require_ready)
            {
                if (instances.empty() || instances.size() > as_properties_.maxInstanceCount)
                    return fail("native TLAS instance count is zero or exceeds the Vulkan device limit");
                for (const auto &instance : instances)
                {
                    auto *blas = static_cast<VulkanAccelerationStructure *>(instance.blas);
                    if (!ownsStructure(blas) || blas->type() != AccelerationStructureType::BottomLevel)
                        return fail("TLAS instance references a foreign, null or non-BLAS acceleration structure");
                    if (instance.instance_id > kMaxUint24 || instance.mask > 0xffu || instance.flags > 0xffu)
                        return fail("TLAS instance id/mask/flags exceed Vulkan's 24/8/8-bit fields");
                    if (require_ready && blas->active_ticket && !waitForStructure(blas)) return false;
                    if (require_ready && (!blas->is_ready || !blas->handle || !blas->address))
                        return fail("TLAS references an unbuilt BLAS or a BLAS with an active failed build");
                }
                return true;
            }

            bool VulkanRayTracing::packInstances(const std::vector<AccelerationStructureInstance> &instances,
                                                 std::vector<VkAccelerationStructureInstanceKHR> &packed,
                                                 bool require_ready)
            {
                if (!validateInstances(instances, require_ready)) return false;
                packed.resize(instances.size());
                std::memset(packed.data(), 0, packed.size() * sizeof(VkAccelerationStructureInstanceKHR));
                for (size_t i = 0; i < instances.size(); ++i)
                {
                    const auto &source = instances[i];
                    const auto *blas = static_cast<const VulkanAccelerationStructure *>(source.blas);
                    VkAccelerationStructureInstanceKHR &destination = packed[i];
                    static_assert(sizeof(destination.transform.matrix) == sizeof(source.transform),
                                  "RHI and Vulkan instance transforms must both be 3x4 floats");
                    std::memcpy(destination.transform.matrix, source.transform, sizeof(source.transform));
                    destination.instanceCustomIndex = source.instance_id;
                    destination.mask = source.mask;
                    destination.instanceShaderBindingTableRecordOffset = 0;
                    destination.flags = source.flags;
                    destination.accelerationStructureReference = blas ? blas->address : 0;
                    // user_data is CPU-reference metadata and has no Vulkan instance field.
                }
                return true;
            }

            bool VulkanRayTracing::ensureInstanceBuffer(VulkanAccelerationStructure *as)
            {
                if (!as || as->type() != AccelerationStructureType::TopLevel)
                    return fail("instance buffers are only valid for a native TLAS");
                uint64_t bytes = 0;
                if (!checkedMul(as->instances.size(), sizeof(VkAccelerationStructureInstanceKHR), bytes) || !bytes)
                    return fail("native TLAS instance buffer size overflow");
                if (as->instance_buffer.rhi && as->instance_buffer.size >= bytes) return true;

                OwnedBuffer replacement;
                const BufferUsageFlags rhi_usage = (uint32_t)BufferUsageFlagBits::Storage |
                                                   (uint32_t)BufferUsageFlagBits::AccelerationStructureInput |
                                                   (uint32_t)BufferUsageFlagBits::TransferDst;
                if (!createBuffer(replacement, bytes, 16,
                                  VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
                                      VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                  rhi_usage, MemoryUsage::CpuToGpu, as->name() + ".instances"))
                {
                    return false;
                }
                // A previously recorded external command may still read the old buffer.
                if (!waitIdle())
                {
                    destroyBuffer(replacement);
                    return false;
                }
                destroyBuffer(as->instance_buffer);
                as->instance_buffer = replacement;
                return true;
            }

            bool VulkanRayTracing::uploadInstances(VulkanAccelerationStructure *as)
            {
                if (!ensureInstanceBuffer(as)) return false;
                std::vector<VkAccelerationStructureInstanceKHR> packed;
                if (!packInstances(as->instances, packed, true)) return false;
                return uploadBuffer(as->instance_buffer, packed.data(),
                                    packed.size() * sizeof(VkAccelerationStructureInstanceKHR));
            }

            void VulkanRayTracing::markDependentsNotReady(const VulkanAccelerationStructure *blas)
            {
                if (!blas || blas->type() != AccelerationStructureType::BottomLevel) return;
                for (auto *candidate : structures_)
                {
                    if (!candidate || candidate->type() != AccelerationStructureType::TopLevel) continue;
                    const auto found = std::find_if(candidate->instances.begin(), candidate->instances.end(),
                                                    [blas](const AccelerationStructureInstance &instance)
                                                    { return instance.blas == blas; });
                    if (found != candidate->instances.end()) candidate->is_ready = false;
                }
            }

            bool VulkanRayTracing::createAccelerationStorage(VulkanAccelerationStructure *as, uint64_t size,
                                                             OwnedBuffer &storage,
                                                             VkAccelerationStructureKHR &handle,
                                                             VkDeviceAddress &address)
            {
                if (!as || !size) return fail("cannot create zero-sized Vulkan acceleration-structure storage");
                const BufferUsageFlags rhi_usage = (uint32_t)BufferUsageFlagBits::AccelerationStructureStorage;
                if (!createBuffer(storage, size, kAccelerationStructureOffsetAlignment,
                                  VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR,
                                  rhi_usage, MemoryUsage::GpuOnly, as->name() + ".as_storage"))
                {
                    return false;
                }
                VkAccelerationStructureCreateInfoKHR create_info{};
                create_info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
                if (storage.offset % kAccelerationStructureOffsetAlignment != 0)
                {
                    destroyBuffer(storage);
                    return fail("Vulkan AS storage buffer offset is not 256-byte aligned");
                }
                create_info.buffer = storage.rhi->buffer;
                create_info.offset = storage.offset;
                create_info.size = size;
                create_info.type = as->type() == AccelerationStructureType::BottomLevel
                                       ? VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR
                                       : VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
                const VkResult result = vk_.createAccelerationStructure(native_device_, &create_info, nullptr, &handle);
                if (result != VK_SUCCESS)
                {
                    destroyBuffer(storage);
                    return fail("vkCreateAccelerationStructureKHR", result);
                }
                VkAccelerationStructureDeviceAddressInfoKHR address_info{};
                address_info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
                address_info.accelerationStructure = handle;
                address = vk_.getAccelerationStructureDeviceAddress(native_device_, &address_info);
                if (!address)
                {
                    vk_.destroyAccelerationStructure(native_device_, handle, nullptr);
                    handle = VK_NULL_HANDLE;
                    destroyBuffer(storage);
                    return fail("vkGetAccelerationStructureDeviceAddressKHR returned zero");
                }
                return true;
            }

            void VulkanRayTracing::releaseAccelerationStorage(VkAccelerationStructureKHR handle,
                                                              OwnedBuffer &storage)
            {
                if (handle && vk_.destroyAccelerationStructure)
                    vk_.destroyAccelerationStructure(native_device_, handle, nullptr);
                destroyBuffer(storage);
            }

            void VulkanRayTracing::retireAccelerationStorage(VkAccelerationStructureKHR handle,
                                                             OwnedBuffer &storage)
            {
                if (!handle && !storage.rhi) return;
                retired_structures_.push_back(RetiredAccelerationStructure{handle, storage});
                storage = OwnedBuffer{};
            }

            bool VulkanRayTracing::prepareBuild(VulkanAccelerationStructure *as,
                                                AccelerationStructureBuildMode mode,
                                                PreparedBuild &prepared)
            {
                if (!ownsStructure(as)) return fail("BuildAccelStructure received a foreign acceleration structure");
                if (mode != AccelerationStructureBuildMode::Build &&
                    mode != AccelerationStructureBuildMode::Update &&
                    mode != AccelerationStructureBuildMode::Refit)
                {
                    return fail("invalid acceleration-structure build mode");
                }
                if (!waitForStructure(as)) return false;

                bool update = mode != AccelerationStructureBuildMode::Build && as->is_ready;
                if (update && !(as->description.flags & (uint32_t)AccelerationStructureBuildFlagBits::AllowUpdate))
                    return fail("AS update/refit requested without AllowUpdate");
                if (!as->is_ready) update = false;
                if (update && (!as->handle || !as->storage.rhi))
                    return fail("AS update/refit has no previously built native handle");

                VkDeviceAddress vertex_address = 0;
                VkDeviceAddress index_address = 0;
                uint32_t primitive_count = 0;
                prepared.geometry.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
                if (as->type() == AccelerationStructureType::BottomLevel)
                {
                    if (!validateBLAS(as->description, &vertex_address, &index_address)) return false;
                    prepared.geometry.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
                    prepared.geometry.flags = as->description.opaque ? VK_GEOMETRY_OPAQUE_BIT_KHR : 0;
                    auto &triangles = prepared.geometry.geometry.triangles;
                    triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
                    triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
                    triangles.vertexData.deviceAddress = vertex_address;
                    triangles.vertexStride = as->description.vertex_stride;
                    triangles.maxVertex = as->description.vertex_count - 1;
                    triangles.indexType = as->description.index_type == IndexType::UInt32
                                              ? VK_INDEX_TYPE_UINT32
                                              : VK_INDEX_TYPE_UINT16;
                    triangles.indexData.deviceAddress = index_address;
                    primitive_count = as->description.index_count / 3;
                }
                else if (as->type() == AccelerationStructureType::TopLevel)
                {
                    if (!uploadInstances(as)) return false;
                    if (update && as->built_instance_count != as->instances.size())
                        return fail("changing TLAS instance count requires Build mode, not Update/Refit");
                    prepared.geometry.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
                    auto &instances = prepared.geometry.geometry.instances;
                    instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
                    instances.arrayOfPointers = VK_FALSE;
                    instances.data.deviceAddress = as->instance_buffer.address;
                    primitive_count = static_cast<uint32_t>(as->instances.size());
                }
                else
                {
                    return fail("cluster acceleration structures are not supported by this Vulkan RT implementation");
                }

                prepared.info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
                prepared.info.type = as->type() == AccelerationStructureType::BottomLevel
                                         ? VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR
                                         : VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
                prepared.info.flags = rtBuildFlags(as->description.flags);
                prepared.info.mode = update ? VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR
                                            : VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
                prepared.info.srcAccelerationStructure = update ? as->handle : VK_NULL_HANDLE;
                prepared.info.dstAccelerationStructure = as->handle;
                prepared.info.geometryCount = 1;
                prepared.info.pGeometries = &prepared.geometry;
                prepared.range.primitiveCount = primitive_count;

                VkAccelerationStructureBuildSizesInfoKHR sizes{};
                sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
                vk_.getAccelerationStructureBuildSizes(native_device_,
                                                       VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
                                                       &prepared.info, &primitive_count, &sizes);
                if (!sizes.accelerationStructureSize)
                    return fail("vkGetAccelerationStructureBuildSizesKHR returned zero AS storage size");
                const uint64_t scratch_size = update ? sizes.updateScratchSize : sizes.buildScratchSize;
                if (!scratch_size) return fail("Vulkan returned zero AS build scratch size");

                const bool need_storage = !as->handle || !as->storage.rhi ||
                                          as->storage.size < sizes.accelerationStructureSize ||
                                          (!update && as->is_compacted);
                if (need_storage)
                {
                    if (update) return fail("AS update requires larger storage; use a full Build");
                    OwnedBuffer new_storage;
                    VkAccelerationStructureKHR new_handle = VK_NULL_HANDLE;
                    VkDeviceAddress new_address = 0;
                    if (!createAccelerationStorage(as, sizes.accelerationStructureSize, new_storage,
                                                   new_handle, new_address))
                    {
                        return false;
                    }
                    if (!reclaimRetired())
                    {
                        releaseAccelerationStorage(new_handle, new_storage);
                        return false;
                    }
                    if (as->handle)
                    {
                        retireAccelerationStorage(as->handle, as->storage);
                        markDependentsNotReady(as);
                        prepared.changed_handle = true;
                    }
                    as->handle = new_handle;
                    as->address = new_address;
                    as->storage = new_storage;
                    as->size_bytes = sizes.accelerationStructureSize;
                    as->is_ready = false;
                    as->is_compacted = false;
                    as->query_pending = false;
                    prepared.info.dstAccelerationStructure = new_handle;
                }

                if (!as->scratch.rhi || as->scratch.size < scratch_size)
                {
                    OwnedBuffer new_scratch;
                    if (!createBuffer(new_scratch, scratch_size,
                                      as_properties_.minAccelerationStructureScratchOffsetAlignment,
                                      VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                      (uint32_t)BufferUsageFlagBits::Storage,
                                      MemoryUsage::GpuOnly, as->name() + ".build_scratch"))
                    {
                        return false;
                    }
                    // Scratch is not needed by a newly recorded build until submission,
                    // but previously recorded commands may still reference the old one.
                    if (!waitIdle())
                    {
                        destroyBuffer(new_scratch);
                        return false;
                    }
                    destroyBuffer(as->scratch);
                    as->scratch = new_scratch;
                }

                prepared.info.scratchData.deviceAddress = as->scratch.address;
                prepared.update = update;
                prepared.write_compacted_size =
                    (as->description.flags & (uint32_t)AccelerationStructureBuildFlagBits::AllowCompaction) != 0 &&
                    as->compacted_size_query != VK_NULL_HANDLE;
                return true;
            }

            void VulkanRayTracing::recordBuild(VkCommandBuffer cmd, VulkanAccelerationStructure *as,
                                               const PreparedBuild &prepared)
            {
                VkMemoryBarrier input_barrier{};
                input_barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
                input_barrier.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
                input_barrier.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR |
                                              VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR |
                                              VK_ACCESS_SHADER_READ_BIT;
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT,
                                     VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                                     0, 1, &input_barrier, 0, nullptr, 0, nullptr);

                if (prepared.write_compacted_size)
                    vkCmdResetQueryPool(cmd, as->compacted_size_query, 0, 1);
                const VkAccelerationStructureBuildRangeInfoKHR *range = &prepared.range;
                vk_.cmdBuildAccelerationStructures(cmd, 1, &prepared.info, &range);
                if (prepared.write_compacted_size)
                {
                    // The query reads the AS, so build writes must be visible
                    // before vkCmdWriteAccelerationStructuresPropertiesKHR.
                    VkMemoryBarrier query_barrier{};
                    query_barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
                    query_barrier.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
                    query_barrier.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
                    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                                         VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                                         0, 1, &query_barrier, 0, nullptr, 0, nullptr);
                    vk_.cmdWriteAccelerationStructuresProperties(cmd, 1, &as->handle,
                                                                 VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR,
                                                                 as->compacted_size_query, 0);
                }

                VkMemoryBarrier output_barrier{};
                output_barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
                output_barrier.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
                output_barrier.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR |
                                               VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR |
                                               VK_ACCESS_SHADER_READ_BIT;
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                                     VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR |
                                         VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR,
                                     0, 1, &output_barrier, 0, nullptr, 0, nullptr);
            }

            void VulkanRayTracing::commitBuildState(VulkanAccelerationStructure *as,
                                                    const PreparedBuild &prepared)
            {
                as->is_ready = true;
                if (!prepared.update)
                {
                    as->is_compacted = false;
                    as->queried_compacted_size = 0;
                }
                as->query_pending = prepared.write_compacted_size;
                as->built_instance_count = static_cast<uint32_t>(as->instances.size());
                ++as->revision;
            }

            void VulkanRayTracing::invalidateFailedBuild(VulkanAccelerationStructure *as,
                                                         const PreparedBuild &prepared)
            {
                // Submission/end failures leave the execution state unknown. Never
                // retain a false ready indication, especially after a handle swap.
                as->is_ready = false;
                as->query_pending = false;
                if (prepared.changed_handle || !prepared.update) as->is_compacted = false;
            }

            bool VulkanRayTracing::readCompactedSize(VulkanAccelerationStructure *as)
            {
                if (!as || !as->query_pending || !as->compacted_size_query)
                    return fail("no pending Vulkan AS compacted-size query is available");
                uint64_t compacted_size = 0;
                const VkResult result = vkGetQueryPoolResults(native_device_, as->compacted_size_query,
                                                              0, 1, sizeof(compacted_size), &compacted_size,
                                                              sizeof(compacted_size),
                                                              VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
                if (result != VK_SUCCESS) return fail("vkGetQueryPoolResults(AS compacted size)", result);
                if (!compacted_size || compacted_size > as->size_bytes)
                    return fail("Vulkan returned an invalid compacted acceleration-structure size");
                as->queried_compacted_size = compacted_size;
                as->query_pending = false;
                return true;
            }

            bool VulkanRayTracing::waitForStructure(VulkanAccelerationStructure *as)
            {
                if (as && as->active_ticket) return WaitForBuild(as->active_ticket);
                return true;
            }

            bool VulkanRayTracing::beginOneShot(OneShot &one_shot)
            {
                VkCommandBufferAllocateInfo allocate_info{};
                allocate_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
                allocate_info.commandPool = build_command_pool_;
                allocate_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
                allocate_info.commandBufferCount = 1;
                VkResult result = vkAllocateCommandBuffers(native_device_, &allocate_info,
                                                           &one_shot.command_buffer);
                if (result != VK_SUCCESS) return fail("vkAllocateCommandBuffers(Vulkan RT one-shot)", result);
                VkFenceCreateInfo fence_info{};
                fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
                result = vkCreateFence(native_device_, &fence_info, nullptr, &one_shot.fence);
                if (result != VK_SUCCESS)
                {
                    destroyOneShot(one_shot);
                    return fail("vkCreateFence(Vulkan RT one-shot)", result);
                }
                VkCommandBufferBeginInfo begin_info{};
                begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
                begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
                result = vkBeginCommandBuffer(one_shot.command_buffer, &begin_info);
                if (result != VK_SUCCESS)
                {
                    destroyOneShot(one_shot);
                    return fail("vkBeginCommandBuffer(Vulkan RT one-shot)", result);
                }
                return true;
            }

            bool VulkanRayTracing::submitOneShot(OneShot &one_shot)
            {
                VkResult result = vkEndCommandBuffer(one_shot.command_buffer);
                if (result != VK_SUCCESS) return fail("vkEndCommandBuffer(Vulkan RT one-shot)", result);
                VkSubmitInfo submit_info{};
                submit_info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
                submit_info.commandBufferCount = 1;
                submit_info.pCommandBuffers = &one_shot.command_buffer;
                result = vkQueueSubmit(device_->graphicsQueue(), 1, &submit_info, one_shot.fence);
                if (result != VK_SUCCESS) return fail("vkQueueSubmit(Vulkan RT one-shot)", result);
                result = vkWaitForFences(native_device_, 1, &one_shot.fence, VK_TRUE,
                                         std::numeric_limits<uint64_t>::max());
                if (result != VK_SUCCESS) return fail("vkWaitForFences(Vulkan RT one-shot)", result);
                return true;
            }

            void VulkanRayTracing::destroyOneShot(OneShot &one_shot)
            {
                if (one_shot.command_buffer && build_command_pool_)
                    vkFreeCommandBuffers(native_device_, build_command_pool_, 1, &one_shot.command_buffer);
                if (one_shot.fence) vkDestroyFence(native_device_, one_shot.fence, nullptr);
                one_shot = OneShot{};
            }

            void VulkanRayTracing::destroyBuildJob(BuildJob &job, bool wait_on_error)
            {
                if (wait_on_error) vkDeviceWaitIdle(native_device_);
                if (job.command_buffer && build_command_pool_)
                    vkFreeCommandBuffers(native_device_, build_command_pool_, 1, &job.command_buffer);
                if (job.fence) vkDestroyFence(native_device_, job.fence, nullptr);
                job.command_buffer = VK_NULL_HANDLE;
                job.fence = VK_NULL_HANDLE;
            }

            RHIBuildTicket VulkanRayTracing::allocateTicket() const
            {
                return next_ticket_;
            }

            RHIAccelerationStructure *VulkanRayTracing::CreateAccelerationStructure(
                const AccelerationStructureDesc &desc)
            {
                error_.clear();
                if (!requireHardware()) return nullptr;
                if (desc.type == AccelerationStructureType::Cluster)
                {
                    fail("cluster acceleration structures are not supported by Vulkan KHR RT");
                    return nullptr;
                }
                if (desc.type != AccelerationStructureType::BottomLevel &&
                    desc.type != AccelerationStructureType::TopLevel)
                {
                    fail("invalid Vulkan acceleration-structure type");
                    return nullptr;
                }
                const AccelerationStructureBuildFlags known_flags =
                    (uint32_t)AccelerationStructureBuildFlagBits::AllowUpdate |
                    (uint32_t)AccelerationStructureBuildFlagBits::AllowCompaction |
                    (uint32_t)AccelerationStructureBuildFlagBits::PreferFastTrace |
                    (uint32_t)AccelerationStructureBuildFlagBits::PreferFastBuild |
                    (uint32_t)AccelerationStructureBuildFlagBits::MinimizeMemory |
                    (uint32_t)AccelerationStructureBuildFlagBits::DynamicGeometry;
                if (desc.flags & ~known_flags)
                {
                    fail("unknown Vulkan acceleration-structure build flags");
                    return nullptr;
                }
                if (opacityRequested(desc.opacity_micromap))
                {
                    fail("opacity micromaps were requested but are not implemented; opacity_micromaps capability is false");
                    return nullptr;
                }

                std::unique_ptr<VulkanAccelerationStructure> as(
                    new (std::nothrow) VulkanAccelerationStructure());
                if (!as)
                {
                    fail("out of memory allocating Vulkan acceleration structure");
                    return nullptr;
                }
                as->owner = this;
                as->description = desc;
                if (desc.type == AccelerationStructureType::BottomLevel)
                {
                    if (!validateBLAS(desc)) return nullptr;
                    as->description.instances = nullptr;
                    as->description.instance_count = 0;
                }
                else
                {
                    if (!desc.instances || !desc.instance_count)
                    {
                        fail("native TLAS creation requires at least one instance");
                        return nullptr;
                    }
                    if (desc.instance_count > as_properties_.maxInstanceCount)
                    {
                        fail("native TLAS instance count exceeds the Vulkan device limit");
                        return nullptr;
                    }
                    as->instances.assign(desc.instances, desc.instances + desc.instance_count);
                    if (!validateInstances(as->instances, false)) return nullptr;
                    as->description.instances = nullptr;
                    as->description.instance_count = 0;
                    as->description.vertex_buffer = nullptr;
                    as->description.index_buffer = nullptr;
                }

                if (desc.flags & (uint32_t)AccelerationStructureBuildFlagBits::AllowCompaction)
                {
                    VkQueryPoolCreateInfo query_info{};
                    query_info.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
                    query_info.queryType = VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR;
                    query_info.queryCount = 1;
                    const VkResult result = vkCreateQueryPool(native_device_, &query_info, nullptr,
                                                              &as->compacted_size_query);
                    if (result != VK_SUCCESS)
                    {
                        fail("vkCreateQueryPool(AS compacted size)", result);
                        return nullptr;
                    }
                }
                structures_.push_back(as.get());
                return as.release();
            }

            void VulkanRayTracing::DestroyAccelerationStructure(RHIAccelerationStructure *base)
            {
                error_.clear();
                auto *as = static_cast<VulkanAccelerationStructure *>(base);
                if (!as) return;
                if (!ownsStructure(as))
                {
                    fail("DestroyAccelerationStructure received a foreign or already destroyed object");
                    return;
                }
                if (as->type() == AccelerationStructureType::BottomLevel)
                {
                    for (const auto *tlas : structures_)
                    {
                        if (!tlas || tlas->type() != AccelerationStructureType::TopLevel) continue;
                        const auto found = std::find_if(tlas->instances.begin(), tlas->instances.end(),
                                                        [as](const AccelerationStructureInstance &instance)
                                                        { return instance.blas == as; });
                        if (found != tlas->instances.end())
                        {
                            fail("cannot destroy a BLAS still referenced by a TLAS; destroy/rebuild the TLAS first");
                            return;
                        }
                    }
                }
                destroyStructure(as, false);
            }

            void VulkanRayTracing::destroyStructure(VulkanAccelerationStructure *as, bool)
            {
                if (!ownsStructure(as)) return;
                if (as->active_ticket) WaitForBuild(as->active_ticket);
                // Also covers command-buffer Build/Compact submissions, which do
                // not have an RHIBuildTicket of their own.
                waitIdle();
                structures_.erase(std::remove(structures_.begin(), structures_.end(), as), structures_.end());
                if (as->compacted_size_query)
                    vkDestroyQueryPool(native_device_, as->compacted_size_query, nullptr);
                releaseAccelerationStorage(as->handle, as->storage);
                as->handle = VK_NULL_HANDLE;
                as->address = 0;
                destroyBuffer(as->scratch);
                destroyBuffer(as->instance_buffer);
                delete as;
            }

            bool VulkanRayTracing::BuildAccelStructure(RHICommandBuffer *cmd,
                                                       RHIAccelerationStructure *base,
                                                       AccelerationStructureBuildMode mode)
            {
                error_.clear();
                if (!requireHardware()) return false;
                auto *as = static_cast<VulkanAccelerationStructure *>(base);
                if (!ownsStructure(as)) return fail("BuildAccelStructure received a null/foreign acceleration structure");
                if (cmd)
                {
                    return fail("external-command-buffer AS Build is unsupported without submission/fence tracking; "
                                "submit input updates and pass nullptr, or use BuildAccelStructureAsync");
                }

                PreparedBuild prepared;
                if (!prepareBuild(as, mode, prepared)) return false;
                // The public backend has no submission/fence hook for external
                // command buffers. Never mark merely recorded commands ready:
                // use a private submitted one-shot and wait for it instead.
                OneShot one_shot;
                if (!beginOneShot(one_shot))
                {
                    invalidateFailedBuild(as, prepared);
                    return false;
                }
                recordBuild(one_shot.command_buffer, as, prepared);
                const bool submitted = submitOneShot(one_shot);
                if (!submitted)
                {
                    invalidateFailedBuild(as, prepared);
                    vkDeviceWaitIdle(native_device_);
                }
                destroyOneShot(one_shot);
                if (!submitted) return false;
                commitBuildState(as, prepared);
                if (prepared.write_compacted_size && !readCompactedSize(as)) return false;
                return reclaimRetired();
            }

            RHIBuildTicket VulkanRayTracing::BuildAccelStructureAsync(
                RHIAccelerationStructure *base, AccelerationStructureBuildMode mode)
            {
                error_.clear();
                if (!requireHardware()) return 0;
                auto *as = static_cast<VulkanAccelerationStructure *>(base);
                if (!ownsStructure(as))
                {
                    fail("BuildAccelStructureAsync received a null/foreign acceleration structure");
                    return 0;
                }
                const RHIBuildTicket ticket = allocateTicket();
                if (!ticket)
                {
                    fail("Vulkan RT build ticket space is exhausted");
                    return 0;
                }
                PreparedBuild prepared;
                if (!prepareBuild(as, mode, prepared)) return 0;

                OneShot one_shot;
                if (!beginOneShot(one_shot))
                {
                    invalidateFailedBuild(as, prepared);
                    return 0;
                }
                recordBuild(one_shot.command_buffer, as, prepared);
                VkResult result = vkEndCommandBuffer(one_shot.command_buffer);
                if (result != VK_SUCCESS)
                {
                    fail("vkEndCommandBuffer(Vulkan RT async build)", result);
                    invalidateFailedBuild(as, prepared);
                    vkDeviceWaitIdle(native_device_);
                    destroyOneShot(one_shot);
                    return 0;
                }
                VkSubmitInfo submit_info{};
                submit_info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
                submit_info.commandBufferCount = 1;
                submit_info.pCommandBuffers = &one_shot.command_buffer;
                result = vkQueueSubmit(device_->graphicsQueue(), 1, &submit_info, one_shot.fence);
                if (result != VK_SUCCESS)
                {
                    fail("vkQueueSubmit(Vulkan RT async build)", result);
                    invalidateFailedBuild(as, prepared);
                    vkDeviceWaitIdle(native_device_);
                    destroyOneShot(one_shot);
                    return 0;
                }

                std::unique_ptr<BuildJob> job(new (std::nothrow) BuildJob());
                if (!job)
                {
                    vkDeviceWaitIdle(native_device_);
                    destroyOneShot(one_shot);
                    invalidateFailedBuild(as, prepared);
                    fail("out of memory tracking a submitted Vulkan RT build");
                    return 0;
                }
                job->ticket = ticket;
                job->structure = as;
                job->command_buffer = one_shot.command_buffer;
                job->fence = one_shot.fence;
                job->read_compacted_size = prepared.write_compacted_size;
                job->update = prepared.update;
                one_shot = OneShot{};
                build_jobs_.emplace(ticket, std::move(job));
                as->active_ticket = ticket;
                // Submission is not completion. WaitForBuild publishes ready,
                // revision and compacted-size state after the fence signals.
                as->is_ready = false;
                as->query_pending = prepared.write_compacted_size;
                if (!prepared.update)
                {
                    as->is_compacted = false;
                    as->queried_compacted_size = 0;
                }
                next_ticket_ = ticket == std::numeric_limits<RHIBuildTicket>::max() ? 0 : ticket + 1;
                return ticket;
            }

            bool VulkanRayTracing::IsBuildComplete(RHIBuildTicket ticket)
            {
                error_.clear();
                if (!requireHardware()) return false;
                if (!ticket) return true;
                const auto found = build_jobs_.find(ticket);
                if (found == build_jobs_.end() || !found->second)
                    return fail("IsBuildComplete received an unknown Vulkan RT ticket");
                const VkResult result = vkGetFenceStatus(native_device_, found->second->fence);
                if (result == VK_SUCCESS) return true;
                if (result == VK_NOT_READY) return false;
                return fail("vkGetFenceStatus(Vulkan RT async build)", result);
            }

            bool VulkanRayTracing::WaitForBuild(RHIBuildTicket ticket)
            {
                error_.clear();
                if (!requireHardware()) return false;
                if (!ticket) return true;
                const auto found = build_jobs_.find(ticket);
                if (found == build_jobs_.end() || !found->second)
                    return fail("WaitForBuild received an unknown or already consumed Vulkan RT ticket");
                BuildJob *job = found->second.get();
                VulkanAccelerationStructure *as = job->structure;
                const VkResult result = vkWaitForFences(native_device_, 1, &job->fence, VK_TRUE,
                                                        std::numeric_limits<uint64_t>::max());
                bool ok = result == VK_SUCCESS;
                if (!ok)
                {
                    fail("vkWaitForFences(Vulkan RT async build)", result);
                    if (as)
                    {
                        as->is_ready = false;
                        as->query_pending = false;
                    }
                }
                else
                {
                    PreparedBuild completed{};
                    completed.update = job->update;
                    completed.write_compacted_size = job->read_compacted_size;
                    commitBuildState(as, completed);
                    if (job->read_compacted_size && as->query_pending)
                        ok = readCompactedSize(as);
                }
                if (as && as->active_ticket == ticket) as->active_ticket = 0;
                destroyBuildJob(*job, !ok && result != VK_SUCCESS);
                build_jobs_.erase(ticket);
                if (ok) ok = reclaimRetired();
                return ok;
            }

            bool VulkanRayTracing::CompactAccelStructure(RHICommandBuffer *cmd,
                                                         RHIAccelerationStructure *base)
            {
                error_.clear();
                if (!requireHardware()) return false;
                auto *as = static_cast<VulkanAccelerationStructure *>(base);
                if (!ownsStructure(as)) return fail("CompactAccelStructure received a null/foreign acceleration structure");
                if (cmd)
                {
                    return fail("external-command-buffer AS compaction is unsupported without submission/fence tracking; "
                                "pass nullptr for a fenced synchronous compaction");
                }
                if (!waitForStructure(as)) return false;
                if (!as->is_ready || !as->handle) return fail("cannot compact an unbuilt Vulkan acceleration structure");
                if (!(as->description.flags & (uint32_t)AccelerationStructureBuildFlagBits::AllowCompaction) ||
                    !as->compacted_size_query)
                {
                    return fail("AS compaction requires AllowCompaction at creation");
                }
                if (as->is_compacted) return fail("Vulkan acceleration structure is already compacted");
                if (as->query_pending && !readCompactedSize(as)) return false;
                if (!as->queried_compacted_size)
                    return fail("no completed Vulkan compacted-size query is available; build the AS first");

                OwnedBuffer new_storage;
                VkAccelerationStructureKHR new_handle = VK_NULL_HANDLE;
                VkDeviceAddress new_address = 0;
                if (!createAccelerationStorage(as, as->queried_compacted_size, new_storage,
                                               new_handle, new_address))
                {
                    return false;
                }
                if (!reclaimRetired())
                {
                    releaseAccelerationStorage(new_handle, new_storage);
                    return false;
                }

                auto record_copy = [&](VkCommandBuffer native_cmd)
                {
                    VkMemoryBarrier before{};
                    before.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
                    before.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR |
                                           VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
                    before.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR |
                                           VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
                    vkCmdPipelineBarrier(native_cmd, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR |
                                                         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                         VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                                         0, 1, &before, 0, nullptr, 0, nullptr);
                    VkCopyAccelerationStructureInfoKHR copy{};
                    copy.sType = VK_STRUCTURE_TYPE_COPY_ACCELERATION_STRUCTURE_INFO_KHR;
                    copy.src = as->handle;
                    copy.dst = new_handle;
                    copy.mode = VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR;
                    vk_.cmdCopyAccelerationStructure(native_cmd, &copy);
                    VkMemoryBarrier after{};
                    after.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
                    after.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
                    after.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR |
                                          VK_ACCESS_SHADER_READ_BIT;
                    vkCmdPipelineBarrier(native_cmd, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                                         VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR |
                                             VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR,
                                         0, 1, &after, 0, nullptr, 0, nullptr);
                };

                OneShot one_shot;
                if (!beginOneShot(one_shot))
                {
                    releaseAccelerationStorage(new_handle, new_storage);
                    return false;
                }
                record_copy(one_shot.command_buffer);
                const bool submitted = submitOneShot(one_shot);
                if (!submitted) vkDeviceWaitIdle(native_device_);
                destroyOneShot(one_shot);
                if (!submitted)
                {
                    releaseAccelerationStorage(new_handle, new_storage);
                    return false;
                }

                // Publish the new handle only after the compact copy completes.
                const VkAccelerationStructureKHR old_handle = as->handle;
                retireAccelerationStorage(old_handle, as->storage);
                as->handle = new_handle;
                as->address = new_address;
                as->storage = new_storage;
                as->size_bytes = as->queried_compacted_size;
                as->is_compacted = true;
                as->is_ready = true;
                as->query_pending = false;
                ++as->revision;
                markDependentsNotReady(as);
                return reclaimRetired();
            }

            bool VulkanRayTracing::UpdateTLAS(RHICommandBuffer *cmd, RHIAccelerationStructure *base,
                                              const AccelerationStructureInstance *instances,
                                              uint32_t instance_count,
                                              AccelerationStructureBuildMode mode)
            {
                error_.clear();
                if (!requireHardware()) return false;
                if (cmd)
                {
                    return fail("external-command-buffer TLAS Update is unsupported without submission/fence tracking; "
                                "pass nullptr or build asynchronously");
                }
                auto *as = static_cast<VulkanAccelerationStructure *>(base);
                if (!ownsStructure(as) || as->type() != AccelerationStructureType::TopLevel ||
                    !instances || !instance_count)
                {
                    return fail("UpdateTLAS requires a native TLAS and a non-empty instance array");
                }
                if (instance_count > as_properties_.maxInstanceCount)
                    return fail("UpdateTLAS instance count exceeds the Vulkan device limit");
                if (!waitForStructure(as)) return false;
                std::vector<AccelerationStructureInstance> replacement;
                replacement.assign(instances, instances + instance_count);
                if (!validateInstances(replacement, true)) return false;
                std::vector<AccelerationStructureInstance> previous = as->instances;
                const uint64_t previous_revision = as->revision;
                as->instances = std::move(replacement);
                if (mode != AccelerationStructureBuildMode::Build && as->is_ready &&
                    as->built_instance_count != instance_count)
                {
                    // Vulkan updates cannot change geometry counts; perform the
                    // required full build explicitly instead of recording an invalid update.
                    mode = AccelerationStructureBuildMode::Build;
                }
                const bool built = BuildAccelStructure(cmd, as, mode);
                if (!built && as->revision == previous_revision)
                    as->instances = std::move(previous);
                return built;
            }

            bool VulkanRayTracing::createPipelineLayout(VulkanRayTracingPipeline *pipeline)
            {
                if (!pipeline) return fail("cannot create a layout for a null Vulkan RT pipeline");
                const ResourceLayoutDesc &desc = pipeline->description.resource_layout;
                uint32_t max_set = 0;
                for (const auto &binding : desc.bindings)
                {
                    if (binding.set == std::numeric_limits<uint32_t>::max())
                        return fail("Vulkan RT descriptor set index overflows set-count conversion");
                    max_set = std::max(max_set, binding.set);
                }
                const uint32_t set_count = desc.bindings.empty() ? 0 : max_set + 1;
                std::unique_ptr<VkResourceLayoutRHI> layout(new (std::nothrow) VkResourceLayoutRHI());
                if (!layout) return fail("out of memory allocating Vulkan RT resource layout");
                layout->desc_ = desc;
                layout->set_layouts.resize(set_count, VK_NULL_HANDLE);
                auto layout_fail = [&](const char *message)
                {
                    destroyPipelineLayout(layout.get());
                    return fail(message);
                };
                std::unordered_set<uint64_t> seen_bindings;
                for (uint32_t set = 0; set < set_count; ++set)
                {
                    std::vector<VkDescriptorSetLayoutBinding> bindings;
                    for (const auto &binding : desc.bindings)
                    {
                        if (binding.set != set) continue;
                        const uint64_t key = (static_cast<uint64_t>(binding.set) << 32) | binding.binding;
                        if (!seen_bindings.insert(key).second)
                            return layout_fail("duplicate set/binding in Vulkan RT resource layout");
                        if (!binding.count)
                            return layout_fail("zero descriptor count in Vulkan RT resource layout");
                        if (binding.type == ResourceType::UniformBufferDynamic ||
                            binding.type == ResourceType::StorageBufferDynamic)
                        {
                            return layout_fail("dynamic descriptors are unsupported in Vulkan RT because RayDispatchDesc "
                                               "has no dynamic-offset array");
                        }
                        const VkShaderStageFlags stages = rtShaderStageMask(binding.stages);
                        if (!stages)
                            return layout_fail("empty/unsupported shader stages in Vulkan RT descriptor binding");
                        const VkDescriptorType type = rtDescriptorType(binding.type);
                        if (type == VK_DESCRIPTOR_TYPE_MAX_ENUM)
                            return layout_fail("invalid descriptor type in Vulkan RT resource layout");
                        VkDescriptorSetLayoutBinding native{};
                        native.binding = binding.binding;
                        native.descriptorType = type;
                        native.descriptorCount = binding.count;
                        native.stageFlags = stages;
                        bindings.push_back(native);
                    }
                    VkDescriptorSetLayoutCreateInfo create_info{};
                    create_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
                    create_info.bindingCount = static_cast<uint32_t>(bindings.size());
                    create_info.pBindings = bindings.empty() ? nullptr : bindings.data();
                    const VkResult result = vkCreateDescriptorSetLayout(native_device_, &create_info, nullptr,
                                                                       &layout->set_layouts[set]);
                    if (result != VK_SUCCESS)
                    {
                        destroyPipelineLayout(layout.get());
                        return fail("vkCreateDescriptorSetLayout(Vulkan RT)", result);
                    }
                }
                if (desc.push_constant_size)
                {
                    if (desc.push_constant_size % 4 != 0 ||
                        desc.push_constant_size > device_->info().max_push_constant_size)
                    {
                        destroyPipelineLayout(layout.get());
                        return fail("Vulkan RT push-constant size is unaligned or exceeds the device limit");
                    }
                    const VkShaderStageFlags stages = rtShaderStageMask(desc.push_constant_stages);
                    if (!stages)
                    {
                        destroyPipelineLayout(layout.get());
                        return fail("Vulkan RT push constants have no supported shader stages");
                    }
                    VkPushConstantRange range{};
                    range.stageFlags = stages;
                    range.offset = 0;
                    range.size = desc.push_constant_size;
                    layout->push_ranges.push_back(range);
                }
                VkPipelineLayoutCreateInfo create_info{};
                create_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
                create_info.setLayoutCount = static_cast<uint32_t>(layout->set_layouts.size());
                create_info.pSetLayouts = layout->set_layouts.empty() ? nullptr : layout->set_layouts.data();
                create_info.pushConstantRangeCount = static_cast<uint32_t>(layout->push_ranges.size());
                create_info.pPushConstantRanges = layout->push_ranges.empty() ? nullptr : layout->push_ranges.data();
                const VkResult result = vkCreatePipelineLayout(native_device_, &create_info, nullptr,
                                                               &layout->pipeline_layout);
                if (result != VK_SUCCESS)
                {
                    destroyPipelineLayout(layout.get());
                    return fail("vkCreatePipelineLayout(Vulkan RT)", result);
                }
                pipeline->layout = layout.release();
                return true;
            }

            void VulkanRayTracing::destroyPipelineLayout(VkResourceLayoutRHI *layout)
            {
                if (!layout || !native_device_) return;
                if (layout->pipeline_layout) vkDestroyPipelineLayout(native_device_, layout->pipeline_layout, nullptr);
                for (VkDescriptorSetLayout set_layout : layout->set_layouts)
                    if (set_layout) vkDestroyDescriptorSetLayout(native_device_, set_layout, nullptr);
                layout->pipeline_layout = VK_NULL_HANDLE;
                layout->set_layouts.clear();
            }

            RHIRayTracingPipeline *VulkanRayTracing::CreateRayTracingPipeline(
                const RayTracingPipelineDesc &desc)
            {
                error_.clear();
                if (!requireHardware()) return nullptr;
                if (desc.shader_groups.empty())
                {
                    fail("native Vulkan RT PSO requires explicit ray-tracing shader groups; fallback_compute is not used");
                    return nullptr;
                }
                if (!desc.max_recursion_depth || desc.max_recursion_depth > capabilities_.max_recursion_depth)
                {
                    fail("Vulkan RT PSO recursion depth is zero or exceeds maxRayRecursionDepth");
                    return nullptr;
                }
                if (desc.flags & (uint32_t)RayTracingPipelineFlagBits::AllowShaderExecutionReordering)
                {
                    fail("shader execution reordering was requested but is not implemented; capability is false");
                    return nullptr;
                }
                const RayTracingPipelineFlags other_flags =
                    (uint32_t)RayTracingPipelineFlagBits::OpaqueGeometry |
                    (uint32_t)RayTracingPipelineFlagBits::NoDuplicateAnyHitInvocation;
                if (desc.flags & other_flags)
                {
                    fail("OpaqueGeometry/NoDuplicateAnyHitInvocation are geometry semantics, not safely mappable to "
                         "VkRayTracingPipelineCreateInfoKHR flags; set geometry state explicitly instead");
                    return nullptr;
                }
                if (desc.flags & ~((uint32_t)RayTracingPipelineFlagBits::AllowShaderExecutionReordering | other_flags))
                {
                    fail("unknown Vulkan RT pipeline flags");
                    return nullptr;
                }

                std::unique_ptr<VulkanRayTracingPipeline> pipeline(
                    new (std::nothrow) VulkanRayTracingPipeline());
                if (!pipeline)
                {
                    fail("out of memory allocating Vulkan RT pipeline");
                    return nullptr;
                }
                pipeline->owner = this;
                pipeline->description = desc;
                pipeline->group_kinds.reserve(desc.shader_groups.size());

                struct StageRecord
                {
                    ShaderStageDesc description;
                    VkShaderModule module = VK_NULL_HANDLE;
                };
                std::vector<StageRecord> stages;
                std::vector<VkRayTracingShaderGroupCreateInfoKHR> groups;
                groups.reserve(desc.shader_groups.size());

                auto add_stage = [&](const ShaderStageDesc &stage, ShaderStageFlagBits expected,
                                     uint32_t &index, bool general) -> bool
                {
                    index = VK_SHADER_UNUSED_KHR;
                    if (!hasShader(stage)) return true;
                    const VkShaderStageFlagBits native_stage = rtShaderStage(stage.stage);
                    if (!native_stage || (!general && stage.stage != expected) ||
                        (general && stage.stage != ShaderStageFlagBits::RayGeneration &&
                         stage.stage != ShaderStageFlagBits::Miss &&
                         stage.stage != ShaderStageFlagBits::Callable))
                    {
                        fail("shader stage does not match its Vulkan RT shader-group slot");
                        return false;
                    }
                    if (stage.code_type != ShaderCodeType::Spirv || !stage.code || !stage.code_size ||
                        stage.code_size % sizeof(uint32_t) != 0 ||
                        stage.code_size > std::numeric_limits<size_t>::max() ||
                        reinterpret_cast<uintptr_t>(stage.code) % alignof(uint32_t) != 0)
                    {
                        fail("Vulkan RT shaders require non-empty, 4-byte-aligned SPIR-V with a multiple-of-4 size");
                        return false;
                    }
                    VkShaderModuleCreateInfo module_info{};
                    module_info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
                    module_info.codeSize = static_cast<size_t>(stage.code_size);
                    module_info.pCode = static_cast<const uint32_t *>(stage.code);
                    VkShaderModule module = VK_NULL_HANDLE;
                    const VkResult result = vkCreateShaderModule(native_device_, &module_info, nullptr, &module);
                    if (result != VK_SUCCESS)
                    {
                        fail("vkCreateShaderModule(Vulkan RT)", result);
                        return false;
                    }
                    StageRecord record;
                    record.description = stage;
                    record.description.entry = stage.entry.empty() ? "main" : stage.entry;
                    record.module = module;
                    stages.push_back(record);
                    pipeline->modules.push_back(module);
                    index = static_cast<uint32_t>(stages.size() - 1);
                    return true;
                };

                auto cleanup = [&]()
                {
                    if (pipeline->handle) vkDestroyPipeline(native_device_, pipeline->handle, nullptr);
                    for (VkShaderModule module : pipeline->modules)
                        if (module) vkDestroyShaderModule(native_device_, module, nullptr);
                    destroyPipelineLayout(pipeline->layout);
                    delete pipeline->layout;
                    pipeline->layout = nullptr;
                };

                for (const auto &source : desc.shader_groups)
                {
                    VkRayTracingShaderGroupCreateInfoKHR group{};
                    group.sType = VK_STRUCTURE_TYPE_RAY_TRACING_SHADER_GROUP_CREATE_INFO_KHR;
                    group.generalShader = VK_SHADER_UNUSED_KHR;
                    group.closestHitShader = VK_SHADER_UNUSED_KHR;
                    group.anyHitShader = VK_SHADER_UNUSED_KHR;
                    group.intersectionShader = VK_SHADER_UNUSED_KHR;
                    if (source.type == RayTracingShaderGroupType::General)
                    {
                        group.type = VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR;
                        if (!hasShader(source.general_shader) || hasShader(source.closest_hit_shader) ||
                            hasShader(source.any_hit_shader) || hasShader(source.intersection_shader))
                        {
                            fail("Vulkan general RT group must contain exactly one general shader");
                            cleanup();
                            return nullptr;
                        }
                        if (!add_stage(source.general_shader, ShaderStageFlagBits::None,
                                       group.generalShader, true))
                        {
                            cleanup();
                            return nullptr;
                        }
                        if (source.general_shader.stage == ShaderStageFlagBits::RayGeneration)
                            pipeline->group_kinds.push_back(SBTGroupKind::RayGeneration);
                        else if (source.general_shader.stage == ShaderStageFlagBits::Miss)
                            pipeline->group_kinds.push_back(SBTGroupKind::Miss);
                        else
                            pipeline->group_kinds.push_back(SBTGroupKind::Callable);
                    }
                    else if (source.type == RayTracingShaderGroupType::TriangleHit ||
                             source.type == RayTracingShaderGroupType::ProceduralHit)
                    {
                        const bool procedural = source.type == RayTracingShaderGroupType::ProceduralHit;
                        group.type = procedural ? VK_RAY_TRACING_SHADER_GROUP_TYPE_PROCEDURAL_HIT_GROUP_KHR
                                                : VK_RAY_TRACING_SHADER_GROUP_TYPE_TRIANGLES_HIT_GROUP_KHR;
                        if (hasShader(source.general_shader) ||
                            (!procedural && hasShader(source.intersection_shader)) ||
                            (procedural && !hasShader(source.intersection_shader)))
                        {
                            fail("invalid general/intersection shader combination in Vulkan RT hit group");
                            cleanup();
                            return nullptr;
                        }
                        if (!add_stage(source.closest_hit_shader, ShaderStageFlagBits::ClosestHit,
                                       group.closestHitShader, false) ||
                            !add_stage(source.any_hit_shader, ShaderStageFlagBits::AnyHit,
                                       group.anyHitShader, false) ||
                            !add_stage(source.intersection_shader, ShaderStageFlagBits::Intersection,
                                       group.intersectionShader, false))
                        {
                            cleanup();
                            return nullptr;
                        }
                        pipeline->group_kinds.push_back(SBTGroupKind::Hit);
                    }
                    else
                    {
                        fail("invalid Vulkan RT shader-group type");
                        cleanup();
                        return nullptr;
                    }
                    groups.push_back(group);
                }

                std::vector<VkPipelineShaderStageCreateInfo> native_stages(stages.size());
                for (size_t i = 0; i < stages.size(); ++i)
                {
                    native_stages[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
                    native_stages[i].stage = rtShaderStage(stages[i].description.stage);
                    native_stages[i].module = stages[i].module;
                    native_stages[i].pName = stages[i].description.entry.c_str();
                }
                if (!createPipelineLayout(pipeline.get()))
                {
                    cleanup();
                    return nullptr;
                }
                VkRayTracingPipelineCreateInfoKHR create_info{};
                create_info.sType = VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_CREATE_INFO_KHR;
                create_info.stageCount = static_cast<uint32_t>(native_stages.size());
                create_info.pStages = native_stages.empty() ? nullptr : native_stages.data();
                create_info.groupCount = static_cast<uint32_t>(groups.size());
                create_info.pGroups = groups.data();
                create_info.maxPipelineRayRecursionDepth = desc.max_recursion_depth;
                create_info.layout = pipeline->layout->pipeline_layout;
                create_info.basePipelineHandle = VK_NULL_HANDLE;
                create_info.basePipelineIndex = -1;
                const VkResult result = vk_.createRayTracingPipelines(native_device_, VK_NULL_HANDLE,
                                                                      VK_NULL_HANDLE, 1, &create_info,
                                                                      nullptr, &pipeline->handle);
                if (result != VK_SUCCESS)
                {
                    fail("vkCreateRayTracingPipelinesKHR", result);
                    cleanup();
                    return nullptr;
                }

                uint64_t handle_bytes = 0;
                if (!checkedMul(groups.size(), rt_properties_.shaderGroupHandleSize, handle_bytes) ||
                    handle_bytes > std::numeric_limits<size_t>::max())
                {
                    fail("Vulkan RT shader-group handle array size overflow");
                    cleanup();
                    return nullptr;
                }
                pipeline->group_handles.resize(static_cast<size_t>(handle_bytes));
                const VkResult handles_result = vk_.getRayTracingShaderGroupHandles(
                    native_device_, pipeline->handle, 0, static_cast<uint32_t>(groups.size()),
                    static_cast<size_t>(handle_bytes), pipeline->group_handles.data());
                if (handles_result != VK_SUCCESS)
                {
                    fail("vkGetRayTracingShaderGroupHandlesKHR", handles_result);
                    cleanup();
                    return nullptr;
                }
                pipelines_.push_back(pipeline.get());
                return pipeline.release();
            }

            void VulkanRayTracing::DestroyRayTracingPipeline(RHIRayTracingPipeline *base)
            {
                error_.clear();
                auto *pipeline = static_cast<VulkanRayTracingPipeline *>(base);
                if (!pipeline) return;
                if (!ownsPipeline(pipeline))
                {
                    fail("DestroyRayTracingPipeline received a foreign or already destroyed pipeline");
                    return;
                }
                for (const auto *pool : pools_)
                {
                    if (pool && pool->pipeline == pipeline)
                    {
                        fail("cannot destroy a Vulkan RT pipeline while its SBT pools are alive");
                        return;
                    }
                }
                waitIdle();
                pipelines_.erase(std::remove(pipelines_.begin(), pipelines_.end(), pipeline), pipelines_.end());
                if (pipeline->handle) vkDestroyPipeline(native_device_, pipeline->handle, nullptr);
                for (VkShaderModule module : pipeline->modules)
                    if (module) vkDestroyShaderModule(native_device_, module, nullptr);
                destroyPipelineLayout(pipeline->layout);
                delete pipeline->layout;
                delete pipeline;
            }

            RHIShaderBindingTablePool *VulkanRayTracing::CreateShaderBindingTablePool(
                RHIRayTracingPipeline *base, uint32_t capacity)
            {
                error_.clear();
                if (!requireHardware()) return nullptr;
                auto *pipeline = static_cast<VulkanRayTracingPipeline *>(base);
                if (!ownsPipeline(pipeline) || !pipeline->handle || !capacity)
                {
                    fail("CreateShaderBindingTablePool requires a native RT pipeline and non-zero capacity");
                    return nullptr;
                }
                uint64_t bytes = 0;
                if (!checkedMul(capacity, sbt_record_stride_, bytes))
                {
                    fail("Vulkan SBT pool size overflow");
                    return nullptr;
                }
                std::unique_ptr<VulkanSBTPool> pool(new (std::nothrow) VulkanSBTPool());
                if (!pool)
                {
                    fail("out of memory allocating Vulkan SBT pool");
                    return nullptr;
                }
                pool->owner = this;
                pool->pipeline = pipeline;
                pool->record_stride = sbt_record_stride_;
                pool->capacity_groups = capacity;
                if (!createBuffer(pool->storage, bytes, rt_properties_.shaderGroupBaseAlignment,
                                  VK_BUFFER_USAGE_SHADER_BINDING_TABLE_BIT_KHR |
                                      VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                  (uint32_t)BufferUsageFlagBits::ShaderBindingTable |
                                      (uint32_t)BufferUsageFlagBits::TransferDst,
                                  MemoryUsage::CpuToGpu, pipeline->name() + ".sbt_pool"))
                {
                    return nullptr;
                }
                pools_.push_back(pool.get());
                return pool.release();
            }

            RHIShaderBindingTable *VulkanSBTPool::allocate(uint32_t first_group, uint32_t group_count)
            {
                if (!owner) return nullptr;
                owner->error_.clear();
                if (!owner->requireHardware()) return nullptr;
                if (!owner->ownsPool(this) || !owner->ownsPipeline(pipeline) || !storage.rhi ||
                    !storage.rhi->mapped)
                {
                    owner->fail("SBT allocation received a destroyed/foreign pool or pipeline");
                    return nullptr;
                }
                const size_t pipeline_group_count = pipeline->group_kinds.size();
                if (!group_count || first_group >= pipeline_group_count ||
                    group_count > pipeline_group_count - first_group)
                {
                    owner->fail("SBT allocation group range exceeds the RT pipeline");
                    return nullptr;
                }
                if (used_groups > capacity_groups || group_count > capacity_groups - used_groups)
                {
                    owner->fail("Vulkan SBT pool capacity exhausted");
                    return nullptr;
                }

                std::vector<uint32_t> ordered_groups;
                ordered_groups.reserve(group_count);
                uint32_t counts[4] = {0, 0, 0, 0};
                for (uint32_t kind = 0; kind < 4; ++kind)
                {
                    for (uint32_t i = 0; i < group_count; ++i)
                    {
                        const uint32_t group_index = first_group + i;
                        if (static_cast<uint32_t>(pipeline->group_kinds[group_index]) == kind)
                        {
                            ordered_groups.push_back(group_index);
                            ++counts[kind];
                        }
                    }
                }
                if (counts[0] != 1)
                {
                    owner->fail("a native Vulkan TraceRay SBT allocation must contain exactly one ray-generation group");
                    return nullptr;
                }

                const uint64_t destination_begin = storage.offset +
                                                   static_cast<uint64_t>(used_groups) * record_stride;
                uint64_t offsets[4] = {0, 0, 0, 0};
                bool category_seen[4] = {false, false, false, false};
                for (size_t output_index = 0; output_index < ordered_groups.size(); ++output_index)
                {
                    const uint32_t source_group = ordered_groups[output_index];
                    const uint32_t kind = static_cast<uint32_t>(pipeline->group_kinds[source_group]);
                    uint64_t destination_offset = 0;
                    uint64_t source_offset = 0;
                    if (!checkedAdd(destination_begin, output_index * record_stride, destination_offset) ||
                        !checkedMul(source_group, owner->rt_properties_.shaderGroupHandleSize, source_offset) ||
                        destination_offset > storage.allocation_size ||
                        record_stride > storage.allocation_size - destination_offset ||
                        destination_offset > std::numeric_limits<size_t>::max() ||
                        source_offset > pipeline->group_handles.size() ||
                        owner->rt_properties_.shaderGroupHandleSize >
                            pipeline->group_handles.size() - static_cast<size_t>(source_offset))
                    {
                        owner->fail("Vulkan SBT source/destination range overflow");
                        return nullptr;
                    }
                    uint8_t *destination = static_cast<uint8_t *>(storage.rhi->mapped) +
                                           static_cast<size_t>(destination_offset);
                    std::memset(destination, 0, static_cast<size_t>(record_stride));
                    std::memcpy(destination, pipeline->group_handles.data() + static_cast<size_t>(source_offset),
                                owner->rt_properties_.shaderGroupHandleSize);
                    if (!category_seen[kind])
                    {
                        offsets[kind] = destination_offset;
                        category_seen[kind] = true;
                    }
                }
                if (!owner->flushBuffer(storage)) return nullptr;

                std::unique_ptr<VulkanShaderBindingTable> table(
                    new (std::nothrow) VulkanShaderBindingTable());
                if (!table)
                {
                    owner->fail("out of memory allocating Vulkan SBT table");
                    return nullptr;
                }
                table->pool = this;
                table->pipeline = pipeline;
                table->storage = storage.rhi;
                table->base_address = storage.address + static_cast<uint64_t>(used_groups) * record_stride;
                for (uint32_t i = 0; i < 4; ++i)
                {
                    table->offsets[i] = offsets[i];
                    table->counts[i] = counts[i];
                }
                table->record_stride = record_stride;
                table->group_count = group_count;
                used_groups += group_count;
                allocations.push_back(std::move(table));
                return allocations.back().get();
            }

            void VulkanSBTPool::reset()
            {
                if (!owner) return;
                owner->error_.clear();
                if (!owner->requireHardware()) return;
                if (!owner->ownsPool(this))
                {
                    owner->fail("SBT reset received a foreign/destroyed pool");
                    return;
                }
                // Previously recorded traces can still read this pool's storage.
                if (!owner->waitIdle()) return;
                allocations.clear();
                used_groups = 0;
            }

            bool VulkanRayTracing::destroyPool(VulkanSBTPool *pool, bool force)
            {
                if (!ownsPool(pool)) return fail("DestroyShaderBindingTablePool received a foreign/destroyed pool");
                const bool idle = waitIdle();
                if (!idle && !force) return false;
                pools_.erase(std::remove(pools_.begin(), pools_.end(), pool), pools_.end());
                destroyBuffer(pool->storage);
                delete pool;
                return idle;
            }

            void VulkanRayTracing::DestroyShaderBindingTablePool(RHIShaderBindingTablePool *base)
            {
                error_.clear();
                auto *pool = static_cast<VulkanSBTPool *>(base);
                if (!pool) return;
                destroyPool(pool);
            }

            bool VulkanRayTracing::recordTrace(RHICommandBuffer *cmd, RHIRayTracingPipeline *base,
                                               RHIShaderBindingTable *sbt_base,
                                               const RayDispatchDesc &dispatch, bool indirect)
            {
                error_.clear();
                if (!requireHardware()) return false;
                auto *pipeline = static_cast<VulkanRayTracingPipeline *>(base);
                auto *sbt = static_cast<VulkanShaderBindingTable *>(sbt_base);
                VkCommandBufferRHI *native_cmd = commandBuffer(cmd);
                if (!native_cmd) return false;
                if (!ownsPipeline(pipeline) || !pipeline->handle || !pipeline->layout)
                    return fail("TraceRay/RayQueue received a null/foreign Vulkan RT pipeline");
                if (!sbt || !ownsPool(sbt->pool) || sbt->pipeline != pipeline || sbt->storage != sbt->pool->storage.rhi)
                    return fail("TraceRay/RayQueue SBT does not belong to the supplied pipeline/pool");
                const auto allocation = std::find_if(sbt->pool->allocations.begin(), sbt->pool->allocations.end(),
                                                     [sbt](const std::unique_ptr<VulkanShaderBindingTable> &candidate)
                                                     { return candidate.get() == sbt; });
                if (allocation == sbt->pool->allocations.end() || sbt->counts[0] != 1)
                    return fail("TraceRay/RayQueue received a reset or invalid SBT allocation");

                if (dispatch.set_count)
                {
                    if (!dispatch.sets || dispatch.set_count > pipeline->layout->set_layouts.size())
                        return fail("Vulkan RT descriptor-set array is null or exceeds the pipeline layout");
                }
                std::vector<VkDescriptorSet> descriptor_sets(dispatch.set_count);
                for (uint32_t i = 0; i < dispatch.set_count; ++i)
                {
                    auto *set = static_cast<VkDescriptorSetRHI *>(dispatch.sets[i]);
                    if (!set || set->device != device_ || set->layout_obj != pipeline->layout || !set->set)
                        return fail("Vulkan RT descriptor set is null, foreign, or uses an incompatible layout");
                    descriptor_sets[i] = set->set;
                }
                if (dispatch.push_constant_size)
                {
                    if (!dispatch.push_constants || dispatch.push_constant_size % 4 != 0 ||
                        pipeline->layout->push_ranges.empty() ||
                        dispatch.push_constant_size > pipeline->description.resource_layout.push_constant_size)
                    {
                        return fail("invalid Vulkan RT push-constant data/range");
                    }
                }

                VkStridedDeviceAddressRegionKHR regions[4]{};
                const VkDeviceAddress sbt_base_address = bufferAddress(sbt->pool->storage.rhi);
                if (!sbt_base_address) return false;
                for (uint32_t i = 0; i < 4; ++i)
                {
                    if (!sbt->counts[i]) continue;
                    uint64_t address = 0;
                    uint64_t size = 0;
                    if (!checkedAdd(sbt_base_address, sbt->offsets[i], address) ||
                        !checkedMul(sbt->counts[i], sbt->record_stride, size) ||
                        address % rt_properties_.shaderGroupBaseAlignment != 0 ||
                        sbt->record_stride % rt_properties_.shaderGroupHandleAlignment != 0 ||
                        sbt->record_stride > rt_properties_.maxShaderGroupStride)
                    {
                        return fail("Vulkan SBT region address/stride/size is invalid");
                    }
                    regions[i].deviceAddress = address;
                    regions[i].stride = sbt->record_stride;
                    regions[i].size = size;
                }

                vkCmdBindPipeline(native_cmd->cmd, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, pipeline->handle);
                if (dispatch.set_count)
                {
                    vkCmdBindDescriptorSets(native_cmd->cmd, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR,
                                            pipeline->layout->pipeline_layout, 0, dispatch.set_count,
                                            descriptor_sets.data(), 0, nullptr);
                }
                if (dispatch.push_constant_size)
                {
                    vkCmdPushConstants(native_cmd->cmd, pipeline->layout->pipeline_layout,
                                       pipeline->layout->push_ranges[0].stageFlags, 0,
                                       dispatch.push_constant_size, dispatch.push_constants);
                }

                VkBufferMemoryBarrier sbt_barrier{};
                sbt_barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
                sbt_barrier.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
                sbt_barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
                sbt_barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                sbt_barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                sbt_barrier.buffer = sbt->pool->storage.rhi->buffer;
                sbt_barrier.offset = 0;
                sbt_barrier.size = VK_WHOLE_SIZE;
                vkCmdPipelineBarrier(native_cmd->cmd, VK_PIPELINE_STAGE_HOST_BIT,
                                     VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR,
                                     0, 0, nullptr, 1, &sbt_barrier, 0, nullptr);

                if (!indirect)
                {
                    if (dispatch.indirect_buffer)
                        return fail("TraceRay received an indirect buffer; call RayQueue for indirect tracing");
                    if (!dispatch.width || !dispatch.height || !dispatch.depth)
                        return fail("TraceRay dimensions must all be non-zero");
                    uint64_t invocations = dispatch.width;
                    if (invocations > max_ray_dispatch_invocation_count_ / dispatch.height)
                        return fail("TraceRay width*height exceeds maxRayDispatchInvocationCount");
                    invocations *= dispatch.height;
                    if (invocations > max_ray_dispatch_invocation_count_ / dispatch.depth)
                        return fail("TraceRay invocation count exceeds maxRayDispatchInvocationCount");
                    vk_.cmdTraceRays(native_cmd->cmd, &regions[0], &regions[1], &regions[2], &regions[3],
                                     dispatch.width, dispatch.height, dispatch.depth);
                    return true;
                }

                if (!capabilities_.ray_queue || !vk_.cmdTraceRaysIndirect)
                    return fail("RayQueue indirect tracing is unavailable: rayTracingPipelineTraceRaysIndirect is not enabled/loaded");
                auto *indirect_buffer = static_cast<VkBufferRHI *>(dispatch.indirect_buffer);
                if (!indirect_buffer || !indirect_buffer->buffer)
                    return fail("RayQueue requires a non-null indirect buffer; it never substitutes a direct trace");
                if (!(indirect_buffer->desc_.usage & (uint32_t)BufferUsageFlagBits::Indirect) ||
                    dispatch.indirect_offset % alignof(VkTraceRaysIndirectCommandKHR) != 0 ||
                    dispatch.indirect_offset > indirect_buffer->desc_.size ||
                    sizeof(VkTraceRaysIndirectCommandKHR) >
                        indirect_buffer->desc_.size - dispatch.indirect_offset)
                {
                    return fail("RayQueue indirect buffer usage, alignment or 12-byte range is invalid");
                }
                const VkDeviceAddress indirect_base = bufferAddress(indirect_buffer);
                if (!indirect_base) return false;
                uint64_t indirect_address = 0;
                if (!checkedAdd(indirect_base, dispatch.indirect_offset, indirect_address))
                    return fail("RayQueue indirect device address overflow");
                if (indirect_address % alignof(VkTraceRaysIndirectCommandKHR) != 0)
                    return fail("RayQueue absolute indirect device address is misaligned");
                VkBufferMemoryBarrier indirect_barrier{};
                indirect_barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
                indirect_barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_HOST_WRITE_BIT;
                indirect_barrier.dstAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
                indirect_barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                indirect_barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                indirect_barrier.buffer = indirect_buffer->buffer;
                indirect_barrier.offset = dispatch.indirect_offset;
                indirect_barrier.size = sizeof(VkTraceRaysIndirectCommandKHR);
                vkCmdPipelineBarrier(native_cmd->cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT,
                                     VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
                                     0, 0, nullptr, 1, &indirect_barrier, 0, nullptr);
                vk_.cmdTraceRaysIndirect(native_cmd->cmd, &regions[0], &regions[1], &regions[2], &regions[3],
                                         indirect_address);
                return true;
            }

            bool VulkanRayTracing::TraceRay(RHICommandBuffer *cmd, RHIRayTracingPipeline *pipeline,
                                            RHIShaderBindingTable *sbt, const RayDispatchDesc &dispatch)
            {
                return recordTrace(cmd, pipeline, sbt, dispatch, false);
            }

            bool VulkanRayTracing::RayQueue(RHICommandBuffer *cmd, RHIRayTracingPipeline *pipeline,
                                            RHIShaderBindingTable *sbt, const RayDispatchDesc &dispatch)
            {
                return recordTrace(cmd, pipeline, sbt, dispatch, true);
            }

            bool VulkanRayTracing::RayQuery(const RHIAccelerationStructure *, const RT::Ray &, RT::Hit &)
            {
                error_.clear();
                if (!requireHardware()) return false;
                return fail("synchronous CPU RayQuery is unsupported: native Vulkan RT has no CPU BVH/readback reference; "
                            "use createSoftwareRayTracing for CPU reference queries");
            }

            bool VulkanRayTracing::RayAny(const RHIAccelerationStructure *, const RT::Ray &)
            {
                error_.clear();
                if (!requireHardware()) return false;
                return fail("synchronous CPU RayAny is unsupported: native Vulkan RT has no CPU BVH/readback reference; "
                            "use createSoftwareRayTracing for CPU reference queries");
            }

            VulkanRayTracing::~VulkanRayTracing()
            {
                if (!native_device_) return;
                while (!build_jobs_.empty())
                {
                    const RHIBuildTicket ticket = build_jobs_.begin()->first;
                    WaitForBuild(ticket);
                }
                waitIdle();
                while (!pools_.empty()) destroyPool(pools_.back(), true);
                while (!pipelines_.empty()) DestroyRayTracingPipeline(pipelines_.back());
                // TLAS objects own instance references, so destroy them before BLAS.
                for (int pass = 0; pass < 2; ++pass)
                {
                    for (size_t i = 0; i < structures_.size();)
                    {
                        VulkanAccelerationStructure *as = structures_[i];
                        const bool top = as->type() == AccelerationStructureType::TopLevel;
                        if ((pass == 0 && top) || (pass == 1 && !top))
                            destroyStructure(as, true);
                        else
                            ++i;
                    }
                }
                reclaimRetired(true);
                if (build_command_pool_)
                {
                    vkDestroyCommandPool(native_device_, build_command_pool_, nullptr);
                    build_command_pool_ = VK_NULL_HANDLE;
                }
            }

        } // namespace

        IRHIRayTracing *createVulkanRayTracing(VkDeviceRHI *device)
        {
            return new (std::nothrow) VulkanRayTracing(device);
        }

    } // namespace RHI
} // namespace Genesis
