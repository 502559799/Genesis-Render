/*
 * Genesis Render - 3D Gaussian Splatting loader, EWA projector, and renderer.
 *
 * Supports two RHI-portable rendering paths across OpenGL, Vulkan, Metal, and WebGPU:
 *   1. True anisotropic EWA 3DGS (`projectAndSort` + `RenderSystem::submitGaussianCloud`):
 *      - Multi-format 3DGS loader (`load`): standard PLY (ASCII, binary LE/BE),
 *        PlayCanvas SuperSplat compressed PLY (`chunk` + `packed_*` + optional `sh`),
 *        antimatter15 `.splat`, and Niantic `.spz` (v1/v2/v3, gzip) with SH degree 0..3
 *      - Precomputed 3D covariance Sigma_3D = R diag(s^2) R^T
 *      - Multi-threaded exact EWA 3D->2D covariance projection (eps2d low-pass filter,
 *        tan-FOV clamping, spectral decomposition into tight oriented eigenvector quads)
 *      - O(N) 2-pass 12-bit Radix Sort (far-to-near)
 *      - Analytical fragment shader (`scene/gaussian_splat`) with premultiplied alpha
 *        compositing matching `gsplat`
 *   2. Legacy 2D batch command path (`record`), preserved for backward compatibility.
 */
#ifndef __GENESIS_GAUSSIAN_SPLAT_HPP__
#define __GENESIS_GAUSSIAN_SPLAT_HPP__

