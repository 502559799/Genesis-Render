/*
 * Genesis Render - upper hybrid raster + ray tracing pipeline implementation
 */
#include "renderer/hybrid_pipeline.hpp"
#include "renderer/render_scene.hpp"
#include "renderer/render_internal.hpp"
#include "hybrid_fragment_shaders.hpp"
#include "renderer/shaders/generated/hybrid_inline_query.hpp"

#include "foundation_layer/genesis_log.hpp"
#include "genesis_shaders_generated.h"
#include "resource/procedural_mesh.hpp"
#include "resource/resource_types.hpp"
#include "rhi/hybrid_scheduler.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <utility>

namespace Genesis
{
    namespace Render
    {
        namespace
        {
            struct FrameUBO
            {
                Math::Mat4 view_projection = Math::Mat4::identity();
            };
            struct TraceUBO
            {
                uint32_t sizes[4] = {0, 0, 0, 0};
                float camera[4] = {0, 0, 0, 1};
                float sky_view[4] = {};
                float sun[4] = {0, 1, 0, 1};
                float settings[4] = {0.8f, 0.9f, 7.0f, 0.0f};
            };
            struct DenoiseUBO
            {
                uint32_t sizes[4] = {0, 0, 0, 0};
                float settings[4] = {2, 8, 16, 0};
            };
            // std140 layout shared by the raster and query shaders.
            struct InstanceData
            {
                Math::Mat4 world, inverse;
                Math::Vec4 tint, material;
            };
            static_assert(sizeof(InstanceData) == 160);

            bool invertibleAffine(const Math::Mat4 &m)
            {
                for (float value : m.m) if (!std::isfinite(value)) return false;
                return m.m[3] == 0 && m.m[7] == 0 && m.m[11] == 0 && m.m[15] == 1 &&
                    std::abs(Math::dot(m.xAxis(), Math::cross(m.yAxis(), m.zAxis()))) > 1e-12f;
            }

            RHI::AccelerationStructureInstance packInstance(const Math::Mat4 &world, uint32_t index,
                                                            RHI::RHIAccelerationStructure *blas)
            {
                RHI::AccelerationStructureInstance result;
                result.blas = blas;
                result.instance_id = index;
                for (int row = 0; row < 3; ++row)
                    for (int col = 0; col < 4; ++col)
                        result.transform[row * 4 + col] = world.m[col * 4 + row];
                return result;
            }

            struct MaterialPush
            {
                float base_color[4] = {1, 1, 1, 1};
                float material[4] = {0, 0.5f, 0, 0};
            };
            struct DrawRange
            {
                uint32_t first_index = 0;
                uint32_t index_count = 0;
                MaterialPush material;
            };

            Math::Vec4 packMaterial(DrawRange &range, const HybridMaterialRange &surface)
            {
                std::memcpy(range.material.base_color, &surface.base_color, sizeof(range.material.base_color));
                range.material.material[0] = surface.metallic;
                range.material.material[1] = surface.roughness;
                range.material.material[2] = surface.checker ? 1.0f : 0.0f;
                Math::Vec4 color = surface.base_color;
                // Keep secondary-hit material parameters in one RGBA texel on every backend.
                auto unorm8 = [](float value) { return std::lround(std::clamp(value, 0.f, 1.f) * 255.f); };
                color.w = float(unorm8(surface.metallic) + 256 * unorm8(surface.roughness));
                if (surface.checker) color.w = -(1.0f + color.w);
                return color;
            }

            RHI::ResourceBinding binding(uint32_t slot, RHI::ResourceType type, RHI::ShaderStageFlags stages,
                                         const char *name)
            {
                RHI::ResourceBinding out;
                out.set = 0;
                out.binding = slot;
                out.type = type;
                out.stages = stages;
                out.name = name;
                return out;
            }

            // Fullscreen fallback for hardware with texture buffers and MRTs (GL 4.1).
            // Geometry and the BVH remain in their original GPU allocations.
            struct FragmentPass
            {
                RHI::RHIResourceLayout *layout = nullptr;
                RHI::RHIPipeline *pipeline = nullptr;
                RHI::RHIDescriptorSet *set = nullptr;
                RHI::RHIRenderPass *pass = nullptr;
                RHI::RHIFramebuffer *framebuffer = nullptr;

                bool initialize(RHI::RHIDevice *device, const char *name, const char *source,
                                RHI::PixelFormat format, const char *uniform,
                                std::initializer_list<const char *> inputs, bool has_instances = false)
                {
                    RHI::ResourceLayoutDesc resources;
                    const auto frag = (uint32_t)RHI::ShaderStageFlagBits::Fragment;
                    resources.bindings.push_back(binding(0, RHI::ResourceType::UniformBuffer, frag, uniform));
                    for (auto input : inputs)
                        resources.bindings.push_back(binding((uint32_t)resources.bindings.size(),
                            RHI::ResourceType::CombinedImageSampler, frag, input));
                    if (has_instances)
                        resources.bindings.push_back(binding(13, RHI::ResourceType::UniformBuffer, frag, "HybridInstances"));
                    layout = device->createResourceLayout(resources);
                    RHI::PipelineDesc desc;
                    desc.name = name;
                    desc.resource_layout = resources;
                    desc.color_formats[0] = format;
                    desc.color_format_count = 1;
                    desc.depth_stencil.depth_test = desc.depth_stencil.depth_write = false;
                    desc.rasterizer.cull_mode = RHI::CullMode::None;
                    desc.shaders = {{RHI::ShaderStageFlagBits::Vertex, RHI::ShaderCodeType::GlslSource,
                                     FragmentShader::vertex, sizeof(FragmentShader::vertex)-1},
                                    {RHI::ShaderStageFlagBits::Fragment, RHI::ShaderCodeType::GlslSource,
                                     source, std::strlen(source)}};
                    pipeline = device->createPipeline(desc);
                    RHI::RenderPassDesc rp;
                    rp.attachment_count = 1;
                    rp.attachments[0].format = format;
                    rp.attachments[0].load_op = RHI::LoadOp::DontCare;
                    rp.attachments[0].store_op = RHI::StoreOp::Store;
                    rp.attachments[0].final_layout = RHI::TextureLayout::ColorAttachmentOptimal;
                    pass = device->createRenderPass(rp);
                    return layout && pipeline && pass;
                }

                bool bind(RHI::RHIDevice *device, RHI::RHITexture *target, RHI::RHIBuffer *uniform,
                          std::initializer_list<RHI::RHITexture *> inputs, RHI::RHIBuffer *instances = nullptr)
                {
                    if (!target || !uniform) return false;
                    RHI::FramebufferDesc fb;
                    fb.width = target->width();
                    fb.height = target->height();
                    fb.render_pass = pass->desc();
                    fb.attachments = {{target, 0, 0}};
                    framebuffer = device->createFramebuffer(fb);
                    set = device->createDescriptorSet(layout);
                    if (!set || !framebuffer) return false;
                    RHI::DescriptorBufferInfo buffer{uniform, 0, uniform->size()};
                    RHI::WriteDescriptorSet w;
                    w.type = RHI::ResourceType::UniformBuffer;
                    w.buffer_info = &buffer;
                    set->write(&w, 1);
                    for (auto texture : inputs)
                    {
                        if (!texture) return false;
                        RHI::DescriptorImageInfo img;
                        img.texture = texture;
                        w.binding++;
                        w.type = RHI::ResourceType::CombinedImageSampler;
                        w.buffer_info = nullptr;
                        w.image_info = &img;
                        set->write(&w, 1);
                    }
                    if (instances)
                    {
                        buffer = {instances, 0, instances->size()};
                        w.binding = 13;
                        w.type = RHI::ResourceType::UniformBuffer;
                        w.image_info = nullptr;
                        w.buffer_info = &buffer;
                        set->write(&w, 1);
                    }
                    return true;
                }

                void draw(RHI::RHICommandBuffer *cmd, uint32_t width, uint32_t height)
                {
                    cmd->beginRenderPass(pass, framebuffer, {});
                    cmd->bindPipeline(pipeline);
                    cmd->bindDescriptorSets(pipeline, &set, 1, nullptr, 0);
                    cmd->setViewport({0, 0, (float)width, (float)height, 0, 1});
                    cmd->setScissor({0, 0, width, height});
                    cmd->draw(3);
                    cmd->endRenderPass();
                }

                void releaseTargets(RHI::RHIDevice *device)
                {
                    if (set) device->destroyDescriptorSet(set);
                    if (framebuffer) device->destroyFramebuffer(framebuffer);
                    set = nullptr;
                    framebuffer = nullptr;
                }

                void release(RHI::RHIDevice *device)
                {
                    pass = nullptr; // Render passes are interned and owned by the device.
                    if (pipeline) device->destroyPipeline(pipeline);
                    if (layout) device->destroyResourceLayout(layout);
                }
            };
        } // namespace

