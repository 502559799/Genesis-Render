/*
 * Genesis Render - 4-Backend GPU Compute 3D Gaussian Splatting Pipeline implementation.
 */
#include "renderer/gaussian_splat_gpu.hpp"

#include "foundation_layer/genesis_log.hpp"
#include "genesis_shaders_generated.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Genesis
{
    namespace Gaussian
    {
        namespace
        {
            struct GpuSplat
            {
                float v0[4]; // pos.x, pos.y, pos.z, opacity
                float v1[4]; // color.r, color.g, color.b, 0.0
                float v2[4]; // cov3d[0..3]
                float v3[4]; // cov3d[4..5], max_scale, 0.0
            };
            static_assert(sizeof(GpuSplat) == 64, "GpuSplat must stay 64 bytes");

            struct GpuProjParams
            {
                float view_proj[16];
                float model[16];
                float cam_r0_fx[4];
                float cam_r1_fy[4];
                float cam_r2_cx[4];
                float cam_eye_cy[4];
                float w0_limx[4];
                float w1_limy[4];
                float w2_scale2[4];
                float eye_local_eps2d[4];
                float clip_params[4];
                float viewport_op[4];
                float tint[4];
                uint32_t counts[4];
            };
            static_assert(sizeof(GpuProjParams) == 320, "GpuProjParams must stay 320 bytes");

            RHI::ResourceBinding ssboBinding(uint32_t binding, const char *name)
            {
                RHI::ResourceBinding b;
                b.set = 0;
                b.binding = binding;
                b.type = RHI::ResourceType::StorageBuffer;
                b.stages = (uint32_t)RHI::ShaderStageFlagBits::Compute;
                b.name = name;
                return b;
            }

            RHI::ResourceBinding dynUboBinding(uint32_t binding, const char *name)
            {
                RHI::ResourceBinding b;
                b.set = 0;
                b.binding = binding;
                b.type = RHI::ResourceType::UniformBufferDynamic;
                b.stages = (uint32_t)RHI::ShaderStageFlagBits::Compute;
                b.name = name;
                return b;
            }

            void writeBufferDescriptors(RHI::RHIDescriptorSet *set,
                                        const std::vector<std::pair<uint32_t, RHI::RHIBuffer *>> &ssbos,
                                        int32_t dyn_ubo_slot = -1,
                                        RHI::RHIBuffer *dyn_ubo_buf = nullptr,
                                        uint64_t dyn_ubo_range = 0)
            {
                const size_t total = ssbos.size() + (dyn_ubo_slot >= 0 ? 1u : 0u);
                std::vector<RHI::DescriptorBufferInfo> infos(total);
                std::vector<RHI::WriteDescriptorSet> writes(total);
                for (size_t i = 0; i < ssbos.size(); ++i)
                {
                    infos[i].buffer = ssbos[i].second;
                    infos[i].offset = 0;
                    infos[i].range = ssbos[i].second->size();
                    writes[i].binding = ssbos[i].first;
                    writes[i].type = RHI::ResourceType::StorageBuffer;
                    writes[i].buffer_info = &infos[i];
                    writes[i].count = 1;
                }
                if (dyn_ubo_slot >= 0 && dyn_ubo_buf)
                {
                    const size_t idx = ssbos.size();
                    infos[idx].buffer = dyn_ubo_buf;
                    infos[idx].offset = 0;
                    infos[idx].range = dyn_ubo_range;
                    writes[idx].binding = (uint32_t)dyn_ubo_slot;
                    writes[idx].type = RHI::ResourceType::UniformBufferDynamic;
                    writes[idx].buffer_info = &infos[idx];
                    writes[idx].count = 1;
                }
                set->write(writes.data(), (uint32_t)writes.size());
            }
        } // namespace

        RHI::RHIPipeline *GaussianGpuPipeline::createComputePipeline(const char *shader_name,
                                                                     const RHI::ResourceLayoutDesc &layout_desc,
                                                                     uint32_t wg_x)
        {
            const Shaders::ShaderBinary *bin = Shaders::findShader(shader_name);
            if (!bin)
            {
                GEN_LOG_WARN("[SplatGPU] shader '%s' is not baked", shader_name);
                return nullptr;
            }
            RHI::ShaderStageDesc stage;
            stage.stage = RHI::ShaderStageFlagBits::Compute;
            stage.name = shader_name;
            stage.entry = "main";
            const RHI::BackendType be = device_->backend();
            if (be == RHI::BackendType::Vulkan)
            {
                if (!bin->spirv || !bin->spirv_words) return nullptr;
                stage.code_type = RHI::ShaderCodeType::Spirv;
                stage.code = bin->spirv;
                stage.code_size = bin->spirv_words * sizeof(uint32_t);
            }
            else if (be == RHI::BackendType::Metal)
            {
                if (!bin->msl || !bin->msl_size) return nullptr;
                stage.code_type = RHI::ShaderCodeType::MslSource;
                stage.code = bin->msl;
                stage.code_size = bin->msl_size;
                stage.entry = "main0";
            }
            else if (be == RHI::BackendType::WebGPU)
            {
                if (!bin->wgsl || !bin->wgsl_size) return nullptr;
                stage.code_type = RHI::ShaderCodeType::WgslSource;
                stage.code = bin->wgsl;
                stage.code_size = bin->wgsl_size;
            }
            else
            {
                if (!bin->glsl || !bin->glsl_size) return nullptr;
                stage.code_type = RHI::ShaderCodeType::GlslSource;
                stage.code = bin->glsl;
                stage.code_size = bin->glsl_size;
            }

            RHI::PipelineDesc pd;
            pd.name = std::string(shader_name) + ".pipeline";
            pd.shaders.push_back(stage);
            pd.is_compute = true;
            pd.compute_workgroup_x = wg_x;
            pd.compute_workgroup_y = 1u;
            pd.compute_workgroup_z = 1u;
            pd.resource_layout = layout_desc;
            return device_->createPipeline(pd);
        }

        bool GaussianGpuPipeline::initialize(RHI::RHIDevice *device, Render::FrameAllocator *frames)
        {
            shutdown();
            device_ = device;
            frames_ = frames;
            if (!device_ || !frames_ || !device_->info().supports_compute)
                return false;

            RHI::ResourceLayoutDesc proj_desc;
            proj_desc.name = "gsplat.project";
            proj_desc.bindings = {
                ssboBinding(0, "SplatInputBuffer"),
                ssboBinding(1, "SplatShBuffer"),
                ssboBinding(2, "SplatProjectedBuffer"),
                ssboBinding(3, "SortKeyBuffer"),
                ssboBinding(4, "SortValBuffer"),
                dynUboBinding(5, "GsplatProjParams"),
            };
            proj_layout_ = device_->createResourceLayout(proj_desc);
            proj_pipe_ = proj_layout_ ? createComputePipeline("scene/gsplat_project.comp", proj_desc, 256u) : nullptr;

            RHI::ResourceLayoutDesc hist_desc;
            hist_desc.name = "gsplat.radix_hist";
            hist_desc.push_constant_size = 16;
            hist_desc.push_constant_stages = (uint32_t)RHI::ShaderStageFlagBits::Compute;
            hist_desc.bindings = {
                ssboBinding(0, "SortKeyIn"),
                ssboBinding(1, "RadixHistBuffer"),
            };
            hist_layout_ = device_->createResourceLayout(hist_desc);
            hist_pipe_ = hist_layout_ ? createComputePipeline("scene/gsplat_radix_hist.comp", hist_desc, 256u) : nullptr;

            RHI::ResourceLayoutDesc scan_desc;
            scan_desc.name = "gsplat.radix_scan";
            scan_desc.push_constant_size = 16;
            scan_desc.push_constant_stages = (uint32_t)RHI::ShaderStageFlagBits::Compute;
            scan_desc.bindings = {
                ssboBinding(0, "ScanDataBuffer"),
                ssboBinding(1, "ScanBlockSumBuffer"),
            };
            scan_layout_ = device_->createResourceLayout(scan_desc);
            scan_pipe_ = scan_layout_ ? createComputePipeline("scene/gsplat_radix_scan.comp", scan_desc, 256u) : nullptr;

            RHI::ResourceLayoutDesc scatter_desc;
            scatter_desc.name = "gsplat.radix_scatter";
            scatter_desc.push_constant_size = 16;
            scatter_desc.push_constant_stages = (uint32_t)RHI::ShaderStageFlagBits::Compute;
            scatter_desc.bindings = {
                ssboBinding(0, "SortKeyIn"),
                ssboBinding(1, "SortValIn"),
                ssboBinding(2, "RadixHistBuffer"),
                ssboBinding(3, "SortKeyOut"),
                ssboBinding(4, "SortValOut"),
            };
            scatter_layout_ = device_->createResourceLayout(scatter_desc);
            scatter_pipe_ = scatter_layout_ ? createComputePipeline("scene/gsplat_radix_scatter.comp", scatter_desc, 256u) : nullptr;

            RHI::ResourceLayoutDesc expand_desc;
            expand_desc.name = "gsplat.expand";
            expand_desc.push_constant_size = 16;
            expand_desc.push_constant_stages = (uint32_t)RHI::ShaderStageFlagBits::Compute;
            expand_desc.bindings = {
                ssboBinding(0, "SplatProjectedBuffer"),
                ssboBinding(1, "SortKeyIn"),
                ssboBinding(2, "SortValIn"),
                ssboBinding(3, "QuadVertexBuffer"),
            };
            expand_layout_ = device_->createResourceLayout(expand_desc);
            expand_pipe_ = expand_layout_ ? createComputePipeline("scene/gsplat_expand.comp", expand_desc, 256u) : nullptr;

            const uint32_t zeros[4] = {0u, 0u, 0u, 0u};
            RHI::BufferDesc dd;
            dd.name = "gsplat.dummy_ssbo";
            dd.size = sizeof(zeros);
            dd.usage = (uint32_t)RHI::BufferUsageFlagBits::Storage | (uint32_t)RHI::BufferUsageFlagBits::TransferDst;
            dd.memory_usage = RHI::MemoryUsage::GpuOnly;
            dd.initial_data = zeros;
            dd.initial_data_size = sizeof(zeros);
            dummy_ssbo_ = device_->createBuffer(dd);

            if (!proj_pipe_ || !hist_pipe_ || !scan_pipe_ || !scatter_pipe_ || !expand_pipe_ || !dummy_ssbo_)
            {
                GEN_LOG_WARN("[SplatGPU] compute pipeline init incomplete; falling back to CPU EWA");
                shutdown();
                return false;
            }

            const uint32_t slots = std::max(1u, frames_->slotCount());
            slot_buckets_.resize(slots);
            ready_ = true;
            GEN_LOG_INFO("[SplatGPU] GPU Compute 3DGS pipeline ready (%u frame slot(s))", slots);
            return true;
        }

        void GaussianGpuPipeline::releaseScratch(BucketScratch &sc, bool deferred)
        {
            auto relBuf = [&](RHI::RHIBuffer *&b) {
                if (!b) return;
                if (deferred && frames_) frames_->release(b);
                else if (device_) device_->destroyBuffer(b);
                b = nullptr;
            };
            auto relSet = [&](RHI::RHIDescriptorSet *&s) {
                if (!s) return;
                if (deferred && frames_) frames_->release(s);
                else if (device_) device_->destroyDescriptorSet(s);
                s = nullptr;
            };
            for (auto &kv : sc.proj_sets)
            {
                RHI::RHIDescriptorSet *s = kv.second.set;
                relSet(s);
            }
            sc.proj_sets.clear();
            for (int i = 0; i < 2; ++i) relSet(sc.hist_set[i]);
            for (int i = 0; i < 3; ++i) relSet(sc.scan_set[i]);
            for (int i = 0; i < 2; ++i) relSet(sc.scatter_set[i]);
            relSet(sc.expand_set);

            relBuf(sc.projected_ssbo);
            relBuf(sc.keys_a);
            relBuf(sc.keys_b);
            relBuf(sc.vals_a);
            relBuf(sc.vals_b);
            relBuf(sc.hist_ssbo);
            relBuf(sc.sums1_ssbo);
            relBuf(sc.sums2_ssbo);
            relBuf(sc.quad_vb);

            sc.capacity = 0;
            sc.hist_capacity = 0;
            sc.sums1_capacity = 0;
            sc.sums2_capacity = 0;
        }

        void GaussianGpuPipeline::shutdown()
        {
            if (device_)
            {
                for (auto &vec : slot_buckets_)
                    for (auto &sc : vec) releaseScratch(sc, false);
                slot_buckets_.clear();

                for (auto &kv : cloud_cache_)
                {
                    if (kv.second.splats_ssbo) device_->destroyBuffer(kv.second.splats_ssbo);
                    if (kv.second.sh_ssbo) device_->destroyBuffer(kv.second.sh_ssbo);
                }
                cloud_cache_.clear();

                if (dummy_ssbo_) { device_->destroyBuffer(dummy_ssbo_); dummy_ssbo_ = nullptr; }

                for (RHI::RHIPipeline **p : {&proj_pipe_, &hist_pipe_, &scan_pipe_, &scatter_pipe_, &expand_pipe_})
                {
                    if (*p) device_->destroyPipeline(*p);
                    *p = nullptr;
                }
                for (RHI::RHIResourceLayout **l : {&proj_layout_, &hist_layout_, &scan_layout_, &scatter_layout_, &expand_layout_})
                {
                    if (*l) device_->destroyResourceLayout(*l);
                    *l = nullptr;
                }
            }
            ready_ = false;
            device_ = nullptr;
            frames_ = nullptr;
        }

        void GaussianGpuPipeline::invalidateCloud(const GaussianSplatCloud *cloud)
        {
            if (!cloud || !frames_) return;
            auto it = cloud_cache_.find(cloud);
            if (it != cloud_cache_.end())
            {
                if (it->second.splats_ssbo) frames_->release(it->second.splats_ssbo);
                if (it->second.sh_ssbo) frames_->release(it->second.sh_ssbo);
                cloud_cache_.erase(it);
            }
            for (auto &vec : slot_buckets_)
            {
                for (auto &sc : vec)
                {
                    auto pit = sc.proj_sets.find(cloud);
                    if (pit != sc.proj_sets.end())
                    {
                        if (pit->second.set) frames_->release(pit->second.set);
                        sc.proj_sets.erase(pit);
                    }
                }
            }
        }

        void GaussianGpuPipeline::clearCloudCache()
        {
            if (!frames_) return;
            for (auto &kv : cloud_cache_)
            {
                if (kv.second.splats_ssbo) frames_->release(kv.second.splats_ssbo);
                if (kv.second.sh_ssbo) frames_->release(kv.second.sh_ssbo);
            }
            cloud_cache_.clear();
            for (auto &vec : slot_buckets_)
            {
                for (auto &sc : vec)
                {
                    for (auto &pkv : sc.proj_sets)
                        if (pkv.second.set) frames_->release(pkv.second.set);
                    sc.proj_sets.clear();
                }
            }
        }

        void GaussianGpuPipeline::gcStaleClouds(uint64_t current_frame)
        {
            if (!frames_) return;
            constexpr uint64_t kStaleFrames = 180u;
            for (auto it = cloud_cache_.begin(); it != cloud_cache_.end(); )
            {
                if (current_frame > it->second.last_used_frame + kStaleFrames)
                {
                    const GaussianSplatCloud *ptr = it->first;
                    if (it->second.splats_ssbo) frames_->release(it->second.splats_ssbo);
                    if (it->second.sh_ssbo) frames_->release(it->second.sh_ssbo);
                    it = cloud_cache_.erase(it);
                    for (auto &vec : slot_buckets_)
                    {
                        for (auto &sc : vec)
                        {
                            auto pit = sc.proj_sets.find(ptr);
                            if (pit != sc.proj_sets.end())
                            {
                                if (pit->second.set) frames_->release(pit->second.set);
                                sc.proj_sets.erase(pit);
                            }
                        }
                    }
                }
                else
                {
                    ++it;
                }
            }
        }

        GaussianGpuPipeline::GpuCloudData *GaussianGpuPipeline::getOrUploadCloud(const GaussianSplatCloud &cloud,
                                                                                 uint64_t frame_index)
        {
            const GaussianSplatCloud *key = &cloud;
            auto it = cloud_cache_.find(key);
            if (it != cloud_cache_.end() && it->second.generation == cloud.generation() && it->second.splats_ssbo)
            {
                it->second.last_used_frame = frame_index;
                return &it->second;
            }
            if (it != cloud_cache_.end())
            {
                invalidateCloud(key);
            }

            const size_t n = cloud.count();
            if (n == 0) return nullptr;

            std::vector<GpuSplat> packed(n);
            const Splat *src = cloud.splats().data();
            for (size_t i = 0; i < n; ++i)
            {
                const Splat &s = src[i];
                GpuSplat &g = packed[i];
                g.v0[0] = s.position.x; g.v0[1] = s.position.y; g.v0[2] = s.position.z; g.v0[3] = s.opacity;
                g.v1[0] = s.color.r;    g.v1[1] = s.color.g;    g.v1[2] = s.color.b;    g.v1[3] = 0.0f;
                g.v2[0] = s.cov3d[0];   g.v2[1] = s.cov3d[1];   g.v2[2] = s.cov3d[2];   g.v2[3] = s.cov3d[3];
                g.v3[0] = s.cov3d[4];   g.v3[1] = s.cov3d[5];
                g.v3[2] = std::max(s.scale.x, std::max(s.scale.y, s.scale.z));
                g.v3[3] = 0.0f;
            }

            RHI::BufferDesc sd;
            sd.name = "gsplat.cloud_splats";
            sd.size = packed.size() * sizeof(GpuSplat);
            sd.usage = (uint32_t)RHI::BufferUsageFlagBits::Storage | (uint32_t)RHI::BufferUsageFlagBits::TransferDst;
            sd.memory_usage = RHI::MemoryUsage::GpuOnly;
            sd.initial_data = packed.data();
            sd.initial_data_size = sd.size;
            RHI::RHIBuffer *splats_buf = device_->createBuffer(sd);
            if (!splats_buf) return nullptr;

            RHI::RHIBuffer *sh_buf = nullptr;
            if (cloud.shDegree() > 0u && !cloud.shRest().empty())
            {
                RHI::BufferDesc shd;
                shd.name = "gsplat.cloud_sh";
                shd.size = ((cloud.shRest().size() * sizeof(float) + 15u) & ~15ull);
                shd.usage = (uint32_t)RHI::BufferUsageFlagBits::Storage | (uint32_t)RHI::BufferUsageFlagBits::TransferDst;
                shd.memory_usage = RHI::MemoryUsage::GpuOnly;
                shd.initial_data = cloud.shRest().data();
                shd.initial_data_size = cloud.shRest().size() * sizeof(float);
                sh_buf = device_->createBuffer(shd);
                if (!sh_buf)
                {
                    device_->destroyBuffer(splats_buf);
                    return nullptr;
                }
            }

            GpuCloudData entry;
            entry.generation = cloud.generation();
            entry.last_used_frame = frame_index;
            entry.count = (uint32_t)n;
            entry.sh_degree = cloud.shDegree();
            entry.sh_rest_coeffs = cloud.shRestCoeffsPerChannel();
            entry.splats_ssbo = splats_buf;
            entry.sh_ssbo = sh_buf;
            auto res = cloud_cache_.emplace(key, entry);
            return &res.first->second;
        }

        bool GaussianGpuPipeline::ensureScratchCapacity(BucketScratch &sc, uint32_t required_splats)
        {
            if (sc.capacity >= required_splats && sc.quad_vb) return true;

            const uint32_t prev_cap = sc.capacity;
            releaseScratch(sc, true);

            const uint32_t cap = std::max<uint32_t>(256u, ((std::max(required_splats, prev_cap * 2u) + 255u) & ~255u));
            const uint32_t num_tiles = (cap + 255u) / 256u;
            const uint32_t hist_elems = std::max<uint32_t>(16u, 16u * num_tiles);
            const uint32_t sums1_elems = std::max<uint32_t>(4u, (hist_elems + 511u) / 512u);
            const uint32_t sums2_elems = std::max<uint32_t>(4u, (sums1_elems + 511u) / 512u);

            auto makeBuf = [&](const char *name, uint64_t bytes, uint32_t extra_usage = 0u) -> RHI::RHIBuffer * {
                RHI::BufferDesc d;
                d.name = name;
                d.size = std::max<uint64_t>(16u, (bytes + 15ull) & ~15ull);
                d.usage = (uint32_t)RHI::BufferUsageFlagBits::Storage | extra_usage;
                d.memory_usage = RHI::MemoryUsage::GpuOnly;
                return device_->createBuffer(d);
            };

            sc.projected_ssbo = makeBuf("gsplat.projected", (uint64_t)cap * 48ull);
            sc.keys_a = makeBuf("gsplat.keys_a", (uint64_t)cap * 4ull);
            sc.keys_b = makeBuf("gsplat.keys_b", (uint64_t)cap * 4ull);
            sc.vals_a = makeBuf("gsplat.vals_a", (uint64_t)cap * 4ull);
            sc.vals_b = makeBuf("gsplat.vals_b", (uint64_t)cap * 4ull);
            sc.hist_ssbo = makeBuf("gsplat.hist", (uint64_t)hist_elems * 4ull);
            sc.sums1_ssbo = makeBuf("gsplat.sums1", (uint64_t)sums1_elems * 4ull);
            sc.sums2_ssbo = makeBuf("gsplat.sums2", (uint64_t)sums2_elems * 4ull);
            sc.quad_vb = makeBuf("gsplat.quad_vb",
                                 (uint64_t)cap * 4ull * sizeof(GaussianQuadVertex),
                                 (uint32_t)RHI::BufferUsageFlagBits::Vertex);

            if (!sc.projected_ssbo || !sc.keys_a || !sc.keys_b || !sc.vals_a || !sc.vals_b ||
                !sc.hist_ssbo || !sc.sums1_ssbo || !sc.sums2_ssbo || !sc.quad_vb)
            {
                releaseScratch(sc, true);
                return false;
            }

            sc.hist_set[0] = device_->createDescriptorSet(hist_layout_, 0);
            sc.hist_set[1] = device_->createDescriptorSet(hist_layout_, 0);
            sc.scan_set[0] = device_->createDescriptorSet(scan_layout_, 0);
            sc.scan_set[1] = device_->createDescriptorSet(scan_layout_, 0);
            sc.scan_set[2] = device_->createDescriptorSet(scan_layout_, 0);
            sc.scatter_set[0] = device_->createDescriptorSet(scatter_layout_, 0);
            sc.scatter_set[1] = device_->createDescriptorSet(scatter_layout_, 0);
            sc.expand_set = device_->createDescriptorSet(expand_layout_, 0);

            if (!sc.hist_set[0] || !sc.hist_set[1] || !sc.scan_set[0] || !sc.scan_set[1] ||
                !sc.scan_set[2] || !sc.scatter_set[0] || !sc.scatter_set[1] || !sc.expand_set)
            {
                releaseScratch(sc, true);
                return false;
            }

            writeBufferDescriptors(sc.hist_set[0], {{0, sc.keys_a}, {1, sc.hist_ssbo}});
            writeBufferDescriptors(sc.hist_set[1], {{0, sc.keys_b}, {1, sc.hist_ssbo}});
            writeBufferDescriptors(sc.scan_set[0], {{0, sc.hist_ssbo}, {1, sc.sums1_ssbo}});
            writeBufferDescriptors(sc.scan_set[1], {{0, sc.sums1_ssbo}, {1, sc.sums2_ssbo}});
            writeBufferDescriptors(sc.scan_set[2], {{0, sc.sums2_ssbo}, {1, dummy_ssbo_}});
            writeBufferDescriptors(sc.scatter_set[0], {{0, sc.keys_a}, {1, sc.vals_a}, {2, sc.hist_ssbo}, {3, sc.keys_b}, {4, sc.vals_b}});
            writeBufferDescriptors(sc.scatter_set[1], {{0, sc.keys_b}, {1, sc.vals_b}, {2, sc.hist_ssbo}, {3, sc.keys_a}, {4, sc.vals_a}});
            writeBufferDescriptors(sc.expand_set, {{0, sc.projected_ssbo}, {1, sc.keys_a}, {2, sc.vals_a}, {3, sc.quad_vb}});

            sc.capacity = cap;
            sc.hist_capacity = hist_elems;
            sc.sums1_capacity = sums1_elems;
            sc.sums2_capacity = sums2_elems;
            return true;
        }

        RHI::RHIDescriptorSet *GaussianGpuPipeline::getOrCreateProjSet(BucketScratch &sc,
                                                                       const GaussianSplatCloud *cloud,
                                                                       const GpuCloudData &gpu_cloud)
        {
            auto it = sc.proj_sets.find(cloud);
            if (it != sc.proj_sets.end() && it->second.generation == gpu_cloud.generation && it->second.set)
                return it->second.set;
            if (it != sc.proj_sets.end() && it->second.set)
            {
                frames_->release(it->second.set);
                sc.proj_sets.erase(it);
            }
            RHI::RHIDescriptorSet *set = device_->createDescriptorSet(proj_layout_, 0);
            if (!set) return nullptr;
            RHI::RHIBuffer *sh_buf = gpu_cloud.sh_ssbo ? gpu_cloud.sh_ssbo : dummy_ssbo_;
            writeBufferDescriptors(set,
                                   {{0, gpu_cloud.splats_ssbo},
                                    {1, sh_buf},
                                    {2, sc.projected_ssbo},
                                    {3, sc.keys_a},
                                    {4, sc.vals_a}},
                                   5, frames_->uniformBuffer(), sizeof(GpuProjParams));
            sc.proj_sets[cloud] = {gpu_cloud.generation, set};
            return set;
        }

        GaussianGpuPipeline::PreparedBucket GaussianGpuPipeline::prepareBucket(
            RHI::RHICommandBuffer *cmd,
            const Render::CameraState &camera,
            float width,
            float height,
            const CloudBatchEntry *entries,
            size_t entry_count,
            bool sort,
            uint32_t bucket_index,
            uint64_t frame_index,
            SplatRenderStats *out_stats)
        {
            PreparedBucket out;
            if (!ready_ || !cmd || !entries || entry_count == 0 || width <= 0.0f || height <= 0.0f)
                return out;

            uint32_t total_splats = 0;
            for (size_t i = 0; i < entry_count; ++i)
            {
                const GaussianSplatCloud *c = entries[i].cloud;
                if (!c || !c->loaded()) continue;
                const uint32_t lim = (entries[i].settings.max_splats > 0u)
                    ? std::min<uint32_t>((uint32_t)c->count(), entries[i].settings.max_splats)
                    : (uint32_t)c->count();
                total_splats += lim;
            }
            if (total_splats == 0u) return out;

            const uint32_t frame_slot = frames_->slot() % (uint32_t)slot_buckets_.size();
            auto &buckets = slot_buckets_[frame_slot];
            if (buckets.size() <= bucket_index) buckets.resize(bucket_index + 1u);
            BucketScratch &sc = buckets[bucket_index];
            if (!ensureScratchCapacity(sc, total_splats))
                return out;

            const Math::Vec3 R0 = camera.right;
            const Math::Vec3 R1 = -camera.up;
            const Math::Vec3 R2 = camera.forward;
            const Math::Vec3 eye = camera.position;
            const float fy = 0.5f * height / std::tan(Math::toRadians(camera.fov_degrees) * 0.5f);
            const float fx = fy;
            const float cx = 0.5f * width;
            const float cy = 0.5f * height;
            const float lim_x = 1.3f * (0.5f * width / fx);
            const float lim_y = 1.3f * (0.5f * height / fy);

            // ---- Stage 1: GPU EWA Projection + SH Evaluation + Culling ----
            cmd->bindPipeline(proj_pipe_);
            uint32_t dst_base = 0u;
            for (size_t i = 0; i < entry_count; ++i)
            {
                const GaussianSplatCloud *cloud = entries[i].cloud;
                if (!cloud || !cloud->loaded()) continue;
                const SplatSettings &s = entries[i].settings;
                const uint32_t limit = (s.max_splats > 0u)
                    ? std::min<uint32_t>((uint32_t)cloud->count(), s.max_splats)
                    : (uint32_t)cloud->count();
                if (limit == 0u) continue;

                GpuCloudData *gdata = getOrUploadCloud(*cloud, frame_index);
                if (!gdata) continue;
                RHI::RHIDescriptorSet *pset = getOrCreateProjSet(sc, cloud, *gdata);
                if (!pset) continue;

                const Math::Mat4 &M = s.model_matrix;
                const bool has_model = std::memcmp(M.m, Math::Mat4::identity().m, sizeof(M.m)) != 0;
                const bool do_sh = s.evaluate_sh && s.colored && gdata->sh_degree > 0u && gdata->sh_ssbo != nullptr;

                Math::Vec3 eye_local = eye;
                bool has_inv_model = false;
                if (has_model && do_sh)
                {
                    const float det3 =
                        M.m[0] * (M.m[5] * M.m[10] - M.m[6] * M.m[9]) -
                        M.m[4] * (M.m[1] * M.m[10] - M.m[2] * M.m[9]) +
                        M.m[8] * (M.m[1] * M.m[6] - M.m[2] * M.m[5]);
                    if (std::fabs(det3) > 1e-10f)
                    {
                        eye_local = M.inversed().transformPoint(eye);
                        has_inv_model = true;
                    }
                }
                auto transformRow = [&](const Math::Vec3 &r) -> Math::Vec3 {
                    if (!has_model) return r;
                    return Math::Vec3(
                        r.x * M.m[0] + r.y * M.m[1] + r.z * M.m[2],
                        r.x * M.m[4] + r.y * M.m[5] + r.z * M.m[6],
                        r.x * M.m[8] + r.y * M.m[9] + r.z * M.m[10]);
                };
                const Math::Vec3 w0 = transformRow(R0);
                const Math::Vec3 w1 = transformRow(R1);
                const Math::Vec3 w2 = transformRow(R2);

                uint32_t flags = 0u;
                if (s.anisotropic) flags |= 1u;
                if (s.colored) flags |= 2u;
                if (do_sh) flags |= 4u;
                if (s.depth_test) flags |= 8u;
                if (s.srgb_to_linear) flags |= 16u;
                if (has_model) flags |= 32u;
                if (has_inv_model) flags |= 64u;

                GpuProjParams ubo{};
                std::memcpy(ubo.view_proj, camera.view_projection.m, sizeof(ubo.view_proj));
                std::memcpy(ubo.model, M.m, sizeof(ubo.model));
                ubo.cam_r0_fx[0] = R0.x; ubo.cam_r0_fx[1] = R0.y; ubo.cam_r0_fx[2] = R0.z; ubo.cam_r0_fx[3] = fx;
                ubo.cam_r1_fy[0] = R1.x; ubo.cam_r1_fy[1] = R1.y; ubo.cam_r1_fy[2] = R1.z; ubo.cam_r1_fy[3] = fy;
                ubo.cam_r2_cx[0] = R2.x; ubo.cam_r2_cx[1] = R2.y; ubo.cam_r2_cx[2] = R2.z; ubo.cam_r2_cx[3] = cx;
                ubo.cam_eye_cy[0] = eye.x; ubo.cam_eye_cy[1] = eye.y; ubo.cam_eye_cy[2] = eye.z; ubo.cam_eye_cy[3] = cy;
                ubo.w0_limx[0] = w0.x; ubo.w0_limx[1] = w0.y; ubo.w0_limx[2] = w0.z; ubo.w0_limx[3] = lim_x;
                ubo.w1_limy[0] = w1.x; ubo.w1_limy[1] = w1.y; ubo.w1_limy[2] = w1.z; ubo.w1_limy[3] = lim_y;
                ubo.w2_scale2[0] = w2.x; ubo.w2_scale2[1] = w2.y; ubo.w2_scale2[2] = w2.z; ubo.w2_scale2[3] = s.size_scale * s.size_scale;
                ubo.eye_local_eps2d[0] = eye_local.x; ubo.eye_local_eps2d[1] = eye_local.y;
                ubo.eye_local_eps2d[2] = eye_local.z; ubo.eye_local_eps2d[3] = std::max(1e-4f, s.eps2d);
                ubo.clip_params[0] = std::max(1e-5f, s.near_plane);
                ubo.clip_params[1] = camera.far_plane;
                ubo.clip_params[2] = std::max(1e-5f, s.alpha_cutoff);
                ubo.clip_params[3] = s.max_screen_radius;
                ubo.viewport_op[0] = width;
                ubo.viewport_op[1] = height;
                ubo.viewport_op[2] = s.opacity_scale;
                ubo.viewport_op[3] = s.size_scale;
                ubo.tint[0] = s.tint.r; ubo.tint[1] = s.tint.g; ubo.tint[2] = s.tint.b; ubo.tint[3] = s.tint.a;
                const uint32_t sh_stride = gdata->sh_rest_coeffs * 3u;
                ubo.counts[0] = limit;
                ubo.counts[1] = dst_base;
                ubo.counts[2] = (gdata->sh_degree & 0xFFu) | (sh_stride << 8u);
                ubo.counts[3] = flags;

                const uint32_t dyn_off = frames_->pushUniform(ubo);
                cmd->bindDescriptorSets(proj_pipe_, &pset, 1, &dyn_off, 1);
                cmd->dispatch((limit + 255u) / 256u, 1u, 1u);
                dst_base += limit;
            }

            cmd->bufferBarrier(sc.projected_ssbo, RHI::BufferAccess::ShaderWrite, RHI::BufferAccess::ShaderRead);
            cmd->bufferBarrier(sc.keys_a, RHI::BufferAccess::ShaderWrite, RHI::BufferAccess::ShaderRead);
            cmd->bufferBarrier(sc.vals_a, RHI::BufferAccess::ShaderWrite, RHI::BufferAccess::ShaderRead);

            // ---- Stage 2: Global 6-Pass 4-Bit (24-Bit Depth) Stable GPU Radix Sort ----
            if (sort && dst_base > 1u)
            {
                const uint32_t num_tiles = (dst_base + 255u) / 256u;
                const uint32_t hist_elems = 16u * num_tiles;

                for (uint32_t pass = 0u; pass < 6u; ++pass)
                {
                    const uint32_t shift = pass * 4u;
                    const uint32_t ping = pass & 1u;

                    const uint32_t hpc[4] = {dst_base, shift, num_tiles, 0u};
                    cmd->bindPipeline(hist_pipe_);
                    cmd->bindDescriptorSets(hist_pipe_, &sc.hist_set[ping], 1, nullptr, 0);
                    cmd->setPushConstants(hpc, sizeof(hpc));
                    cmd->dispatch(num_tiles, 1u, 1u);
                    cmd->bufferBarrier(sc.hist_ssbo, RHI::BufferAccess::ShaderWrite, RHI::BufferAccess::ShaderRead);

                    cmd->bindPipeline(scan_pipe_);
                    if (hist_elems <= 512u)
                    {
                        const uint32_t spc[4] = {hist_elems, 0u, 0u, 0u};
                        cmd->bindDescriptorSets(scan_pipe_, &sc.scan_set[0], 1, nullptr, 0);
                        cmd->setPushConstants(spc, sizeof(spc));
                        cmd->dispatch(1u, 1u, 1u);
                        cmd->bufferBarrier(sc.hist_ssbo, RHI::BufferAccess::ShaderWrite, RHI::BufferAccess::ShaderRead);
                    }
                    else if (hist_elems <= 512u * 512u)
                    {
                        const uint32_t g1 = (hist_elems + 511u) / 512u;
                        const uint32_t spc0[4] = {hist_elems, 1u, 0u, 0u};
                        cmd->bindDescriptorSets(scan_pipe_, &sc.scan_set[0], 1, nullptr, 0);
                        cmd->setPushConstants(spc0, sizeof(spc0));
                        cmd->dispatch(g1, 1u, 1u);
                        cmd->bufferBarrier(sc.sums1_ssbo, RHI::BufferAccess::ShaderWrite, RHI::BufferAccess::ShaderRead);

                        const uint32_t spc1[4] = {g1, 0u, 0u, 0u};
                        cmd->bindDescriptorSets(scan_pipe_, &sc.scan_set[1], 1, nullptr, 0);
                        cmd->setPushConstants(spc1, sizeof(spc1));
                        cmd->dispatch(1u, 1u, 1u);
                        cmd->bufferBarrier(sc.sums1_ssbo, RHI::BufferAccess::ShaderWrite, RHI::BufferAccess::ShaderRead);

                        const uint32_t add0[4] = {hist_elems, 2u, 0u, 0u};
                        cmd->bindDescriptorSets(scan_pipe_, &sc.scan_set[0], 1, nullptr, 0);
                        cmd->setPushConstants(add0, sizeof(add0));
                        cmd->dispatch(g1, 1u, 1u);
                        cmd->bufferBarrier(sc.hist_ssbo, RHI::BufferAccess::ShaderWrite, RHI::BufferAccess::ShaderRead);
                    }
                    else
                    {
                        const uint32_t g1 = (hist_elems + 511u) / 512u;
                        const uint32_t g2 = (g1 + 511u) / 512u;

                        const uint32_t spc0[4] = {hist_elems, 1u, 0u, 0u};
                        cmd->bindDescriptorSets(scan_pipe_, &sc.scan_set[0], 1, nullptr, 0);
                        cmd->setPushConstants(spc0, sizeof(spc0));
                        cmd->dispatch(g1, 1u, 1u);
                        cmd->bufferBarrier(sc.sums1_ssbo, RHI::BufferAccess::ShaderWrite, RHI::BufferAccess::ShaderRead);

                        const uint32_t spc1[4] = {g1, 1u, 0u, 0u};
                        cmd->bindDescriptorSets(scan_pipe_, &sc.scan_set[1], 1, nullptr, 0);
                        cmd->setPushConstants(spc1, sizeof(spc1));
                        cmd->dispatch(g2, 1u, 1u);
                        cmd->bufferBarrier(sc.sums2_ssbo, RHI::BufferAccess::ShaderWrite, RHI::BufferAccess::ShaderRead);

                        const uint32_t spc2[4] = {g2, 0u, 0u, 0u};
                        cmd->bindDescriptorSets(scan_pipe_, &sc.scan_set[2], 1, nullptr, 0);
                        cmd->setPushConstants(spc2, sizeof(spc2));
                        cmd->dispatch(1u, 1u, 1u);
                        cmd->bufferBarrier(sc.sums2_ssbo, RHI::BufferAccess::ShaderWrite, RHI::BufferAccess::ShaderRead);

                        const uint32_t add1[4] = {g1, 2u, 0u, 0u};
                        cmd->bindDescriptorSets(scan_pipe_, &sc.scan_set[1], 1, nullptr, 0);
                        cmd->setPushConstants(add1, sizeof(add1));
                        cmd->dispatch(g2, 1u, 1u);
                        cmd->bufferBarrier(sc.sums1_ssbo, RHI::BufferAccess::ShaderWrite, RHI::BufferAccess::ShaderRead);

                        const uint32_t add0[4] = {hist_elems, 2u, 0u, 0u};
                        cmd->bindDescriptorSets(scan_pipe_, &sc.scan_set[0], 1, nullptr, 0);
                        cmd->setPushConstants(add0, sizeof(add0));
                        cmd->dispatch(g1, 1u, 1u);
                        cmd->bufferBarrier(sc.hist_ssbo, RHI::BufferAccess::ShaderWrite, RHI::BufferAccess::ShaderRead);
                    }

                    cmd->bindPipeline(scatter_pipe_);
                    cmd->bindDescriptorSets(scatter_pipe_, &sc.scatter_set[ping], 1, nullptr, 0);
                    cmd->setPushConstants(hpc, sizeof(hpc));
                    cmd->dispatch(num_tiles, 1u, 1u);
                    cmd->bufferBarrier(ping == 0u ? sc.keys_b : sc.keys_a,
                                       RHI::BufferAccess::ShaderWrite, RHI::BufferAccess::ShaderRead);
                    cmd->bufferBarrier(ping == 0u ? sc.vals_b : sc.vals_a,
                                       RHI::BufferAccess::ShaderWrite, RHI::BufferAccess::ShaderRead);
                }
            }

            // ---- Stage 3: GPU Quad Vertex Expansion ----
            const uint32_t epc[4] = {dst_base, 0u, 0u, 0u};
            cmd->bindPipeline(expand_pipe_);
            cmd->bindDescriptorSets(expand_pipe_, &sc.expand_set, 1, nullptr, 0);
            cmd->setPushConstants(epc, sizeof(epc));
            cmd->dispatch((dst_base + 255u) / 256u, 1u, 1u);
            cmd->bufferBarrier(sc.quad_vb, RHI::BufferAccess::ShaderWrite, RHI::BufferAccess::VertexAttributeRead);

            if (out_stats)
            {
                out_stats->total += dst_base;
                out_stats->visible += dst_base;
                out_stats->drawn += dst_base;
                out_stats->used_gpu_compute = true;
            }
            out.quad_vb = sc.quad_vb;
            out.total_splats = dst_base;
            return out;
        }
    } // namespace Gaussian
} // namespace Genesis