#include "foundation_layer/math/math.hpp"
#include "renderer/material.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace Genesis
{
    namespace RHI
    {
        class RHITexture;
        class RHISampler;
    }

    namespace Render
    {
        struct CameraState;
        class RenderSystem;
        class CommandBuffer;
    }

    namespace Gaussian
    {
        struct Splat
        {
            Math::Vec3 position = Math::Vec3(0.0f);
            Math::Vec3 scale = Math::Vec3(0.05f);
            Math::Quat rotation = Math::Quat::identity();
            Math::Color color = Math::Color(1.0f, 1.0f, 1.0f, 1.0f);
            float opacity = 1.0f;
            // Symmetric 3x3 local-space covariance: (c00, c01, c02, c11, c12, c22)
            float cov3d[6] = {0.0025f, 0.0f, 0.0f, 0.0025f, 0.0f, 0.0025f};
        };

        // Shared CPU/GPU instance layout. The vertex shader synthesizes four
        // corners per instance. The final two words are ignored by drawing.
        struct ProjectedSplat
        {
            float ndc_x, ndc_y, ndc_z, sigma_k;
            float axis1_x, axis1_y, axis2_x, axis2_y;
            float color[4];
            float alpha_cutoff, max_alpha;
            uint32_t sort_key, reserved;
        };
        static_assert(sizeof(ProjectedSplat) == 64);

        struct LoadStats
        {
            uint64_t vertices = 0;
            uint64_t skipped = 0;
            uint32_t sh_degree = 0;
            bool has_sh = false;
            bool binary = false;
            bool antialiased = false;
            std::string format;
        };

        class GaussianSplatCloud
        {
        public:
            // Auto-detects format by magic bytes / extension:
            //   .ply (ASCII, binary little/big-endian, SuperSplat compressed PLY),
            //   .spz (Niantic SPZ v1/v2/v3 gzipped or raw NGSP),
            //   .splat (antimatter15 32-byte binary splat records).
            bool load(const std::string &path, std::string *error = nullptr);
            bool loadPly(const std::string &path, std::string *error = nullptr);
            bool loadSplat(const std::string &path, std::string *error = nullptr);
            bool loadSpz(const std::string &path, std::string *error = nullptr);
            // Populates the cloud programmatically (computes 3D covariances, AABB, and load stats).
            // `sh_rest`, when provided, stores interleaved RGB higher-order SH coefficients:
            //   count == splats.size() * ((sh_degree + 1)^2 - 1) * 3.
            bool setSplats(std::vector<Splat> splats, uint32_t sh_degree = 0, std::vector<float> sh_rest = {},
                           const std::string &label = "procedural");
            void clear();

            bool loaded() const { return loaded_; }
            size_t count() const { return splats_.size(); }
            const std::vector<Splat> &splats() const { return splats_; }
            uint32_t shDegree() const { return sh_degree_; }
            const std::vector<float> &shRest() const { return sh_rest_; }
            uint32_t shRestCoeffsPerChannel() const { return sh_rest_coeffs_; }
            const Math::AABB &bounds() const { return bounds_; }
            const LoadStats &stats() const { return stats_; }
            const std::string &sourcePath() const { return source_path_; }
            uint64_t generation() const { return generation_; }

            static void computeCov3D(const Math::Vec3 &scale, const Math::Quat &rotation, float out_cov[6]);

        private:
            bool loaded_ = false;
            uint64_t generation_ = 0;
            std::string source_path_;
            std::vector<Splat> splats_;
            uint32_t sh_degree_ = 0;
            uint32_t sh_rest_coeffs_ = 0;
            std::vector<float> sh_rest_;
            Math::AABB bounds_;
            LoadStats stats_;
        };

        struct SplatSettings
        {
            float size_scale = 0.6f;    // world units multiplier
            float opacity_scale = 0.35f;
            float max_screen_radius = 96.0f;
            bool sort = true;
            bool colored = true;
            uint32_t max_splats = 0;    // 0 = all
            Math::Color tint = Math::Color(1.0f, 1.0f, 1.0f, 1.0f);

            // Exact EWA 3DGS parameters (used by RenderSystem::submitGaussianCloud / projectAndSort)
            bool anisotropic = true;
            float eps2d = 0.3f;
            float near_plane = 0.001f;
            float alpha_cutoff = 1.0f / 255.0f;
            float max_alpha = 0.99f;
            bool depth_test = false;
            bool srgb_to_linear = false;
            bool evaluate_sh = true;
            Math::Mat4 model_matrix = Math::Mat4::identity();
            // Requires a progressively ordered asset. Keep the existing prefix semantics by default.
            float lod_distance = 0.0f;
            // Shrink only the tails of wide splats, preserving the original Gaussian inside.
            float large_splat_sigma = 3.33f;
            size_t inputCount(size_t available, const Render::CameraState &camera) const;

            static SplatSettings gsplatExact()
            {
                SplatSettings s;
                s.size_scale = 1.0f;
                s.opacity_scale = 1.0f;
                s.max_screen_radius = 4096.0f;
                return s;
            }
        };

        struct SplatRenderStats
        {
            size_t total = 0;
            size_t selected = 0; // Input after the authored limit and per-view LOD, before culling.
            size_t visible = 0;
            size_t drawn = 0;
            double sort_ms = 0.0;
            double project_ms = 0.0;
            bool used_gpu_compute = false;
            bool visible_known = true; // GPU counts are resolved only after synchronous capture.
            uint32_t indirect_draws = 0;
            uint64_t gpu_buffer_bytes = 0; // Live cache, excluding deferred releases and driver overhead.
            uint64_t gpu_budget_bytes = 0;
            bool failed = false;
            std::string diagnostic;
        };

        struct CloudBatchEntry
        {
            const GaussianSplatCloud *cloud = nullptr;
            SplatSettings settings;
        };

        class GaussianSplatRenderer
        {
        public:
            size_t projectAndSort(const Render::CameraState &camera,
                                  float viewport_width,
                                  float viewport_height,
                                  const GaussianSplatCloud &cloud,
                                  const SplatSettings &settings,
                                  std::vector<ProjectedSplat> &out_instances);

            // Projects one or more clouds into a single unified list and performs a
            // global far-to-near Radix Sort across all visible splats from every cloud.
            size_t projectAndSortBatch(const Render::CameraState &camera,
                                       float viewport_width,
                                       float viewport_height,
                                       const CloudBatchEntry *entries,
                                       size_t entry_count,
                                       std::vector<ProjectedSplat> &out_instances,
                                       bool sort = true);

            void record(Render::RenderSystem &render, Render::CommandBuffer &cb, const GaussianSplatCloud &cloud,
                        const SplatSettings &settings);
            const SplatRenderStats &stats() const { return stats_; }
            RHI::RHITexture *falloffTexture(Render::RenderSystem &render);
            RHI::RHISampler *falloffSampler(Render::RenderSystem &render);

        private:
            SplatRenderStats stats_;
            Render::GpuTexture falloff_;
            Render::RenderSystem *owner_ = nullptr;
        };

    } // namespace Gaussian
} // namespace Genesis

#endif /* __GENESIS_GAUSSIAN_SPLAT_HPP__ */