        struct HybridPipeline::Impl
        {
            RHI::RHIDevice *device = nullptr;
            RHI::IRHIRayTracing *rt = nullptr;
            uint32_t width = 0;
            uint32_t height = 0;
            std::string error;
            FragmentPass fragment_trace, fragment_denoise;
            RHI::RHITexture *geometry_views[7]{};
            RHI::RHITexture *raw_color = nullptr;
            bool pipelines_ready = false;
            bool fragment_query = false;
            bool native_query = false;
            RHI::Feature route;
            RHI::RHIPipeline *native_pipeline = nullptr;
            RHI::RHIResourceLayout *native_layout = nullptr;
            bool ready = false;
            bool last_record_ok = false;
            HybridRenderStats stats;

            std::unique_ptr<RenderScene> local_scene;
            RenderScene *scene = nullptr;
            std::vector<DrawRange> ranges;
            std::vector<InstanceData> instances;
            std::vector<RHI::AccelerationStructureInstance> rt_instances;
            RHI::RHIBuffer *instance_ubo = nullptr;
            RHI::IndexType index_type = RHI::IndexType::UInt32;
            RHI::RHIBuffer *vertex_buffer = nullptr;
            RHI::RHIBuffer *index_buffer = nullptr;
            uint32_t mesh_index = UINT32_MAX;
            RHI::RHIBuffer *primitive_material_buffer = nullptr;
            RHI::RHIAccelerationStructure *bottom_level = nullptr;
            RHI::RHIAccelerationStructure *top_level = nullptr;

            RHI::RHITexture *position = nullptr;
            RHI::RHITexture *normal = nullptr;
            RHI::RHITexture *albedo = nullptr;
            RHI::RHITexture *material = nullptr;
            RHI::RHITexture *depth = nullptr;
            RHI::RHITexture *output = nullptr;
            RHI::RHISampler *output_sampler = nullptr;
            RHI::RHIBuffer *raw_buffer = nullptr;
            RHI::RHIBuffer *tile_args = nullptr, *tile_reset = nullptr;
            RHI::RHIResourceLayout *tile_layout = nullptr;
            RHI::RHIPipeline *tile_pipeline = nullptr;
            RHI::RHIDescriptorSet *tile_set = nullptr;
            bool tile_init_failed = false;

            uint32_t tileCapacity() const
            {
                const uint64_t groups = uint64_t((width + 7) / 8) * ((height + 7) / 8);
                // The queue is one-dimensional. Stay within the portable per-axis limit.
                return groups <= 65535 ? uint32_t(groups) : 0;
            }
            RHI::RHIBuffer *final_buffer = nullptr;
            RHI::RHIRenderPass *gbuffer_pass = nullptr;
            RHI::RHIFramebuffer *gbuffer_framebuffer = nullptr;

            RHI::RHIBuffer *frame_ubo = nullptr;
            RHI::RHIBuffer *trace_ubo = nullptr;
            RHI::RHIBuffer *denoise_ubo = nullptr;
            RHI::RHIResourceLayout *gbuffer_layout = nullptr;
            RHI::RHIPipeline *gbuffer_pipeline = nullptr;
            RHI::RHIDescriptorSet *frame_set = nullptr;
            RHI::RHIRayTracingPipeline *trace_pipeline = nullptr;
            RHI::RHIShaderBindingTablePool *sbt_pool = nullptr;
            RHI::RHIShaderBindingTable *sbt = nullptr;
            RHI::RHIDescriptorSet *trace_set = nullptr;
            RHI::RHIResourceLayout *denoise_layout = nullptr;
            RHI::RHIPipeline *denoise_pipeline = nullptr;
            RHI::RHIDescriptorSet *denoise_set = nullptr;
            FrameUBO frame_data;
            TraceUBO trace_data;
            DenoiseUBO denoise_data;

            bool fail(const std::string &message)
            {
                error = message;
                GEN_LOG_ERROR("[Hybrid] %s", message.c_str());
                return false;
            }

            bool createGeometry(const HybridSceneMesh &geometry)
            {
                mesh_index = geometry.mesh_index;
                const GpuMesh *gpu = scene->mesh(mesh_index);
                if (!gpu || !gpu->hybrid_cpu_mesh || geometry.surfaces.empty())
                    return fail("hybrid geometry requires an uploaded mesh and indexed material ranges");
                const auto &mesh = *gpu->hybrid_cpu_mesh;
                uint32_t next = 0;
                std::vector<Math::Vec4> primitive_materials;
                for (const auto &surface : geometry.surfaces)
                {
                    if (surface.first_index != next || !surface.index_count || surface.index_count % 3 ||
                        surface.index_count > mesh.indices.size()-next)
                        return fail("hybrid surfaces must partition the triangle index stream");
                    DrawRange range;
                    range.first_index = next;
                    range.index_count = surface.index_count;
                    const auto color = packMaterial(range, surface);
                    ranges.push_back(range);
                    next += surface.index_count;
                    primitive_materials.insert(primitive_materials.end(), surface.index_count / 3, color);
                }
                if (next != mesh.indices.size()) return fail("hybrid material ranges leave unused primitives");
                if (!scene->buildHybridBLAS(geometry.mesh_index, !native_query)) return fail("failed to build scene-owned BLAS");
                vertex_buffer = gpu->vertex_buffer;
                index_buffer = gpu->index_buffer;
                index_type = gpu->index_type;
                bottom_level = gpu->blas;

                RHI::BufferDesc materials;
                materials.size = primitive_materials.size() * sizeof(Math::Vec4);
                materials.usage = (uint32_t)RHI::BufferUsageFlagBits::Storage |
                                  (uint32_t)RHI::BufferUsageFlagBits::TransferDst;
                materials.memory_usage = RHI::MemoryUsage::GpuOnly;
                materials.initial_data = primitive_materials.data();
                materials.initial_data_size = materials.size;
                materials.name = "hybrid.primitive_materials";
                primitive_material_buffer = device->createBuffer(materials);
                if (!vertex_buffer || !index_buffer || !primitive_material_buffer)
                    return fail("failed to create shared geometry buffers");

                if (geometry.instances.size() > HybridPipeline::maxInstances)
                    return fail("hybrid instance count exceeds the uniform table capacity");
                const auto appendInstance = [&](const HybridInstance &instance) {
                    if (!invertibleAffine(instance.transform)) return false;
                    rt_instances.push_back(packInstance(instance.transform, uint32_t(instances.size()), bottom_level));
                    instances.push_back({instance.transform, instance.transform.inversed(), instance.tint,
                                         {instance.metallic, instance.roughness, instance.checker, 0}});
                    return true;
                };
                if (geometry.instances.empty()) appendInstance(HybridInstance{});
                for (const auto &instance : geometry.instances)
                    if (!appendInstance(instance)) return fail("invalid hybrid instance transform");
                RHI::BufferDesc table;
                table.name = "hybrid.instances";
                table.size = sizeof(InstanceData) * HybridPipeline::maxInstances;
                table.usage = (uint32_t)RHI::BufferUsageFlagBits::Uniform;
                table.memory_usage = RHI::MemoryUsage::CpuToGpu;
                instance_ubo = device->createBuffer(table);
                if (!instance_ubo) return fail("failed to allocate shared instance table");
                device->writeBuffer(instance_ubo, instances.data(), instances.size() * sizeof(InstanceData));
                RHI::AccelerationStructureDesc tlas_desc;
                tlas_desc.type = RHI::AccelerationStructureType::TopLevel;
                tlas_desc.flags = (uint32_t)RHI::AccelerationStructureBuildFlagBits::AllowUpdate;
                tlas_desc.name = "hybrid.shared_tlas";
                tlas_desc.instances = rt_instances.data();
                tlas_desc.instance_count = stats.instances = uint32_t(instances.size());
                top_level = rt->CreateAccelerationStructure(tlas_desc);
                if (!top_level || !rt->BuildAccelStructure(nullptr, top_level))
                    return fail(std::string("TLAS build failed: ") + rt->lastError());

                stats.triangles = (uint32_t)mesh.indices.size() / 3;
                stats.draw_calls = (uint32_t)ranges.size();
                stats.shared_geometry_bytes = vertex_buffer->size() + index_buffer->size();
                stats.acceleration_metadata_bytes = bottom_level->sizeBytes() + top_level->sizeBytes();
                stats.hardware_ray_tracing = rt->capabilities().hardware_ray_tracing;
                return true;
            }

