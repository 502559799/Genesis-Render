/*
 * Genesis Render - 4-Backend GPU Compute 3D Gaussian Splatting Pipeline.
 *
 * Moves per-frame EWA projection, local-space SH evaluation (deg 0..3),
 * multi-cloud global 6-bit Radix Sort (24-bit monotonic far-to-near depth),
 * and sorted instance gathering completely onto the GPU.
 *
 * Compatible with OpenGL 4.3+, Vulkan 1.1, Metal 2.1, and WebGPU (WGSL).
 * Cloud prefixes are cached by generation and uploaded count;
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
            void gcStaleClouds(uint64_t current_frame);
            uint64_t gpuMemoryBytes() const;
            void recordDraw(uint32_t bucket_index);
            void resolveCapture(uint64_t frame_index, SplatRenderStats &stats);

            struct PreparedBucket
            {
                RHI::RHIBuffer *instances = nullptr;
                RHI::RHIBuffer *indirect = nullptr;
                const char *diagnostic = nullptr;
            };

            // Dispatches GPU EWA projection, stable compaction, optional 6-bit radix sort,
            // and instance gathering into a Vertex|Storage buffer.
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
                                         uint64_t budget_bytes,
                                         SplatRenderStats *out_stats = nullptr);

        private:
            struct GpuCloudData
            {
                uint64_t generation = 0;
                uint64_t last_used_frame = 0;
                uint32_t count = 0;
                uint32_t sh_count = 0;
                uint32_t sh_degree = 0;
                uint32_t sh_rest_coeffs = 0;
                RHI::RHIBuffer *splats_ssbo = nullptr;
                RHI::RHIBuffer *sh_ssbo = nullptr;
            };

            struct BucketScratch
            {
                uint32_t capacity = 0;
                uint64_t last_used_frame = 0;

                RHI::RHIBuffer *projected_ssbo = nullptr;
                RHI::RHIBuffer *pairs[2] = {};
                RHI::RHIBuffer *visible_range = nullptr;
                RHI::RHIBuffer *indirect = nullptr;
                uint32_t draw_count = 0;
                uint32_t input_count = 0;
                RHI::RHIBuffer *hist_ssbo = nullptr;
                RHI::RHIBuffer *sums1_ssbo = nullptr;
                RHI::RHIBuffer *sums2_ssbo = nullptr;
                RHI::RHIBuffer *instances = nullptr;

                RHI::RHIDescriptorSet *hist_set[2] = {nullptr, nullptr};
                RHI::RHIDescriptorSet *scan_set[3] = {nullptr, nullptr, nullptr};
                RHI::RHIDescriptorSet *scatter_set[2] = {nullptr, nullptr};
                RHI::RHIDescriptorSet *gather_set[2] = {};
                RHI::RHIDescriptorSet *schedule_set = nullptr;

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
            GpuCloudData *getOrUploadCloud(const GaussianSplatCloud &cloud, uint32_t count,
                                           uint32_t sh_count, uint64_t frame_index);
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
            RHI::RHIResourceLayout *schedule_layout_ = nullptr;
            RHI::RHIResourceLayout *gather_layout_ = nullptr;

            RHI::RHIPipeline *proj_pipe_ = nullptr;
            RHI::RHIPipeline *hist_pipe_ = nullptr;
            RHI::RHIPipeline *scan_pipe_ = nullptr;
            RHI::RHIPipeline *scatter_pipe_ = nullptr;
            RHI::RHIPipeline *schedule_pipe_ = nullptr;
            RHI::RHIPipeline *gather_pipe_ = nullptr;

            RHI::RHIBuffer *dummy_ssbo_ = nullptr;

            std::unordered_map<const GaussianSplatCloud *, GpuCloudData> cloud_cache_;
            std::vector<std::vector<BucketScratch>> slot_buckets_;
        };
    } // namespace Gaussian
} // namespace Genesis

#endif /* __GENESIS_GAUSSIAN_SPLAT_GPU_HPP__ */
