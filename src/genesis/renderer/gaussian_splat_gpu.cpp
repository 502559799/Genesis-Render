/*
 * Genesis Render - 4-Backend GPU Compute 3D Gaussian Splatting Pipeline implementation.
 */
#include "renderer/gaussian_splat_gpu.hpp"

#include "foundation_layer/genesis_log.hpp"
#include "renderer/render_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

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

            uint64_t alignedBytes(uint64_t bytes) { return (bytes + 15ull) & ~15ull; }

            // The upper six bits of the 24-bit key depend only on the float
            // exponent. Skip that pass only if every cloud's depth interval
            // lies inside the same bin. Bound roundoff before any cancellation
            // in the shader's model transform, eye subtraction and dot product.
            int upperDepthDigit(const Math::AABB &bounds, const Math::Mat4 &m,
                                const Math::Vec3 &eye, const Math::Vec3 &forward)
            {
                if (!bounds.valid) return -1;
                const auto &lo = bounds.minPoint;
                const auto &hi = bounds.maxPoint;
                const double mins[] = {lo.x, lo.y, lo.z}, maxs[] = {hi.x, hi.y, hi.z};
                const double origin[] = {eye.x, eye.y, eye.z}, axis[] = {forward.x, forward.y, forward.z};
                double near_z = 0, far_z = 0, magnitude = 0;
                for (int row = 0; row < 3; ++row)
                {
                    double low = m.m[12 + row] - origin[row], high = low;
                    double sum = std::abs(origin[row]) + std::abs(double(m.m[12 + row]));
                    for (int col = 0; col < 3; ++col)
                    {
                        const double a = m.m[col * 4 + row] * mins[col];
                        const double b = m.m[col * 4 + row] * maxs[col];
                        low += std::min(a, b);
                        high += std::max(a, b);
                        sum += std::max(std::abs(a), std::abs(b));
                    }
                    if (!(sum < std::numeric_limits<float>::max())) return -1;
                    magnitude += sum * std::abs(axis[row]);
                    near_z += std::min(low * axis[row], high * axis[row]);
                    far_z += std::max(low * axis[row], high * axis[row]);
                }
                const double margin = 32 * std::numeric_limits<float>::epsilon() * (1.0 + magnitude);
                if (!(near_z > margin && far_z + margin < std::numeric_limits<float>::max())) return -1;
                const int first = (std::ilogb(near_z - margin) + 127) >> 2;
                const int last = (std::ilogb(far_z + margin) + 127) >> 2;
                return first == last ? first : -1;
            }

            // Keep allocation and admission accounting identical, including the scan sentinel.
            struct ScratchSize
            {
                uint32_t capacity;
                uint64_t histogram, sums1, sums2;
                explicit ScratchSize(uint32_t n) : capacity(n)
                {
                    const uint32_t elements = 64u * ((n + 255u) / 256u) + 1u;
                    const uint32_t blocks = (elements + 511u) / 512u;
                    histogram = alignedBytes(elements * 4u);
                    sums1 = alignedBytes(blocks * 4u);
                    sums2 = alignedBytes(((blocks + 511u) / 512u) * 4u);
                }
                uint64_t bytes() const
                {
                    return capacity ? capacity * (2 * sizeof(ProjectedSplat) + 16ull) +
                           histogram + sums1 + sums2 + 16 + 64 : 0;
                }
            };

            struct GpuProjParams
            {
                float view_proj[16];
                float model[16];
                float cam_r0_fx[4];
                float cam_r1_fy[4];
                float cam_r2_cap[4];
                float cam_eye[4];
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
            RHI::ShaderStageDesc stage;
            if (!Render::detail::fillShaderStage(shader_name, device_->backend(), RHI::ShaderStageFlagBits::Compute, stage))
                return nullptr;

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

            const auto &caps = device_->info();
            if (caps.max_compute_threads_x < 256 || caps.max_compute_storage_buffers < 5 || !caps.supports_indirect_draw ||
                caps.max_uniform_buffer_range < sizeof(GpuProjParams))
                return false;

            RHI::ResourceLayoutDesc proj_desc;
            proj_desc.name = "gsplat.project";
            proj_desc.bindings = {
                ssboBinding(0, "SplatInputBuffer"),
                ssboBinding(1, "SplatShBuffer"),
                ssboBinding(2, "SplatProjectedBuffer"),
                ssboBinding(3, "SortPairs"),
                dynUboBinding(4, "GsplatProjParams"),
            };
            proj_layout_ = device_->createResourceLayout(proj_desc);
            proj_pipe_ = proj_layout_ ? createComputePipeline("scene/gsplat_project.comp", proj_desc, 256u) : nullptr;

            RHI::ResourceLayoutDesc hist_desc;
            hist_desc.name = "gsplat.radix_hist";
            hist_desc.push_constant_size = 16;
            hist_desc.push_constant_stages = (uint32_t)RHI::ShaderStageFlagBits::Compute;
            hist_desc.bindings = {
                ssboBinding(0, "SortPairsIn"),
                ssboBinding(1, "RadixHistBuffer"),
                ssboBinding(2, "VisibleRange"),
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
                ssboBinding(2, "VisibleRange"),
            };
            scan_layout_ = device_->createResourceLayout(scan_desc);
            scan_pipe_ = scan_layout_ ? createComputePipeline("scene/gsplat_radix_scan.comp", scan_desc, 256u) : nullptr;

            RHI::ResourceLayoutDesc scatter_desc;
            scatter_desc.name = "gsplat.radix_scatter";
            scatter_desc.push_constant_size = 16;
            scatter_desc.push_constant_stages = (uint32_t)RHI::ShaderStageFlagBits::Compute;
            scatter_desc.bindings = {
                ssboBinding(0, "SortPairsIn"),
                ssboBinding(1, "RadixHistBuffer"),
                ssboBinding(2, "SortPairsOut"),
                ssboBinding(3, "VisibleRange"),
            };
            scatter_layout_ = device_->createResourceLayout(scatter_desc);
            scatter_pipe_ = scatter_layout_ ? createComputePipeline("scene/gsplat_radix_scatter.comp", scatter_desc, 256u) : nullptr;

            RHI::ResourceLayoutDesc schedule_desc;
            schedule_desc.name = "gsplat.schedule";
            schedule_desc.push_constant_size = 16;
            schedule_desc.push_constant_stages = (uint32_t)RHI::ShaderStageFlagBits::Compute;
            schedule_desc.bindings = {
                ssboBinding(0, "RadixHistBuffer"),
                ssboBinding(1, "VisibleRange"),
                ssboBinding(2, "IndirectArgs"),
            };
            schedule_layout_ = device_->createResourceLayout(schedule_desc);
            schedule_pipe_ = schedule_layout_ ? createComputePipeline("scene/gsplat_schedule.comp", schedule_desc, 1u) : nullptr;

            RHI::ResourceLayoutDesc gather_desc;
            gather_desc.name = "gsplat.gather";
            gather_desc.push_constant_size = 16;
            gather_desc.push_constant_stages = (uint32_t)RHI::ShaderStageFlagBits::Compute;
            gather_desc.bindings = {
                ssboBinding(0, "SortPairsIn"),
                ssboBinding(1, "RadixHistBuffer"),
                ssboBinding(2, "SplatInstanceBuffer"),
                ssboBinding(3, "VisibleRange"),
                ssboBinding(4, "SplatProjectedBuffer"),
            };
            gather_layout_ = device_->createResourceLayout(gather_desc);
            gather_pipe_ = gather_layout_ ? createComputePipeline("scene/gsplat_gather.comp", gather_desc, 256u) : nullptr;

            const uint32_t zeros[4] = {0u, 0u, 0u, 0u};
            RHI::BufferDesc dd;
            dd.name = "gsplat.dummy_ssbo";
            dd.size = sizeof(zeros);
            dd.usage = (uint32_t)RHI::BufferUsageFlagBits::Storage | (uint32_t)RHI::BufferUsageFlagBits::TransferDst;
            dd.memory_usage = RHI::MemoryUsage::GpuOnly;
            dd.initial_data = zeros;
            dd.initial_data_size = sizeof(zeros);
            dummy_ssbo_ = device_->createBuffer(dd);

            if (!proj_pipe_ || !hist_pipe_ || !scan_pipe_ || !scatter_pipe_ || !schedule_pipe_ || !gather_pipe_ || !dummy_ssbo_)
            {
                GEN_LOG_WARN("[SplatGPU] compute pipeline initialization failed");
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
            for (auto &set : sc.gather_set) relSet(set);
            relSet(sc.schedule_set);

            relBuf(sc.projected_ssbo);
            for (auto &b : sc.pairs) relBuf(b);
            relBuf(sc.visible_range);
            relBuf(sc.indirect);
            relBuf(sc.hist_ssbo);
            relBuf(sc.sums1_ssbo);
            relBuf(sc.sums2_ssbo);
            relBuf(sc.instances);

            sc.capacity = sc.draw_count = sc.input_count = 0;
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

                for (RHI::RHIPipeline **p : {&proj_pipe_, &hist_pipe_, &scan_pipe_, &scatter_pipe_, &schedule_pipe_, &gather_pipe_})
                {
                    if (*p) device_->destroyPipeline(*p);
                    *p = nullptr;
                }
                for (RHI::RHIResourceLayout **l : {&proj_layout_, &hist_layout_, &scan_layout_, &scatter_layout_, &schedule_layout_, &gather_layout_})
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

        void GaussianGpuPipeline::gcStaleClouds(uint64_t current_frame)
        {
            constexpr uint64_t kStaleFrames = 180u;
            for (auto &slot : slot_buckets_)
                for (auto &sc : slot)
                    if (sc.capacity && current_frame > sc.last_used_frame + kStaleFrames)
                        releaseScratch(sc, true);
            for (auto it = cloud_cache_.begin(); it != cloud_cache_.end(); )
            {
                auto entry = it++;
                if (current_frame > entry->second.last_used_frame + kStaleFrames)
                    invalidateCloud(entry->first);
            }
        }

        GaussianGpuPipeline::GpuCloudData *GaussianGpuPipeline::getOrUploadCloud(
            const GaussianSplatCloud &cloud, uint32_t n, uint32_t sh_count, uint64_t frame_index)
        {
            const GaussianSplatCloud *key = &cloud;
            auto it = cloud_cache_.find(key);
            if (it != cloud_cache_.end() && it->second.generation == cloud.generation() &&
                it->second.count >= n && it->second.sh_count >= sh_count)
            {
                it->second.last_used_frame = frame_index;
                return &it->second;
            }
            if (it != cloud_cache_.end())
            {
                invalidateCloud(key);
            }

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
            if (sh_count)
            {
                RHI::BufferDesc shd;
                shd.name = "gsplat.cloud_sh";
                const uint64_t sh_bytes = uint64_t(sh_count) * cloud.shRestCoeffsPerChannel() * 3 * sizeof(float);
                shd.size = alignedBytes(sh_bytes);
                shd.usage = (uint32_t)RHI::BufferUsageFlagBits::Storage | (uint32_t)RHI::BufferUsageFlagBits::TransferDst;
                shd.memory_usage = RHI::MemoryUsage::GpuOnly;
                shd.initial_data = cloud.shRest().data();
                shd.initial_data_size = sh_bytes;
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
            entry.count = n;
            entry.sh_count = sh_count;
            entry.sh_degree = cloud.shDegree();
            entry.sh_rest_coeffs = cloud.shRestCoeffsPerChannel();
            entry.splats_ssbo = splats_buf;
            entry.sh_ssbo = sh_buf;
            auto res = cloud_cache_.emplace(key, entry);
            return &res.first->second;
        }

        bool GaussianGpuPipeline::ensureScratchCapacity(BucketScratch &sc, uint32_t required_splats)
        {
            if (sc.capacity >= required_splats && sc.instances) return true;

            releaseScratch(sc, true);
            const uint32_t cap = required_splats;
            const ScratchSize sizes(cap);

            auto makeBuf = [&](const char *name, uint64_t bytes, uint32_t extra_usage = 0u) -> RHI::RHIBuffer * {
                RHI::BufferDesc d;
                d.name = name;
                d.size = alignedBytes(bytes);
                d.usage = (uint32_t)RHI::BufferUsageFlagBits::Storage | extra_usage;
                d.memory_usage = (extra_usage & (uint32_t)RHI::BufferUsageFlagBits::Indirect)
                    ? RHI::MemoryUsage::GpuToCpu : RHI::MemoryUsage::GpuOnly;
                return device_->createBuffer(d);
            };

            sc.projected_ssbo = makeBuf("gsplat.projected", (uint64_t)cap * sizeof(ProjectedSplat));
            sc.pairs[0] = makeBuf("gsplat.pairs_a", uint64_t(cap) * 8);
            sc.pairs[1] = makeBuf("gsplat.pairs_b", uint64_t(cap) * 8);
            sc.visible_range = makeBuf("gsplat.visible", 16);
            sc.indirect = makeBuf("gsplat.indirect", 64,
                (uint32_t)RHI::BufferUsageFlagBits::Indirect | (uint32_t)RHI::BufferUsageFlagBits::TransferSrc);
            sc.hist_ssbo = makeBuf("gsplat.hist", sizes.histogram);
            sc.sums1_ssbo = makeBuf("gsplat.sums1", sizes.sums1);
            sc.sums2_ssbo = makeBuf("gsplat.sums2", sizes.sums2);
            sc.instances = makeBuf("gsplat.instances",
                                 (uint64_t)cap * sizeof(ProjectedSplat),
                                 (uint32_t)RHI::BufferUsageFlagBits::Vertex);

            if (!sc.projected_ssbo || !sc.pairs[0] || !sc.pairs[1] || !sc.indirect || !sc.visible_range ||
                !sc.hist_ssbo || !sc.sums1_ssbo || !sc.sums2_ssbo || !sc.instances)
            {
                releaseScratch(sc, true);
                return false;
            }

            auto makeSet = [&](RHI::RHIDescriptorSet *&set, RHI::RHIResourceLayout *layout,
                               std::initializer_list<RHI::RHIBuffer *> buffers) {
                set = device_->createDescriptorSet(layout, 0);
                if (!set) return false;
                std::vector<std::pair<uint32_t, RHI::RHIBuffer *>> bindings;
                for (auto *b : buffers) bindings.emplace_back((uint32_t)bindings.size(), b);
                writeBufferDescriptors(set, bindings);
                return true;
            };
            auto *range = sc.visible_range;
            if (!makeSet(sc.schedule_set, schedule_layout_, {sc.hist_ssbo, range, sc.indirect}) ||
                !makeSet(sc.scan_set[0], scan_layout_, {sc.hist_ssbo, sc.sums1_ssbo, range}) ||
                !makeSet(sc.scan_set[1], scan_layout_, {sc.sums1_ssbo, sc.sums2_ssbo, range}) ||
                !makeSet(sc.scan_set[2], scan_layout_, {sc.sums2_ssbo, dummy_ssbo_, range}))
            {
                releaseScratch(sc, true);
                return false;
            }
            for (int i = 0; i < 2; ++i)
            {
                auto *in = sc.pairs[i];
                if (!makeSet(sc.hist_set[i], hist_layout_, {in, sc.hist_ssbo, range}) ||
                    !makeSet(sc.scatter_set[i], scatter_layout_, {in, sc.hist_ssbo, sc.pairs[1-i], range}) ||
                    !makeSet(sc.gather_set[i], gather_layout_, {in, sc.hist_ssbo, sc.instances, range, sc.projected_ssbo}))
                {
                    releaseScratch(sc, true);
                    return false;
                }
            }

            sc.capacity = cap;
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
                                    {3, sc.pairs[0]}},
                                   4, frames_->uniformBuffer(), sizeof(GpuProjParams));
            sc.proj_sets[cloud] = {gpu_cloud.generation, set};
            return set;
        }

        uint64_t GaussianGpuPipeline::gpuMemoryBytes() const
        {
            uint64_t bytes = dummy_ssbo_ ? dummy_ssbo_->size() : 0;
            for (const auto &slot : slot_buckets_)
                for (const auto &sc : slot) bytes += ScratchSize(sc.capacity).bytes();
            for (const auto &kv : cloud_cache_)
            {
                const auto &g = kv.second;
                bytes += g.splats_ssbo->size() + (g.sh_ssbo ? g.sh_ssbo->size() : 0);
            }
            return bytes;
        }

        void GaussianGpuPipeline::recordDraw(uint32_t bucket_index)
        {
            ++slot_buckets_[frames_->slot() % slot_buckets_.size()][bucket_index].draw_count;
        }

        // Called only after submitAndWait. The interactive path never maps a
        // buffer or waits for the GPU to find out how many instances to draw.
        void GaussianGpuPipeline::resolveCapture(uint64_t frame_index, SplatRenderStats &stats)
        {
            if (!stats.used_gpu_compute) return;
            size_t visible = 0, drawn = 0;
            for (auto &sc : slot_buckets_[frames_->slot() % slot_buckets_.size()])
            {
                if (sc.last_used_frame != frame_index || !sc.input_count) continue;
                RHI::DrawIndirectCommand args;
                const void *ptr = sc.indirect->map(0, sizeof(args));
                if (!ptr) return;
                std::memcpy(&args, ptr, sizeof(args));
                sc.indirect->unmap();
                if (args.vertex_count != 4 || args.instance_count > sc.input_count) return;
                visible += args.instance_count;
                drawn += size_t(args.instance_count) * sc.draw_count;
            }
            stats.visible += visible;
            stats.drawn += drawn;
            stats.visible_known = true;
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
            uint64_t budget_bytes,
            SplatRenderStats *out_stats)
        {
            PreparedBucket out;
            if (!ready_ || !cmd || !entries || entry_count == 0 || width <= 0.0f || height <= 0.0f)
                return out;

            auto reject = [&](const char *reason) {
                out.diagnostic = reason;
                return out;
            };
            // A shared source only needs the longest prefix requested by any instance.
            struct Request
            {
                uint32_t count = 0, sh_count = 0;
                uint64_t bytes = 0;
            };
            std::unordered_map<const GaussianSplatCloud *, Request> requests;
            const uint64_t max_bytes = device_->info().max_storage_buffer_range;
            uint64_t total_splats = 0;
            size_t total_input = 0;
            for (size_t i = 0; i < entry_count; ++i)
            {
                const auto *c = entries[i].cloud;
                if (!c || !c->loaded() || !c->count()) continue;
                const auto &s = entries[i].settings;
                const size_t n = s.inputCount(c->count(), camera);
                total_input += c->count();
                total_splats += n;
                if (total_splats > 65535u * 256u || total_splats > max_bytes / sizeof(ProjectedSplat))
                    return reject("Gaussian GPU dispatch or storage binding limit exceeded");
                auto &req = requests[c];
                req.count = std::max(req.count, uint32_t(n));
                if (s.evaluate_sh && s.colored && !c->shRest().empty())
                    req.sh_count = std::max(req.sh_count, uint32_t(n));
                const uint64_t sh = alignedBytes(uint64_t(req.sh_count) * c->shRestCoeffsPerChannel() * 3 * sizeof(float));
                if (sh > max_bytes) return reject("Gaussian SH storage binding limit exceeded");
                req.bytes = req.count * sizeof(GpuSplat) + sh;
            }
            if (!total_splats || !frames_->canUploadUniforms(sizeof(GpuProjParams), entry_count))
                return reject("Gaussian GPU input empty or uniform ring exhausted");

            auto &buckets = slot_buckets_[frames_->slot() % slot_buckets_.size()];
            if (buckets.size() <= bucket_index) buckets.resize(bucket_index + 1u);
            BucketScratch &sc = buckets[bucket_index];
            const uint32_t count = uint32_t(total_splats);
            // Reserve the peak capacity of each view in *every* in-flight slot.
            // Otherwise a scene that fits on frame one could fall back on frame two.
            auto requiredBytes = [&]() {
                std::vector<uint32_t> peaks(buckets.size());
                peaks[bucket_index] = count;
                for (const auto &slot : slot_buckets_)
                {
                    if (slot.size() > peaks.size()) peaks.resize(slot.size());
                    for (size_t i = 0; i < slot.size(); ++i)
                        peaks[i] = std::max(peaks[i], slot[i].capacity);
                }
                uint64_t bytes = dummy_ssbo_->size();
                for (uint32_t peak : peaks) bytes += ScratchSize(peak).bytes() * slot_buckets_.size();
                for (const auto &kv : requests) bytes += kv.second.bytes;
                for (const auto &kv : cloud_cache_)
                {
                    const auto it = requests.find(kv.first);
                    const auto &g = kv.second;
                    const uint64_t resident = g.splats_ssbo->size() + (g.sh_ssbo ? g.sh_ssbo->size() : 0);
                    if (it == requests.end()) bytes += resident;
                    else if (g.generation == kv.first->generation() && g.count >= it->second.count &&
                             g.sh_count >= it->second.sh_count)
                        bytes += resident - it->second.bytes;
                }
                return bytes;
            };
            if (requiredBytes() > budget_bytes)
            {
                // A lowered budget can invalidate even a matching cache entry.
                // Retire earlier frames through FrameAllocator, preserving this
                // frame's draws and their pending counter readbacks.
                const bool trim_all_idle = gpuMemoryBytes() > budget_bytes;
                for (auto &slot : slot_buckets_)
                    for (size_t i = 0; i < slot.size(); ++i)
                    {
                        auto &old = slot[i];
                        if (!old.capacity || old.last_used_frame == frame_index) continue;
                        const uint32_t needed = i == bucket_index ? count :
                            (i < bucket_index && buckets[i].last_used_frame == frame_index ? buckets[i].capacity : 0u);
                        if (trim_all_idle || old.capacity > needed) releaseScratch(old, true);
                    }
                for (auto it = cloud_cache_.begin(); it != cloud_cache_.end(); )
                {
                    const auto &kv = *it++;
                    const auto req = requests.find(kv.first);
                    if (kv.second.last_used_frame != frame_index &&
                        (trim_all_idle || req == requests.end() || kv.second.count > req->second.count ||
                         kv.second.sh_count > req->second.sh_count))
                        invalidateCloud(kv.first);
                }
                if (requiredBytes() > budget_bytes)
                    return reject("Gaussian GPU buffer budget exceeded");
            }
            if (!ensureScratchCapacity(sc, count)) return reject("Gaussian GPU scratch allocation failed");
            sc.last_used_frame = frame_index;
            sc.input_count = sc.draw_count = 0;
            for (const auto &kv : requests)
                if (!getOrUploadCloud(*kv.first, kv.second.count, kv.second.sh_count, frame_index))
                    return reject("Gaussian GPU cloud upload failed");

            const Math::Vec3 R0 = camera.right;
            const Math::Vec3 R1 = -camera.up;
            const Math::Vec3 R2 = camera.forward;
            const Math::Vec3 eye = camera.position;
            const float fy = 0.5f * height * camera.projection.m[5];
            const float fx = 0.5f * width * camera.projection.m[0];
            const float lim_x = 1.3f * (0.5f * width / fx);
            const float lim_y = 1.3f * (0.5f * height / fy);

            // ---- Stage 1: GPU EWA Projection + SH Evaluation + Culling ----
            cmd->bindPipeline(proj_pipe_);
            uint32_t dst_base = 0u;
            int common_digit = -1;
            for (size_t i = 0; i < entry_count; ++i)
            {
                const GaussianSplatCloud *cloud = entries[i].cloud;
                if (!cloud || !cloud->loaded()) continue;
                const SplatSettings &s = entries[i].settings;
                const uint32_t limit = uint32_t(s.inputCount(cloud->count(), camera));
                if (limit == 0u) continue;

                const GpuCloudData *gdata = &cloud_cache_.at(cloud);
                RHI::RHIDescriptorSet *pset = getOrCreateProjSet(sc, cloud, *gdata);
                if (!pset) return {};

                const Math::Mat4 &M = s.model_matrix;
                if (sort && (!dst_base || common_digit >= 0))
                {
                    const int digit = upperDepthDigit(cloud->bounds(), M, eye, R2);
                    common_digit = (!dst_base || common_digit == digit) ? digit : -1;
                }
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
                        eye_local = camera.orthographic ? Math::normalize(M.inversed().transformDirection(R2))
                                                        : M.inversed().transformPoint(eye);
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
                if (camera.orthographic) flags |= 128u;

                GpuProjParams ubo{};
                std::memcpy(ubo.view_proj, camera.view_projection.m, sizeof(ubo.view_proj));
                std::memcpy(ubo.model, M.m, sizeof(ubo.model));
                ubo.cam_r0_fx[0] = R0.x; ubo.cam_r0_fx[1] = R0.y; ubo.cam_r0_fx[2] = R0.z; ubo.cam_r0_fx[3] = fx;
                ubo.cam_r1_fy[0] = R1.x; ubo.cam_r1_fy[1] = R1.y; ubo.cam_r1_fy[2] = R1.z; ubo.cam_r1_fy[3] = fy;
                ubo.cam_r2_cap[0] = R2.x; ubo.cam_r2_cap[1] = R2.y; ubo.cam_r2_cap[2] = R2.z; ubo.cam_r2_cap[3] = Math::saturate(s.max_alpha);
                ubo.cam_eye[0] = eye.x; ubo.cam_eye[1] = eye.y; ubo.cam_eye[2] = eye.z;
                ubo.cam_eye[3] = std::clamp(s.large_splat_sigma, 1.5f, 3.33f);
                ubo.w0_limx[0] = w0.x; ubo.w0_limx[1] = w0.y; ubo.w0_limx[2] = w0.z; ubo.w0_limx[3] = lim_x;
                ubo.w1_limy[0] = w1.x; ubo.w1_limy[1] = w1.y; ubo.w1_limy[2] = w1.z; ubo.w1_limy[3] = lim_y;
                ubo.w2_scale2[0] = w2.x; ubo.w2_scale2[1] = w2.y; ubo.w2_scale2[2] = w2.z; ubo.w2_scale2[3] = s.size_scale * s.size_scale;
                ubo.eye_local_eps2d[0] = eye_local.x; ubo.eye_local_eps2d[1] = eye_local.y;
                ubo.eye_local_eps2d[2] = eye_local.z; ubo.eye_local_eps2d[3] = std::max(1e-4f, s.eps2d);
                ubo.clip_params[0] = std::max({1e-5f, s.near_plane, camera.near_plane});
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

                const auto allocation = frames_->uploadUniform(&ubo, sizeof(ubo));
                if (!allocation.valid() || allocation.buffer != frames_->uniformBuffer()) return {};
                const uint32_t dyn_off = (uint32_t)allocation.offset;
                cmd->bindDescriptorSets(proj_pipe_, &pset, 1, &dyn_off, 1);
                cmd->dispatch((limit + 255u) / 256u, 1u, 1u);
                dst_base += limit;
            }

            using Access = RHI::BufferAccess;
            auto readable = [&](RHI::RHIBuffer *buffer) {
                cmd->bufferBarrier(buffer, Access::ShaderWrite, Access::ShaderRead);
            };
            readable(sc.projected_ssbo);
            readable(sc.pairs[0]);

            // The first stable LSD pass also compacts. With sorting off, a zero
            // digit mask keeps submission order within and across workgroups.
            const uint32_t tiles = (dst_base + 255u) / 256u;
            const uint32_t passes = !sort || dst_base <= 1u ? 1u : (common_digit >= 0 ? 3u : 4u);
            constexpr uint32_t tile_args = 16, scan_args = 32;
            for (uint32_t pass = 0; pass < passes; ++pass)
            {
                const uint32_t ping = pass & 1u;
                const bool first = pass == 0;
                const uint32_t params[4] = {first ? dst_base : 0u, pass * 6u, tiles, sort ? 63u : 0u};
                auto dispatchTiles = [&](RHI::RHIPipeline *pipe, RHI::RHIDescriptorSet *set) {
                    cmd->bindPipeline(pipe);
                    cmd->bindDescriptorSets(pipe, &set, 1, nullptr, 0);
                    cmd->setPushConstants(params, sizeof(params));
                    if (!first) return cmd->dispatchIndirect(sc.indirect, tile_args);
                    cmd->dispatch(tiles, 1, 1);
                    return true;
                };
                if (!dispatchTiles(hist_pipe_, sc.hist_set[ping])) return {};
                readable(sc.hist_ssbo);

                // Only pass zero scans the extra sentinel. Later passes use the
                // original hierarchy depth but their actual lengths come from GPU.
                uint32_t lengths[3] = {64u * tiles + uint32_t(first), 0, 0};
                uint32_t top = 0;
                while (lengths[top] > 512u)
                {
                    lengths[top + 1] = (lengths[top] + 511u) / 512u;
                    ++top;
                }
                RHI::RHIBuffer *data[] = {sc.hist_ssbo, sc.sums1_ssbo, sc.sums2_ssbo};
                cmd->bindPipeline(scan_pipe_);
                auto scan = [&](uint32_t level, uint32_t mode) {
                    const uint32_t pc[4] = {first ? lengths[level] : 0u, mode, level, 0u};
                    cmd->bindDescriptorSets(scan_pipe_, &sc.scan_set[level], 1, nullptr, 0);
                    cmd->setPushConstants(pc, sizeof(pc));
                    if (first || mode == 0)
                        cmd->dispatch((lengths[level] + 511u) / 512u, 1, 1);
                    else if (!cmd->dispatchIndirect(sc.indirect, scan_args + 16u * level))
                        return false;
                    readable(data[level]);
                    if (mode == 1) readable(data[level + 1]);
                    return true;
                };
                for (uint32_t i = 0; i <= top; ++i)
                    if (!scan(i, i == top ? 0u : 1u)) return {};
                for (uint32_t i = top; i > 0; --i)
                    if (!scan(i - 1, 2u)) return {};

                if (first)
                {
                    const uint32_t pc[4] = {64u * tiles, 0u, 0u, 0u};
                    cmd->bindPipeline(schedule_pipe_);
                    cmd->bindDescriptorSets(schedule_pipe_, &sc.schedule_set, 1, nullptr, 0);
                    cmd->setPushConstants(pc, sizeof(pc));
                    cmd->dispatch(1, 1, 1);
                    readable(sc.visible_range);
                    cmd->bufferBarrier(sc.indirect, Access::ShaderWrite, Access::IndirectCommandRead);
                    cmd->bufferBarrier(sc.indirect, Access::ShaderWrite, Access::HostRead);
                }
                if (pass + 1 == passes)
                {
                    if (!dispatchTiles(gather_pipe_, sc.gather_set[ping])) return {};
                    break;
                }
                if (!dispatchTiles(scatter_pipe_, sc.scatter_set[ping])) return {};
                readable(sc.pairs[1 - ping]);
            }

            cmd->bufferBarrier(sc.instances, Access::ShaderWrite, Access::VertexAttributeRead);
            sc.input_count = dst_base;
            if (out_stats)
            {
                out_stats->total += total_input;
                out_stats->selected += total_splats;
                out_stats->visible_known = false;
                out_stats->used_gpu_compute = true;
            }
            out.instances = sc.instances;
            out.indirect = sc.indirect;
            return out;
        }
    } // namespace Gaussian
} // namespace Genesis