            bool createPipelines()
            {
                RHI::ResourceLayoutDesc frame_layout;
                frame_layout.name = "hybrid.gbuffer.layout";
                frame_layout.bindings.push_back(binding(0, RHI::ResourceType::UniformBuffer,
                                                        (uint32_t)RHI::ShaderStageFlagBits::Vertex, "HybridFrame"));
                frame_layout.bindings.push_back(binding(13, RHI::ResourceType::UniformBuffer,
                                                        (uint32_t)RHI::ShaderStageFlagBits::Vertex, "HybridInstances"));
                frame_layout.push_constant_size = sizeof(MaterialPush);
                frame_layout.push_constant_stages = (uint32_t)RHI::ShaderStageFlagBits::Fragment;
                gbuffer_layout = device->createResourceLayout(frame_layout);
                frame_ubo = device->createBuffer(RHI::BufferDesc{sizeof(FrameUBO),
                                                                 (uint32_t)RHI::BufferUsageFlagBits::Uniform,
                                                                 RHI::MemoryUsage::CpuToGpu, nullptr, 0, "hybrid.frame_ubo"});
                if (!gbuffer_layout || !frame_ubo) return fail("failed to allocate GBuffer uniforms");
                frame_set = device->createDescriptorSet(gbuffer_layout);
                if (!frame_set) return fail("failed to allocate GBuffer descriptor set");
                RHI::DescriptorBufferInfo frame_info{frame_ubo, 0, sizeof(FrameUBO)};
                RHI::WriteDescriptorSet frame_write;
                frame_write.binding = 0;
                frame_write.type = RHI::ResourceType::UniformBuffer;
                frame_write.buffer_info = &frame_info;
                frame_set->write(&frame_write, 1);
                frame_info = {instance_ubo, 0, instance_ubo->size()};
                frame_write.binding = 13;
                frame_set->write(&frame_write, 1);

                RHI::PipelineDesc gp;
                gp.name = "hybrid.gbuffer.pipeline";
                gp.shaders.resize(2);
                if (!detail::fillShaderStage("hybrid/gbuffer.vert", device->backend(), RHI::ShaderStageFlagBits::Vertex, gp.shaders[0]) ||
                    !detail::fillShaderStage("hybrid/gbuffer.frag", device->backend(), RHI::ShaderStageFlagBits::Fragment, gp.shaders[1]))
                    return fail("missing hybrid GBuffer shader");
                gp.vertex_layout = detail::meshVertexLayout();
                gp.rasterizer.cull_mode = RHI::CullMode::None;
                gp.depth_stencil.depth_test = true;
                gp.depth_stencil.depth_write = true;
                gp.resource_layout = frame_layout;
                gp.color_formats[0] = RHI::PixelFormat::RGBA16_SFLOAT;
                gp.color_formats[1] = RHI::PixelFormat::RGBA16_SFLOAT;
                gp.color_formats[2] = RHI::PixelFormat::RGBA8_UNORM;
                gp.color_formats[3] = RHI::PixelFormat::RGBA8_UNORM;
                gp.color_format_count = 4;
                gp.depth_format = device->info().depth_format;
                gp.blend.attachment_count = 4;
                gbuffer_pipeline = device->createPipeline(gp);
                if (!gbuffer_layout || !gbuffer_pipeline || !frame_set) return fail("failed to create GBuffer pipeline");

                RHI::SamplerDesc sampler_desc;
                sampler_desc.min_filter = sampler_desc.mag_filter = RHI::FilterMode::Linear;
                sampler_desc.address_u = sampler_desc.address_v = RHI::AddressMode::ClampToEdge;
                sampler_desc.name = "hybrid.output_sampler";
                output_sampler = device->createSampler(sampler_desc);
                trace_ubo = device->createBuffer(RHI::BufferDesc{sizeof(TraceUBO),
                                                                 (uint32_t)RHI::BufferUsageFlagBits::Uniform,
                                                                 RHI::MemoryUsage::CpuToGpu, nullptr, 0, "hybrid.trace_ubo"});
                denoise_ubo = device->createBuffer(RHI::BufferDesc{sizeof(DenoiseUBO),
                                                                   (uint32_t)RHI::BufferUsageFlagBits::Uniform,
                                                                   RHI::MemoryUsage::CpuToGpu, nullptr, 0, "hybrid.denoise_ubo"});
                if (!output_sampler || !trace_ubo || !denoise_ubo) return fail("failed to create hybrid uniforms");
                if (fragment_query)
                {
                    using PF = RHI::PixelFormat;
                    geometry_views[0] = device->createTexelBufferView(vertex_buffer, PF::R32_SFLOAT);
                    geometry_views[1] = device->createTexelBufferView(index_buffer, PF::R32_UINT);
                    geometry_views[2] = device->createTexelBufferView(bottom_level->metadataBuffer(), PF::RGBA32_UINT);
                    geometry_views[3] = device->createTexelBufferView(bottom_level->primitiveBuffer(), PF::R32_UINT);
                    geometry_views[4] = device->createTexelBufferView(primitive_material_buffer, PF::RGBA32_SFLOAT);
                    geometry_views[5] = device->createTexelBufferView(top_level->metadataBuffer(), PF::RGBA32_UINT);
                    geometry_views[6] = device->createTexelBufferView(top_level->primitiveBuffer(), PF::R32_UINT);
                    return (fragment_trace.initialize(device, "hybrid.fragment_query", FragmentShader::rayquery,
                                PF::RGBA16_SFLOAT, "HybridTraceParams", {"vertex_data", "index_words", "bvh_nodes",
                                "primitive_ids", "primitive_colors", "u_gbuffer_position", "u_gbuffer_normal",
                                "u_gbuffer_albedo", "u_gbuffer_material", "tlas_nodes", "instance_order"}, true) &&
                            fragment_denoise.initialize(device, "hybrid.fragment_denoise", FragmentShader::denoise,
                                PF::RGBA8_UNORM, "HybridDenoiseParams",
                                {"raw_color", "u_denoise_position", "u_denoise_normal"}))
                           || fail("failed to create hybrid fullscreen pipelines");
                }
                RHI::ResourceLayoutDesc trace_layout;
                trace_layout.name = "hybrid.trace.layout";
                const RHI::ShaderStageFlags compute_stage = (uint32_t)RHI::ShaderStageFlagBits::Compute;
                trace_layout.bindings = {
                    binding(0, RHI::ResourceType::UniformBuffer, compute_stage, "HybridTraceParams"),
                    binding(1, RHI::ResourceType::StorageBuffer, compute_stage, "HybridVertices"),
                    binding(2, RHI::ResourceType::StorageBuffer, compute_stage, "HybridIndices"),
                    binding(3, RHI::ResourceType::StorageBuffer, compute_stage, "HybridBVHNodes"),
                    binding(4, RHI::ResourceType::StorageBuffer, compute_stage, "HybridPrimitiveOrder"),
                    binding(5, RHI::ResourceType::StorageBuffer, compute_stage, "HybridRawOutput"),
                    binding(6, RHI::ResourceType::CombinedImageSampler, compute_stage, "u_gbuffer_position"),
                    binding(7, RHI::ResourceType::CombinedImageSampler, compute_stage, "u_gbuffer_normal"),
                    binding(8, RHI::ResourceType::CombinedImageSampler, compute_stage, "u_gbuffer_albedo"),
                    binding(9, RHI::ResourceType::CombinedImageSampler, compute_stage, "u_gbuffer_material"),
                    binding(10, RHI::ResourceType::StorageBuffer, compute_stage, "HybridPrimitiveMaterials"),
                    binding(13, RHI::ResourceType::UniformBuffer, compute_stage, "HybridInstances")};
                if (!native_query)
                {
                    trace_layout.bindings.push_back(binding(11, RHI::ResourceType::StorageBuffer, compute_stage, "HybridTLASNodes"));
                    trace_layout.bindings.push_back(binding(12, RHI::ResourceType::StorageBuffer, compute_stage, "HybridInstanceOrder"));
                }

                RHI::RayTracingPipelineDesc rtp;
                rtp.name = "hybrid.trace.pipeline";
                rtp.resource_layout = trace_layout;
                rtp.max_recursion_depth = 2;
                rtp.fallback_compute.name = "hybrid.rayquery.compute";
                rtp.fallback_compute.is_compute = true;
                rtp.fallback_compute.compute_workgroup_x = 8;
                rtp.fallback_compute.compute_workgroup_y = 8;
                rtp.fallback_compute.shaders.resize(1);
                if (!detail::fillShaderStage("hybrid/rayquery.comp", device->backend(), RHI::ShaderStageFlagBits::Compute, rtp.fallback_compute.shaders[0]))
                    return fail("missing hybrid rayquery shader");
                if (native_query)
                {
                    auto &bindings = trace_layout.bindings;
                    bindings.erase(std::remove_if(bindings.begin(), bindings.end(), [](const auto &entry)
                    {
                        return entry.binding == 3 || entry.binding == 4;
                    }), bindings.end());
                    bindings.push_back(binding(3, RHI::ResourceType::AccelerationStructure, compute_stage, "scene_as"));
                    auto desc = rtp.fallback_compute;
                    desc.name = "hybrid.native_inline_query";
                    desc.resource_layout = trace_layout;
                    auto &kernel = desc.shaders.front();
                    kernel.requires_inline_ray_query = true;
                    if (device->backend() == RHI::BackendType::Metal)
                    {
                        kernel.code = Shaders::InlineQuery::metal;
                        kernel.code_size = sizeof(Shaders::InlineQuery::metal)-1;
                    }
                    else
                    {
                        kernel.code = Shaders::InlineQuery::spirv;
                        kernel.code_size = sizeof(Shaders::InlineQuery::spirv);
                    }
                    native_layout = device->createResourceLayout(trace_layout);
                    native_pipeline = device->createPipeline(desc);
                    if (!native_layout || !native_pipeline) return fail("failed to create inline ray query PSO");
                }
                else
                {
                    trace_pipeline = rt->CreateRayTracingPipeline(rtp);
                    if (!trace_pipeline) return fail(std::string("failed to create trace pipeline: ") + rt->lastError());
                    sbt_pool = rt->CreateShaderBindingTablePool(trace_pipeline, 1);
                    sbt = sbt_pool ? sbt_pool->allocate(0, 1) : nullptr;
                    trace_set = device->createDescriptorSet(trace_pipeline->resourceLayout());
                    if (!sbt || !trace_set) return fail("failed to create SBT pool or trace descriptor set");

                }

                RHI::ResourceLayoutDesc denoise_layout_desc;
                denoise_layout_desc.name = "hybrid.denoise.layout";
                denoise_layout_desc.bindings = {
                    binding(0, RHI::ResourceType::UniformBuffer, compute_stage, "HybridDenoiseParams"),
                    binding(1, RHI::ResourceType::StorageBuffer, compute_stage, "HybridDenoiseInput"),
                    binding(2, RHI::ResourceType::StorageBuffer, compute_stage, "HybridDenoiseOutput"),
                    binding(11, RHI::ResourceType::CombinedImageSampler, compute_stage, "u_denoise_position"),
                    binding(12, RHI::ResourceType::CombinedImageSampler, compute_stage, "u_denoise_normal")};
                denoise_layout = device->createResourceLayout(denoise_layout_desc);

                RHI::PipelineDesc dp;
                dp.name = "hybrid.denoise.pipeline";
                dp.is_compute = true;
                dp.compute_workgroup_x = dp.compute_workgroup_y = 8;
                dp.shaders.resize(1);
                if (!detail::fillShaderStage("hybrid/denoise.comp", device->backend(), RHI::ShaderStageFlagBits::Compute, dp.shaders[0]))
                    return fail("missing hybrid denoise shader");
                dp.resource_layout = denoise_layout_desc;
                denoise_pipeline = device->createPipeline(dp);
                denoise_set = device->createDescriptorSet(denoise_layout);
                if (!denoise_pipeline || !denoise_set) return fail("failed to create denoise pipeline");

                return output_sampler != nullptr;
            }

