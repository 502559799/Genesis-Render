/*
 * Genesis Render - 4-Backend GPU Compute 3D Gaussian Splatting Pipeline.
 *
 * Moves per-frame EWA projection, local-space SH evaluation (deg 0..3),
 * multi-cloud global 4-bit Radix Sort (24-bit monotonic far-to-near depth),
 * and oriented quad vertex expansion completely onto the GPU.
 *
 * Compatible with OpenGL 4.3+, Vulkan 1.1, Metal 2.1, and WebGPU (WGSL).
 * Static cloud data is uploaded ONCE to VRAM (tracked via cloud.generation());
 * per-frame scratch buffers are ring-buffered across frames-in-flight so
 * Vulkan/Metal/WebGPU never race across concurrent frames.
 */
#ifndef __GENESIS_GAUSSIAN_SPLAT_GPU_HPP__
#define __GENESIS_GAUSSIAN_SPLAT_GPU_HPP__

#include "renderer/frame_resources.hpp"
#include "renderer/gaussian_splat.hpp"
#include "renderer/render_scene.hpp"
#include "rhi/rhi.hpp"

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace Genesis
{
    namespace Gaussian
    {
        class GaussianGpuPipeline
        {
        public:
            GaussianGpuPipeline() = default;
            ~GaussianGpuPipeline() { shutdown(); }

            GaussianGpuPipeline(const GaussianGpuPipeline &) = delete;
            GaussianGpuPipeline &operator=(const GaussianGpuPipeline &) = delete;

            bool initialize(RHI::RHIDevice *device, Render::FrameAllocator *frames);
            void shutdown();
            bool available() const { return ready_; }

            void invalidateCloud(const GaussianSplatCloud *cloud);
            void clearCloudCache();
            void gcStaleClouds(uint64_t current_frame);

            struct PreparedBucket
            {
                RHI::RHIBuffer *quad_vb = nullptr;
                uint32_t total_splats = 0;
            };

            // Dispatches GPU EWA projection, optional global 6-pass 4-bit Radix Sort,
            // and quad vertex expansion into a Vertex|Storage buffer.
            // MUST be called OUTSIDE any active RHIRenderPass.
            PreparedBucket prepareBucket(RHI::RHICommandBuffer *cmd,
                                         const Render::CameraState &camera,
                                         float viewport_width,
                                         float viewport_height,
                                         const CloudBatchEntry *entries,
                                         size_t entry_count,
                                         bool sort,
                                         uint32_t bucket_index,
                                         uint64_t frame_index,
                                         SplatRenderStats *out_stats = nullptr);

        private:
            struct GpuCloudData
            {
                uint64_t generation = 0;
                uint64_t last_used_frame = 0;
                uint32_t count = 0;
                uint32_t sh_degree = 0;
                uint32_t sh_rest_coeffs = 0;
                RHI::RHIBuffer *splats_ssbo = nullptr;
                RHI::RHIBuffer *sh_ssbo = nullptr;
            };

            struct BucketScratch
            {
                uint32_t capacity = 0;
                uint32_t hist_capacity = 0;
                uint32_t sums1_capacity = 0;
                uint32_t sums2_capacity = 0;

                RHI::RHIBuffer *projected_ssbo = nullptr;
                RHI::RHIBuffer *keys_a = nullptr;
                RHI::RHIBuffer *keys_b = nullptr;
                RHI::RHIBuffer *vals_a = nullptr;
                RHI::RHIBuffer *vals_b = nullptr;
                RHI::RHIBuffer *hist_ssbo = nullptr;
                RHI::RHIBuffer *sums1_ssbo = nullptr;
                RHI::RHIBuffer *sums2_ssbo = nullptr;
                RHI::RHIBuffer *quad_vb = nullptr;

                RHI::RHIDescriptorSet *hist_set[2] = {nullptr, nullptr};
                RHI::RHIDescriptorSet *scan_set[3] = {nullptr, nullptr, nullptr};
                RHI::RHIDescriptorSet *scatter_set[2] = {nullptr, nullptr};
                RHI::RHIDescriptorSet *expand_set = nullptr;

                struct ProjSetEntry
                {
                    uint64_t generation = 0;
                    RHI::RHIDescriptorSet *set = nullptr;
                };
                std::unordered_map<const GaussianSplatCloud *, ProjSetEntry> proj_sets;
            };

            RHI::RHIPipeline *createComputePipeline(const char *shader_name,
                                                    const RHI::ResourceLayoutDesc &layout_desc,
                                                    uint32_t wg_x = 256u);
            GpuCloudData *getOrUploadCloud(const GaussianSplatCloud &cloud, uint64_t frame_index);
            bool ensureScratchCapacity(BucketScratch &sc, uint32_t required_splats);
            void releaseScratch(BucketScratch &sc, bool deferred);
            RHI::RHIDescriptorSet *getOrCreateProjSet(BucketScratch &sc,
                                                      const GaussianSplatCloud *cloud,
                                                      const GpuCloudData &gpu_cloud);

            RHI::RHIDevice *device_ = nullptr;
            Render::FrameAllocator *frames_ = nullptr;
            bool ready_ = false;

            RHI::RHIResourceLayout *proj_layout_ = nullptr;
            RHI::RHIResourceLayout *hist_layout_ = nullptr;
            RHI::RHIResourceLayout *scan_layout_ = nullptr;
            RHI::RHIResourceLayout *scatter_layout_ = nullptr;
            RHI::RHIResourceLayout *expand_layout_ = nullptr;

            RHI::RHIPipeline *proj_pipe_ = nullptr;
            RHI::RHIPipeline *hist_pipe_ = nullptr;
            RHI::RHIPipeline *scan_pipe_ = nullptr;
            RHI::RHIPipeline *scatter_pipe_ = nullptr;
            RHI::RHIPipeline *expand_pipe_ = nullptr;

            RHI::RHIBuffer *dummy_ssbo_ = nullptr;

            std::unordered_map<const GaussianSplatCloud *, GpuCloudData> cloud_cache_;
            std::vector<std::vector<BucketScratch>> slot_buckets_;
        };
    } // namespace Gaussian
} // namespace Genesis

#endif /* __GENESIS_GAUSSIAN_SPLAT_GPU_HPP__ */