            RHI::RHITexture *texture(RHI::PixelFormat format, const char *name, bool depth_texture = false)
            {
                RHI::TextureDesc desc;
                desc.format = format;
                desc.width = width;
                desc.height = height;
                desc.usage = depth_texture ? (uint32_t)RHI::TextureUsageFlagBits::DepthStencil
                                           : (uint32_t)RHI::TextureUsageFlagBits::RenderTarget |
                                                 (uint32_t)RHI::TextureUsageFlagBits::Sampled;
                desc.name = name;
                return device->createTexture(desc);
            }

            bool createTargets()
            {
                position = texture(RHI::PixelFormat::RGBA16_SFLOAT, "hybrid.gbuffer.position");
                normal = texture(RHI::PixelFormat::RGBA16_SFLOAT, "hybrid.gbuffer.normal");
                albedo = texture(RHI::PixelFormat::RGBA8_UNORM, "hybrid.gbuffer.albedo");
                material = texture(RHI::PixelFormat::RGBA8_UNORM, "hybrid.gbuffer.material");
                depth = texture(device->info().depth_format, "hybrid.gbuffer.depth", true);
                RHI::TextureDesc out_desc;
                out_desc.format = RHI::PixelFormat::RGBA8_UNORM;
                out_desc.width = width;
                out_desc.height = height;
                out_desc.usage = (uint32_t)RHI::TextureUsageFlagBits::Sampled |
                                 (uint32_t)RHI::TextureUsageFlagBits::TransferSrc |
                                 (uint32_t)RHI::TextureUsageFlagBits::TransferDst;
                if (fragment_query) out_desc.usage |= (uint32_t)RHI::TextureUsageFlagBits::RenderTarget;
                out_desc.name = "hybrid.output";
                output = device->createTexture(out_desc);
                if (!position || !normal || !albedo || !material || !depth || !output)
                    return fail("failed to create hybrid render targets");

                RHI::RenderPassDesc pass_desc;
                pass_desc.name = "hybrid.gbuffer.pass";
                pass_desc.attachment_count = 5;
                const RHI::PixelFormat formats[4] = {RHI::PixelFormat::RGBA16_SFLOAT, RHI::PixelFormat::RGBA16_SFLOAT,
                                                     RHI::PixelFormat::RGBA8_UNORM, RHI::PixelFormat::RGBA8_UNORM};
                for (uint32_t i = 0; i < 4; ++i)
                {
                    pass_desc.attachments[i].format = formats[i];
                    pass_desc.attachments[i].load_op = RHI::LoadOp::Clear;
                    pass_desc.attachments[i].store_op = RHI::StoreOp::Store;
                    pass_desc.attachments[i].initial_layout = RHI::TextureLayout::Undefined;
                    pass_desc.attachments[i].final_layout = RHI::TextureLayout::ColorAttachmentOptimal;
                }
                pass_desc.attachments[4].format = device->info().depth_format;
                pass_desc.attachments[4].is_depth_stencil = true;
                pass_desc.attachments[4].load_op = RHI::LoadOp::Clear;
                pass_desc.attachments[4].store_op = RHI::StoreOp::Store;
                pass_desc.attachments[4].initial_layout = RHI::TextureLayout::Undefined;
                pass_desc.attachments[4].final_layout = RHI::TextureLayout::DepthStencilAttachmentOptimal;
                gbuffer_pass = device->createRenderPass(pass_desc);
                RHI::FramebufferDesc fb_desc;
                fb_desc.name = "hybrid.gbuffer.framebuffer";
                fb_desc.render_pass = pass_desc;
                fb_desc.width = width;
                fb_desc.height = height;
                fb_desc.attachments = {{position, 0, 0}, {normal, 0, 0}, {albedo, 0, 0},
                                       {material, 0, 0}, {depth, 0, 0}};
                gbuffer_framebuffer = device->createFramebuffer(fb_desc);

                if (!gbuffer_pass || !gbuffer_framebuffer) return fail("failed to create GBuffer framebuffer");
                stats.width = width;
                stats.height = height;
                if (fragment_query)
                {
                    raw_color = texture(RHI::PixelFormat::RGBA16_SFLOAT, "hybrid.trace");
                    return (fragment_trace.bind(device, raw_color, trace_ubo, {geometry_views[0], geometry_views[1],
                                geometry_views[2], geometry_views[3], geometry_views[4], position, normal, albedo, material,
                                geometry_views[5], geometry_views[6]}, instance_ubo) &&
                            fragment_denoise.bind(device, output, denoise_ubo, {raw_color, position, normal}))
                           || fail("failed to bind hybrid fragment targets or geometry");
                }
                RHI::BufferDesc raw_desc;
                // Output colors first, followed by one disjoint vec4 per possible tile.
                raw_desc.size = (uint64_t(width) * height + tileCapacity()) * sizeof(float) * 4;
                raw_desc.usage = (uint32_t)RHI::BufferUsageFlagBits::Storage | (uint32_t)RHI::BufferUsageFlagBits::TransferSrc;
                raw_desc.memory_usage = RHI::MemoryUsage::GpuOnly;
                raw_desc.name = "hybrid.rt_raw";
                raw_buffer = device->createBuffer(raw_desc);
                RHI::BufferDesc final_desc;
                final_desc.size = (uint64_t)width * height * 4;
                final_desc.usage = (uint32_t)RHI::BufferUsageFlagBits::Storage |
                                   (uint32_t)RHI::BufferUsageFlagBits::TransferSrc;
                final_desc.memory_usage = RHI::MemoryUsage::GpuOnly;
                final_desc.name = "hybrid.rt_final";
                final_buffer = device->createBuffer(final_desc);
                if (!gbuffer_framebuffer || !raw_buffer || !final_buffer) return fail("failed to create hybrid pass resources");
                if (!trace_set) trace_set = device->createDescriptorSet(native_query ? native_layout : trace_pipeline->resourceLayout());
                if (!denoise_set) denoise_set = device->createDescriptorSet(denoise_layout);
                if (!trace_set || !denoise_set) return fail("failed to recreate size-dependent descriptor sets");
                writeDescriptors();
                stats.width = width;
                stats.height = height;
                return true;
            }

            void writeImage(std::vector<RHI::DescriptorImageInfo> &images, std::vector<RHI::WriteDescriptorSet> &writes,
                            uint32_t slot, RHI::RHITexture *tex)
            {
                RHI::DescriptorImageInfo info;
                info.texture = tex;
                info.sampler = output_sampler;
                info.layout = RHI::TextureLayout::ShaderReadOnlyOptimal;
                images.push_back(info);
                RHI::WriteDescriptorSet write;
                write.binding = slot;
                write.type = RHI::ResourceType::CombinedImageSampler;
                write.image_info = &images.back();
                writes.push_back(write);
            }

            void writeDescriptors()
            {
                auto bindBuffer = [&](uint32_t slot, RHI::RHIBuffer *buffer, RHI::ResourceType type)
                {
                    RHI::DescriptorBufferInfo info{buffer, 0, buffer->size()};
                    RHI::WriteDescriptorSet write;
                    write.binding = slot;
                    write.type = type;
                    write.buffer_info = &info;
                    trace_set->write(&write, 1);
                };
                bindBuffer(0, trace_ubo, RHI::ResourceType::UniformBuffer);
                bindBuffer(1, vertex_buffer, RHI::ResourceType::StorageBuffer);
                bindBuffer(2, index_buffer, RHI::ResourceType::StorageBuffer);
                if (native_query)
                {
                    RHI::DescriptorAccelerationStructureInfo info{top_level};
                    RHI::WriteDescriptorSet write;
                    write.binding = 3;
                    write.type = RHI::ResourceType::AccelerationStructure;
                    write.acceleration_structure_info = &info;
                    trace_set->write(&write, 1);
                }
                else
                {
                    bindBuffer(3, bottom_level->metadataBuffer(), RHI::ResourceType::StorageBuffer);
                    bindBuffer(4, bottom_level->primitiveBuffer(), RHI::ResourceType::StorageBuffer);
                    bindBuffer(11, top_level->metadataBuffer(), RHI::ResourceType::StorageBuffer);
                    bindBuffer(12, top_level->primitiveBuffer(), RHI::ResourceType::StorageBuffer);
                }
                bindBuffer(13, instance_ubo, RHI::ResourceType::UniformBuffer);
                bindBuffer(5, raw_buffer, RHI::ResourceType::StorageBuffer);
                bindBuffer(10, primitive_material_buffer, RHI::ResourceType::StorageBuffer);
                std::vector<RHI::DescriptorImageInfo> images;
                std::vector<RHI::WriteDescriptorSet> image_writes;
                writeImage(images, image_writes, 6, position);
                writeImage(images, image_writes, 7, normal);
                writeImage(images, image_writes, 8, albedo);
                writeImage(images, image_writes, 9, material);
                // Descriptor writes store pointers into the vector, so repair
                // them after all insertions and before passing them to the RHI.
                for (size_t i = 0; i < image_writes.size(); ++i) image_writes[i].image_info = &images[i];
                trace_set->write(image_writes.data(), (uint32_t)image_writes.size());

                RHI::DescriptorBufferInfo denoise_buffers[3] = {{denoise_ubo, 0, sizeof(DenoiseUBO)},
                                                                {raw_buffer, 0, raw_buffer->size()},
                                                                {final_buffer, 0, final_buffer->size()}};
                RHI::WriteDescriptorSet denoise_writes[5]{};
                for (uint32_t i = 0; i < 3; ++i)
                {
                    denoise_writes[i].binding = i;
                    denoise_writes[i].type = i == 0 ? RHI::ResourceType::UniformBuffer : RHI::ResourceType::StorageBuffer;
                    denoise_writes[i].buffer_info = &denoise_buffers[i];
                }
                RHI::DescriptorImageInfo denoise_images[2]{};
                denoise_images[0].texture = position;
                denoise_images[0].sampler = output_sampler;
                denoise_images[1].texture = normal;
                denoise_images[1].sampler = output_sampler;
                for (uint32_t i = 0; i < 2; ++i)
                {
                    denoise_writes[i + 3].binding = i + 11;
                    denoise_writes[i + 3].type = RHI::ResourceType::CombinedImageSampler;
                    denoise_writes[i + 3].image_info = &denoise_images[i];
                }
                denoise_set->write(denoise_writes, 5);
            }

            bool ensureTileQueue()
            {
                if (fragment_query || !tileCapacity() || tile_init_failed) return false;
                if (tile_set) return true;
                tile_init_failed = true;
                if (!tile_pipeline)
                {
                    using Type = RHI::ResourceType;
                    using Usage = RHI::BufferUsageFlagBits;
                    const uint32_t reset[] = {0, 1, 1};
                    tile_reset = device->createBuffer({sizeof(reset), uint32_t(Usage::TransferSrc),
                        RHI::MemoryUsage::CpuToGpu, reset, sizeof(reset), "hybrid.tile_reset"});
                    const auto flags = uint32_t(Usage::Indirect) | uint32_t(Usage::Storage) |
                                       uint32_t(Usage::TransferDst) | uint32_t(Usage::TransferSrc);
                    tile_args = device->createBuffer({sizeof(reset), flags, RHI::MemoryUsage::GpuOnly,
                                                      nullptr, 0, "hybrid.tile_args"});
                    if (!tile_args || !tile_reset) return false;
                    const auto stage = RHI::ShaderStageFlagBits::Compute;
                    const auto cs = uint32_t(stage);
                    RHI::PipelineDesc desc;
                    desc.name = "hybrid.classify_tiles";
                    desc.is_compute = true;
                    desc.compute_workgroup_x = desc.compute_workgroup_y = 8;
                    desc.shaders.resize(1);
                    if (!detail::fillShaderStage("hybrid/raytiles.comp", device->backend(), stage, desc.shaders[0]))
                        return false;
                    desc.resource_layout.name = "hybrid.classify_layout";
                    desc.resource_layout.bindings = {
                        binding(0, Type::UniformBuffer, cs, "HybridTraceParams"),
                        binding(1, Type::StorageBuffer, cs, "HybridIndirect"),
                        binding(5, Type::StorageBuffer, cs, "HybridRawOutput"),
                        binding(6, Type::CombinedImageSampler, cs, "u_gbuffer_position"),
                        binding(7, Type::CombinedImageSampler, cs, "u_gbuffer_normal"),
                        binding(8, Type::CombinedImageSampler, cs, "u_gbuffer_albedo"),
                        binding(9, Type::CombinedImageSampler, cs, "u_gbuffer_material")};
                    tile_layout = device->createResourceLayout(desc.resource_layout);
                    if (!tile_layout) return false;
                    tile_pipeline = device->createPipeline(desc);
                    if (!tile_pipeline) return false;
                }
                tile_set = device->createDescriptorSet(tile_layout);
                if (!tile_set) return false;
                RHI::DescriptorBufferInfo buffers[] = {{trace_ubo,0,trace_ubo->size()},
                    {tile_args,0,tile_args->size()}, {raw_buffer,0,raw_buffer->size()}};
                std::vector<RHI::DescriptorImageInfo> images;
                images.reserve(4);
                std::vector<RHI::WriteDescriptorSet> writes;
                writes.push_back({0,0,1,RHI::ResourceType::UniformBuffer,&buffers[0],nullptr});
                writes.push_back({1,0,1,RHI::ResourceType::StorageBuffer,&buffers[1],nullptr});
                writes.push_back({5,0,1,RHI::ResourceType::StorageBuffer,&buffers[2],nullptr});
                writeImage(images,writes,6,position);
                writeImage(images,writes,7,normal);
                writeImage(images,writes,8,albedo);
                writeImage(images,writes,9,material);
                tile_set->write(writes.data(), uint32_t(writes.size()));
                tile_init_failed = false;
                return true;
            }

            void updateUniforms(const Math::Vec3 &eye, const Math::Vec3 &target, float fov,
                                const HybridRenderSettings &settings)
            {
                Math::Mat4 view = Math::Mat4::lookAt(eye, target, Math::Vec3(0, 1, 0));
                Math::Mat4 projection = Math::Mat4::perspective(Math::toRadians(fov),
                                                                (float)width / std::max(1u, height), 0.05f, 100.0f,
                                                                device->info().clip_depth_zero_to_one);
                frame_data.view_projection = projection * view;
                trace_data.sizes[0] = denoise_data.sizes[0] = width;
                trace_data.sizes[1] = denoise_data.sizes[1] = height;
                trace_data.sizes[2] = 1; // non-empty BVH
                trace_data.sizes[3] = index_type == RHI::IndexType::UInt32 ? 1 : 0;
                stats.indirect = settings.ray_queue && ensureTileQueue();
                stats.tile_overlay = stats.indirect && settings.show_ray_tiles;
                stats.tile_capacity = stats.indirect ? tileCapacity() : 0;
                trace_data.camera[3] = stats.tile_overlay ? 3.f : stats.indirect ? 2.f : 1.f;
                trace_data.camera[0] = eye.x; trace_data.camera[1] = eye.y; trace_data.camera[2] = eye.z;
                const auto forward = Math::normalize(target - eye);
                const float tan_half_fov = std::tan(Math::toRadians(fov) * 0.5f);
                trace_data.sky_view[0] = forward.y;
                trace_data.sky_view[1] = std::sqrt(std::max(0.0f, 1.0f - forward.y * forward.y));
                trace_data.sky_view[2] = tan_half_fov * float(width) / height;
                trace_data.sky_view[3] = tan_half_fov;
                Math::Vec3 sun = Math::normalize(Math::Vec3(0.45f, 0.8f, 0.35f));
                trace_data.sun[0] = sun.x; trace_data.sun[1] = sun.y; trace_data.sun[2] = sun.z;
                trace_data.sun[3] = 1.05f;
                trace_data.settings[0] = settings.ao_radius;
                trace_data.settings[1] = settings.reflection_strength;
                trace_data.settings[2] = (float)((settings.shadows ? 1 : 0) |
                                                 (settings.ambient_occlusion ? 2 : 0) |
                                                 (settings.reflections ? 4 : 0) |
                                                 (settings.diffuse_gi ? 8 : 0));
                trace_data.settings[3] = settings.compare_raster ? 1.f : 0.f;
                denoise_data.settings[0] = settings.denoise ? 2.0f : 0.0f;
                device->writeBuffer(frame_ubo, &frame_data, sizeof(frame_data));
                device->writeBuffer(trace_ubo, &trace_data, sizeof(trace_data));
                device->writeBuffer(denoise_ubo, &denoise_data, sizeof(denoise_data));
            }

            void recordCommands(RHI::RHICommandBuffer *cmd, bool preview_trace = false)
            {
                last_record_ok = false;
                RHI::HybridScheduler scheduler(rt);
                RHI::PassDesc gbuffer_desc;
                gbuffer_desc.name = "GBuffer";
                gbuffer_desc.queue = RHI::RHIQueueClass::Graphics;
                gbuffer_desc.write_textures = {{position, RHI::TextureLayout::ColorAttachmentOptimal},
                                               {normal, RHI::TextureLayout::ColorAttachmentOptimal},
                                               {albedo, RHI::TextureLayout::ColorAttachmentOptimal},
                                               {material, RHI::TextureLayout::ColorAttachmentOptimal},
                                               {depth, RHI::TextureLayout::DepthStencilAttachmentOptimal}};
                RHI::PassDesc trace_desc;
                trace_desc.name = "Trace";
                trace_desc.queue = RHI::RHIQueueClass::RayTracing;
                trace_desc.read_textures = {{position, RHI::TextureLayout::ShaderReadOnlyOptimal},
                                            {normal, RHI::TextureLayout::ShaderReadOnlyOptimal},
                                            {albedo, RHI::TextureLayout::ShaderReadOnlyOptimal},
                                            {material, RHI::TextureLayout::ShaderReadOnlyOptimal}};
                trace_desc.read_buffers = {{vertex_buffer, RHI::BufferAccess::ShaderRead},
                                           {index_buffer, RHI::BufferAccess::ShaderRead},
                                           {primitive_material_buffer, RHI::BufferAccess::ShaderRead}};
                if (!native_query)
                {
                    trace_desc.read_buffers.push_back({top_level->metadataBuffer(), RHI::BufferAccess::ShaderRead});
                    trace_desc.read_buffers.push_back({top_level->primitiveBuffer(), RHI::BufferAccess::ShaderRead});
                    trace_desc.read_buffers.push_back({bottom_level->metadataBuffer(), RHI::BufferAccess::ShaderRead});
                    trace_desc.read_buffers.push_back({bottom_level->primitiveBuffer(), RHI::BufferAccess::ShaderRead});
                }
                trace_desc.write_buffers = {{raw_buffer, RHI::BufferAccess::ShaderWrite}};
                RHI::PassDesc denoise_desc;
                denoise_desc.name = "Denoise";
                denoise_desc.queue = RHI::RHIQueueClass::Compute;
                denoise_desc.read_textures = {{position, RHI::TextureLayout::ShaderReadOnlyOptimal},
                                              {normal, RHI::TextureLayout::ShaderReadOnlyOptimal}};
                denoise_desc.read_buffers = {{raw_buffer, RHI::BufferAccess::ShaderRead}};
                denoise_desc.write_buffers = {{final_buffer, RHI::BufferAccess::ShaderWrite}};
                RHI::PassDesc output_desc;
                output_desc.name = "OutputCopy";
                output_desc.queue = RHI::RHIQueueClass::Compute;
                output_desc.read_buffers = {{final_buffer, RHI::BufferAccess::TransferRead}};
                output_desc.write_textures = {{output, RHI::TextureLayout::TransferDstOptimal}};
                RHI::PassDesc readiness_desc;
                readiness_desc.name = "OutputReadiness";
                readiness_desc.queue = RHI::RHIQueueClass::Compute;
                readiness_desc.read_textures = {{output, RHI::TextureLayout::ShaderReadOnlyOptimal}};

                if (preview_trace && !fragment_query)
                {
                    if (!raw_color)
                    {
                        RHI::TextureDesc desc;
                        desc.width = width; desc.height = height;
                        desc.format = RHI::PixelFormat::RGBA32_SFLOAT;
                        desc.name = "hybrid.trace";
                        desc.usage = (uint32_t)RHI::TextureUsageFlagBits::TransferDst | (uint32_t)RHI::TextureUsageFlagBits::Sampled;
                        raw_color = device->createTexture(desc);
                    }
                    if (raw_color)
                    {
                        output_desc.read_buffers.push_back({raw_buffer, RHI::BufferAccess::TransferRead});
                        output_desc.write_textures.push_back({raw_color, RHI::TextureLayout::TransferDstOptimal});
                        readiness_desc.read_textures.push_back({raw_color, RHI::TextureLayout::ShaderReadOnlyOptimal});
                    }
                }
                if (fragment_query)
                {
                    trace_desc.queue = denoise_desc.queue = readiness_desc.queue = RHI::RHIQueueClass::Graphics;
                    trace_desc.write_buffers.clear();
                    trace_desc.write_textures = {{raw_color, RHI::TextureLayout::ColorAttachmentOptimal}};
                    denoise_desc.read_buffers.clear();
                    denoise_desc.write_buffers.clear();
                    denoise_desc.read_textures.push_back({raw_color, RHI::TextureLayout::ShaderReadOnlyOptimal});
                    denoise_desc.write_textures = {{output, RHI::TextureLayout::ColorAttachmentOptimal}};
                }
                auto *g = scheduler.addPass(gbuffer_desc);
                if (stats.indirect)
                {
                    using Access = RHI::BufferAccess;
                    RHI::PassDesc reset;
                    reset.name = "ResetRayQueue";
                    reset.read_buffers = {{tile_reset, Access::TransferRead}};
                    reset.write_buffers = {{tile_args, Access::TransferWrite}};
                    RHI::PassDesc classify;
                    classify.name = "ClassifyRayTiles";
                    classify.queue = RHI::RHIQueueClass::Compute;
                    classify.read_textures = trace_desc.read_textures;
                    classify.read_buffers = {{tile_args, Access::ShaderRead}};
                    classify.write_buffers = {{tile_args, Access::ShaderWrite}, {raw_buffer, Access::ShaderWrite}};
                    auto *clear = scheduler.addPass(reset);
                    auto *build = scheduler.addPass(classify);
                    if (!clear || !build)
                    {
                        error = scheduler.lastError();
                        return;
                    }
                    clear->begin(RHI::CommandBufferUsage::RenderFrame);
                    clear->copyBufferToBuffer(tile_reset, 0, tile_args, 0, tile_args->size());
                    clear->end();
                    build->begin(RHI::CommandBufferUsage::RenderFrame);
                    build->bindPipeline(tile_pipeline);
                    build->bindDescriptorSets(tile_pipeline, &tile_set, 1, nullptr, 0);
                    build->dispatch((width+7)/8, (height+7)/8, 1);
                    build->end();
                    trace_desc.name = "IndirectTrace";
                    trace_desc.read_buffers.push_back({tile_args, Access::IndirectCommandRead});
                    trace_desc.read_buffers.push_back({raw_buffer, Access::ShaderRead});
                }
                auto *t = scheduler.addPass(trace_desc);
                auto *d = scheduler.addPass(denoise_desc);
                auto *o = fragment_query ? nullptr : scheduler.addPass(output_desc);
                auto *r = scheduler.addPass(readiness_desc);
                if (!g || !t || !d || (!fragment_query && !o) || !r)
                {
                    error = scheduler.lastError();
                    return;
                }

                g->begin(RHI::CommandBufferUsage::RenderFrame);
                RHI::RenderPassBeginInfo begin;
                begin.clear_count = 5;
                begin.clears[0].color[3] = 0;
                begin.clears[1].color[3] = 0;
                begin.clears[2].color[3] = 0;
                begin.clears[3].color[3] = 0;
                begin.clears[4].depth = 1.0f;
                g->beginRenderPass(gbuffer_pass, gbuffer_framebuffer, begin);
                g->bindPipeline(gbuffer_pipeline);
                g->bindDescriptorSets(gbuffer_pipeline, &frame_set, 1, nullptr, 0);
                g->bindVertexBuffer(vertex_buffer);
                g->bindIndexBuffer(index_buffer, index_type);
                g->setViewport(RHI::Viewport{0, 0, (float)width, (float)height, 0, 1});
                g->setScissor(RHI::Rect2D{0, 0, width, height});
                for (const DrawRange &range : ranges)
                {
                    g->setPushConstants(&range.material, sizeof(range.material));
                    g->drawIndexed(range.index_count, range.first_index, 0, stats.instances);
                }
                g->endRenderPass();
                g->end();

                t->begin(RHI::CommandBufferUsage::RenderFrame);
                if (fragment_query)
                {
                    fragment_trace.draw(t, width, height);
                    t->end();
                    d->begin(RHI::CommandBufferUsage::RenderFrame);
                    fragment_denoise.draw(d, width, height);
                    d->end();
                }
                else
                {
                    RHI::RayDispatchDesc dispatch;
                    dispatch.width = width;
                    dispatch.height = height;
                    dispatch.sets = &trace_set;
                    dispatch.set_count = 1;
                    if (native_query)
                    {
                        t->bindPipeline(native_pipeline);
                        t->bindDescriptorSets(native_pipeline, &trace_set, 1, nullptr, 0);
                        if (stats.indirect)
                        {
                            if (!t->dispatchIndirect(tile_args, 0)) { error = "Cannot record indirect query"; return; }
                        }
                        else t->dispatch((width+7)/8, (height+7)/8, 1);
                    }
                    else if (stats.indirect)
                    {
                        dispatch.indirect_buffer = tile_args;
                        if (!t->rayQueue(trace_pipeline, sbt, dispatch)) { error = "Cannot record RayQueue"; return; }
                    }
                    else t->traceRay(trace_pipeline, sbt, dispatch);
                    t->end();

                    d->begin(RHI::CommandBufferUsage::RenderFrame);
                    d->bindPipeline(denoise_pipeline);
                    d->bindDescriptorSets(denoise_pipeline, &denoise_set, 1, nullptr, 0);
                    d->dispatch((width + 7) / 8, (height + 7) / 8, 1);
                    d->end();

                    o->begin(RHI::CommandBufferUsage::RenderFrame);
                    RHI::BufferImageCopy copy;
                    copy.width = width;
                    copy.height = height;
                    o->copyBufferToImage(final_buffer, output, copy);
                    if (preview_trace && raw_color) o->copyBufferToImage(raw_buffer, raw_color, copy);
                    o->end();
                }
                r->begin(RHI::CommandBufferUsage::RenderFrame);
                r->end();

                if (!scheduler.compile() || !scheduler.execute(cmd))
                {
                    error = scheduler.lastError();
                    return;
                }
                stats.ray_dispatches = 1;
                stats.denoise_dispatches = 1;
                stats.scheduler_passes = scheduler.stats().pass_count;
                stats.queue_switches = scheduler.stats().queue_switch_count;
                stats.automatic_barriers = scheduler.stats().automatic_buffer_barrier_count +
                                           scheduler.stats().automatic_texture_barrier_count;
                stats.cpu_readback_bytes = 0;
                last_record_ok = true;
            }

            void destroyTargets()
            {
                if (!device) return;
                // WebGPU rebuilds descriptor bindings on each write. Destroy
                // sets before their old size-dependent textures/buffers so no
                // rebuild can dereference a retired resource on any backend.
                if (tile_set) device->destroyDescriptorSet(tile_set);
                tile_set = nullptr;
                stats.indirect = stats.tile_overlay = false;
                stats.tile_capacity = 0;
                if (trace_set) device->destroyDescriptorSet(trace_set);
                if (denoise_set) device->destroyDescriptorSet(denoise_set);
                trace_set = nullptr;
                denoise_set = nullptr;
                fragment_trace.releaseTargets(device);
                fragment_denoise.releaseTargets(device);
                if (raw_color) device->destroyTexture(raw_color);
                raw_color = nullptr;
                if (gbuffer_framebuffer) device->destroyFramebuffer(gbuffer_framebuffer);
                // Other frame slots and graph nodes can share this cached pass.
                gbuffer_framebuffer = nullptr;
                gbuffer_pass = nullptr;
                for (RHI::RHITexture **tex : {&position, &normal, &albedo, &material, &depth, &output})
                {
                    if (*tex) device->destroyTexture(*tex);
                    *tex = nullptr;
                }
                if (raw_buffer) device->destroyBuffer(raw_buffer);
                if (final_buffer) device->destroyBuffer(final_buffer);
                raw_buffer = final_buffer = nullptr;
            }

            void shutdown()
            {
                if (!device) return;
                device->waitIdle();
                destroyTargets();
                if (tile_pipeline) device->destroyPipeline(tile_pipeline);
                if (tile_layout) device->destroyResourceLayout(tile_layout);
                if (tile_args) device->destroyBuffer(tile_args);
                if (tile_reset) device->destroyBuffer(tile_reset);
                fragment_trace.release(device);
                fragment_denoise.release(device);
                for (auto view : geometry_views)
                    if (view) device->destroyTexture(view);
                if (denoise_set) device->destroyDescriptorSet(denoise_set);
                if (denoise_pipeline) device->destroyPipeline(denoise_pipeline);
                if (denoise_layout) device->destroyResourceLayout(denoise_layout);
                if (denoise_ubo) device->destroyBuffer(denoise_ubo);
                if (trace_set) device->destroyDescriptorSet(trace_set);
                if (native_pipeline) device->destroyPipeline(native_pipeline);
                if (native_layout) device->destroyResourceLayout(native_layout);
                if (rt && sbt_pool) rt->DestroyShaderBindingTablePool(sbt_pool);
                if (rt && trace_pipeline) rt->DestroyRayTracingPipeline(trace_pipeline);
                if (trace_ubo) device->destroyBuffer(trace_ubo);
                if (frame_set) device->destroyDescriptorSet(frame_set);
                if (gbuffer_pipeline) device->destroyPipeline(gbuffer_pipeline);
                if (gbuffer_layout) device->destroyResourceLayout(gbuffer_layout);
                if (frame_ubo) device->destroyBuffer(frame_ubo);
                if (instance_ubo) device->destroyBuffer(instance_ubo);
                if (output_sampler) device->destroySampler(output_sampler);
                if (rt && top_level) rt->DestroyAccelerationStructure(top_level);

                if (primitive_material_buffer) device->destroyBuffer(primitive_material_buffer);
                local_scene.reset();
                denoise_set = nullptr; denoise_pipeline = nullptr; denoise_layout = nullptr; denoise_ubo = nullptr;
                trace_set = nullptr; sbt_pool = nullptr; sbt = nullptr; trace_pipeline = nullptr; trace_ubo = nullptr;
                frame_set = nullptr; gbuffer_pipeline = nullptr; gbuffer_layout = nullptr; frame_ubo = nullptr;
                output_sampler = nullptr; top_level = nullptr; bottom_level = nullptr;
                primitive_material_buffer = vertex_buffer = index_buffer = nullptr;
                device = nullptr;
                rt = nullptr;
            }
        };

        HybridPipeline::HybridPipeline() : impl_(std::make_unique<Impl>()) {}
        HybridPipeline::~HybridPipeline() { shutdown(); }

        bool HybridPipeline::initialize(RHI::RHIDevice *device, uint32_t width, uint32_t height, RenderScene *scene,
                                        const HybridSceneMesh *geometry)
        {
            shutdown();
            impl_ = std::make_unique<Impl>();
            if (!device || width < 16 || height < 16 ||
                width > device->info().max_texture_size || height > device->info().max_texture_size)
                return impl_->fail("Hybrid pipeline needs a device and a valid target size");
            impl_->device = device;
            const auto decision = RHI::selectHybrid(*device);
            impl_->route = decision.feature;
            if (decision.path == RHI::HybridPath::Unavailable) return impl_->fail(decision.feature.reason);
            impl_->native_query = decision.path == RHI::HybridPath::NativeInline;
            impl_->fragment_query = decision.path == RHI::HybridPath::FragmentBVH;
            impl_->rt = impl_->native_query ? device->rayTracing() : device->portableRayTracing();
            if (!impl_->rt) return impl_->fail("ray query provider unavailable");
            impl_->width = width;
            impl_->height = height;
            if (!scene) impl_->local_scene = std::make_unique<RenderScene>(device, nullptr, nullptr);
            impl_->scene = scene ? scene : impl_->local_scene.get();
            if (geometry && !scene) return impl_->fail("a shared mesh requires its owning scene");
            HybridSceneMesh sample;
            if (!geometry)
            {
                sample = uploadHybridShowcase(*impl_->scene);
                geometry = &sample;
            }
            return impl_->ready = (impl_->pipelines_ready = impl_->createGeometry(*geometry) && impl_->createPipelines()) && impl_->createTargets();
        }

        void HybridPipeline::shutdown()
        {
            if (impl_) impl_->shutdown();
        }

        bool HybridPipeline::setInstanceTransform(uint32_t index, const Math::Mat4 &world)
        {
            if (!available() || index >= impl_->instances.size() || !invertibleAffine(world)) return false;
            auto &entry = impl_->instances[index];
            if (!std::memcmp(entry.world.m, world.m, sizeof(world.m))) return true;
            auto next = impl_->rt_instances;
            next[index] = packInstance(world, index, impl_->bottom_level);
            impl_->device->waitIdle();
            if (!impl_->rt->UpdateTLAS(nullptr, impl_->top_level, next.data(), uint32_t(next.size()),
                                       RHI::AccelerationStructureBuildMode::Refit))
                return impl_->fail(impl_->rt->lastError());
            impl_->rt_instances.swap(next);
            entry.world = world;
            entry.inverse = world.inversed();
            impl_->device->writeBuffer(impl_->instance_ubo, &entry, sizeof(entry), index * sizeof(entry));
            return true;
        }

        bool HybridPipeline::updateFrameGeometry(const std::vector<VertexRange> &vertices,
                                                 const std::vector<HybridMaterialRange> &materials,
                                                 const Math::Mat4 *transform)
        {
            if (!available()) return false;
            auto &p = *impl_;
            auto *gpu = p.scene->mesh(p.mesh_index);
            if (!gpu || !gpu->hybrid_cpu_mesh || (transform && !invertibleAffine(*transform))) return false;
            for (const auto &change : materials)
            {
                auto it = std::find_if(p.ranges.begin(), p.ranges.end(), [&](const DrawRange &r) {
                    return r.first_index == change.first_index && r.index_count == change.index_count;
                });
                if (it == p.ranges.end()) return false;
                std::vector<Math::Vec4> pixels(change.index_count / 3, packMaterial(*it, change));
                p.device->writeBuffer(p.primitive_material_buffer, pixels.data(), pixels.size() * sizeof(Math::Vec4),
                                      (change.first_index / 3) * sizeof(Math::Vec4));
            }
            const auto &cpu = gpu->hybrid_cpu_mesh->vertices;
            for (const auto &range : vertices)
            {
                if (size_t(range.first) + range.count > cpu.size()) return false;
                p.device->writeBuffer(p.vertex_buffer, cpu.data() + range.first,
                                      range.count * sizeof(Vertex), range.first * sizeof(Vertex));
            }
            using RHI::AccelerationStructureBuildMode;
            if (!vertices.empty() && !p.rt->BuildAccelStructure(nullptr, p.bottom_level, AccelerationStructureBuildMode::Refit))
                return p.fail(p.rt->lastError());
            if (transform)
            {
                p.rt_instances[0] = packInstance(*transform, 0, p.bottom_level);
                p.instances[0].world = *transform;
                p.instances[0].inverse = transform->inversed();
                p.device->writeBuffer(p.instance_ubo, p.instances.data(), sizeof(InstanceData));
            }
            if ((!vertices.empty() || transform) &&
                !p.rt->UpdateTLAS(nullptr, p.top_level, p.rt_instances.data(), uint32_t(p.rt_instances.size()),
                                  AccelerationStructureBuildMode::Refit))
                return p.fail(p.rt->lastError());
            return true;
        }

        bool HybridPipeline::resize(uint32_t width, uint32_t height)
        {
            if (!impl_ || !impl_->device || !impl_->pipelines_ready || width < 16 || height < 16 ||
                width > impl_->device->info().max_texture_size || height > impl_->device->info().max_texture_size)
                return false;
            if (impl_->ready && impl_->width == width && impl_->height == height && impl_->output) return true;
            impl_->device->waitIdle();
            impl_->destroyTargets();
            const auto old_width = impl_->width, old_height = impl_->height;
            impl_->width = width;
            impl_->height = height;
            if ((impl_->ready = impl_->createTargets())) return true;
            const std::string failure = impl_->error;
            impl_->destroyTargets();
            impl_->width = old_width;
            impl_->height = old_height;
            impl_->ready = impl_->createTargets();
            impl_->error = failure;
            return false;
        }

        bool HybridPipeline::render(const Math::Vec3 &eye, const Math::Vec3 &target, float fov,
                                    const HybridRenderSettings &settings)
        {
            if (!available()) return false;
            const auto start = std::chrono::steady_clock::now();
            impl_->updateUniforms(eye, target, fov, settings);
            Impl *impl = impl_.get();
            impl_->device->submitImmediate([](RHI::RHICommandBuffer *cmd, void *user)
                                           { static_cast<Impl *>(user)->recordCommands(cmd); }, impl);
            impl_->stats.render_ms = std::chrono::duration<double, std::milli>(
                                         std::chrono::steady_clock::now() - start).count();
            return impl_->last_record_ok;
        }

        bool HybridPipeline::record(RHI::RHICommandBuffer *cmd, const Math::Vec3 &eye, const Math::Vec3 &target,
                                    float fov, const HybridRenderSettings &settings, bool preview_trace)
        {
            if (!available() || !cmd) return false;
            impl_->updateUniforms(eye, target, fov, settings);
            impl_->recordCommands(cmd, preview_trace);
            return impl_->last_record_ok;
        }

        std::vector<RHI::RHITexture *> HybridPipeline::previewTextures() const
        {
            if (!impl_) return {};
            return {impl_->position, impl_->normal, impl_->albedo, impl_->material, impl_->raw_color, impl_->output};
        }

        bool HybridPipeline::captureTileCount(uint32_t &count)
        {
            count = 0;
            if (!available() || !impl_->last_record_ok || !impl_->stats.indirect) return false;
            auto *device = impl_->device;
            auto *readback = device->createBuffer({12, uint32_t(RHI::BufferUsageFlagBits::TransferDst),
                RHI::MemoryUsage::GpuToCpu, nullptr, 0, "hybrid.tile_count"});
            if (!readback) return false;
            struct Copy { RHI::RHIBuffer *src, *dst; } copy{impl_->tile_args, readback};
            device->submitImmediate([](RHI::RHICommandBuffer *cmd, void *data) {
                auto &c = *static_cast<Copy *>(data);
                cmd->bufferBarrier(c.src, RHI::BufferAccess::ShaderWrite, RHI::BufferAccess::TransferRead);
                cmd->copyBufferToBuffer(c.src, 0, c.dst, 0, 12);
                cmd->bufferBarrier(c.dst, RHI::BufferAccess::TransferWrite, RHI::BufferAccess::HostRead);
            }, &copy);
            uint32_t args[3] = {};
            if (auto *ptr = readback->map(0, 12))
            {
                std::memcpy(args, ptr, 12);
                readback->unmap();
                impl_->stats.cpu_readback_bytes += 12;
            }
            device->destroyBuffer(readback);
            count = args[0];
            return args[1] == 1 && args[2] == 1 && count <= impl_->stats.tile_capacity;
        }

        bool HybridPipeline::capturePixels(std::vector<uint8_t> &rgba)
        {
            if (!available()) return false;
            rgba.resize((size_t)impl_->width * impl_->height * 4);
            RHI::RHICommandBuffer *cmd = impl_->device->createCommandBuffer(RHI::CommandBufferUsage::OneTimeSubmit);
            if (!cmd) return false;
            const bool ok = cmd->readImagePixels(impl_->output, 0, 0, rgba.data(), (uint32_t)rgba.size());
            impl_->device->destroyCommandBuffer(cmd);
            if (ok)
            {
                // The native offscreen attachment stores NDC y=-1 in row 0.
                // Diagnostic captures use the same top-down convention as
                // Engine::captureFrame and the PNG writer.
                std::vector<uint8_t> row((size_t)impl_->width * 4);
                const size_t stride = row.size();
                for (uint32_t y = 0; y < impl_->height / 2; ++y)
                {
                    uint8_t *top = rgba.data() + (size_t)y * stride;
                    uint8_t *bottom = rgba.data() + (size_t)(impl_->height - 1 - y) * stride;
                    std::memcpy(row.data(), top, stride);
                    std::memcpy(top, bottom, stride);
                    std::memcpy(bottom, row.data(), stride);
                }
                impl_->stats.cpu_readback_bytes += rgba.size();
            }
            return ok;
        }

        bool HybridPipeline::available() const { return impl_ && impl_->device && impl_->ready && impl_->output; }
        const char *HybridPipeline::lastError() const { return impl_ ? impl_->error.c_str() : "not initialized"; }
        RHI::RHITexture *HybridPipeline::outputTexture() const { return impl_ ? impl_->output : nullptr; }
        RHI::RHISampler *HybridPipeline::sampler() const { return impl_ ? impl_->output_sampler : nullptr; }
        RHI::RHITexture *HybridPipeline::gbufferPosition() const { return impl_ ? impl_->position : nullptr; }
        RHI::RHITexture *HybridPipeline::gbufferNormal() const { return impl_ ? impl_->normal : nullptr; }
        RHI::RHITexture *HybridPipeline::gbufferAlbedo() const { return impl_ ? impl_->albedo : nullptr; }
        RHI::RHITexture *HybridPipeline::gbufferMaterial() const { return impl_ ? impl_->material : nullptr; }
        RHI::RHIBuffer *HybridPipeline::sharedVertexBuffer() const { return impl_ ? impl_->vertex_buffer : nullptr; }
        RHI::RHIBuffer *HybridPipeline::sharedIndexBuffer() const { return impl_ ? impl_->index_buffer : nullptr; }
        RHI::RHIAccelerationStructure *HybridPipeline::blas() const { return impl_ ? impl_->bottom_level : nullptr; }
        RHI::RHIAccelerationStructure *HybridPipeline::tlas() const { return impl_ ? impl_->top_level : nullptr; }
        const HybridRenderStats &HybridPipeline::stats() const { return impl_->stats; }
        RHI::Feature HybridPipeline::selectedRoute() const { return impl_ ? impl_->route : RHI::Feature{}; }
        std::string HybridPipeline::backendName() const
        {
            if (!impl_ || !impl_->device) return "unavailable";
            return std::string(RHI::backendTypeName(impl_->device->backend())) +
                   (impl_->fragment_query ? " portable BVH fragment" : impl_->stats.hardware_ray_tracing ? " hardware RT" : " portable BVH compute");
        }

    } // namespace Render
} // namespace Genesis
