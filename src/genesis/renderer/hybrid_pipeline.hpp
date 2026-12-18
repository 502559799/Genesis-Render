/*
 * Genesis Render - upper hybrid raster + ray tracing pipeline
 *
 * This class contains no native graphics API types. One mesh allocation feeds
 * GBuffer rasterization and BLAS construction; GBuffer textures are consumed
 * directly by the ray-query dispatch and denoise/composite stages.
 */
#ifndef __GENESIS_RENDERER_HYBRID_PIPELINE_HPP__
#define __GENESIS_RENDERER_HYBRID_PIPELINE_HPP__

#include "foundation_layer/math/math.hpp"
#include "rhi/rhi_raytracing.hpp"
#include "rhi/capabilities.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Genesis
{
    namespace Render
    {
        class RenderScene;
        struct HybridMaterialRange
        {
            uint32_t first_index = 0, index_count = 0;
            Math::Vec4 base_color{1,1,1,1};
            float metallic = 0, roughness = 0.5f;
            bool checker = false;
        };

        struct HybridInstance
        {
            Math::Mat4 transform = Math::Mat4::identity();
            Math::Vec4 tint{1, 1, 1, 1};
            // Negative values inherit the corresponding mesh material parameter.
            float metallic = -1, roughness = -1, checker = -1;
        };

        struct HybridSceneMesh
        {
            uint32_t mesh_index = UINT32_MAX;
            std::vector<HybridMaterialRange> surfaces;
            // An empty list draws one identity instance for existing callers.
            std::vector<HybridInstance> instances;
        };

        // Upload once. The returned index may also be used by regular scene draws.
        HybridSceneMesh uploadHybridShowcase(RenderScene &scene);

        struct HybridRenderSettings
        {
            bool shadows = true;
            bool ambient_occlusion = true;
            bool reflections = true;
            bool denoise = true;
            bool diffuse_gi = true;
            float ao_radius = 0.8f;
            float reflection_strength = 0.90f;
            bool compare_raster = false;
            bool ray_queue = false;
            bool show_ray_tiles = false;
        };

        struct HybridRenderStats
        {
            double render_ms = 0.0;
            uint32_t width = 0;
            uint32_t height = 0;
            uint32_t triangles = 0; // unique BLAS triangles
            uint32_t instances = 0;
            uint32_t draw_calls = 0;
            uint32_t ray_dispatches = 0;
            uint32_t tile_capacity = 0;
            bool indirect = false;
            bool tile_overlay = false;
            uint32_t denoise_dispatches = 0;
            uint32_t scheduler_passes = 0;
            uint32_t queue_switches = 0;
            uint32_t automatic_barriers = 0;
            uint64_t shared_geometry_bytes = 0;
            uint64_t acceleration_metadata_bytes = 0;
            uint64_t cpu_readback_bytes = 0;
            bool hardware_ray_tracing = false;
            bool zero_copy_gbuffer = true;
        };

        class HybridPipeline
        {
        public:
            HybridPipeline();
            ~HybridPipeline();

            // When supplied, scene owns the shared mesh and must outlive the pipeline.
            bool initialize(RHI::RHIDevice *device, uint32_t width, uint32_t height, RenderScene *scene = nullptr,
                            const HybridSceneMesh *geometry = nullptr);
            static constexpr uint32_t maxInstances = 64;
            bool setInstanceTransform(uint32_t index, const Math::Mat4 &transform);
            // Only call after acquiring this frame slot. The caller owns an independent
            // pipeline per in-flight slot. Vertex ranges refer to the shared CPU mesh.
            struct VertexRange { uint32_t first, count; };
            bool updateFrameGeometry(const std::vector<VertexRange> &vertices,
                                     const std::vector<HybridMaterialRange> &materials,
                                     const Math::Mat4 *instance_transform);
            void shutdown();
            bool resize(uint32_t width, uint32_t height);

            bool render(const Math::Vec3 &eye, const Math::Vec3 &target, float fov_degrees,
                        const HybridRenderSettings &settings = HybridRenderSettings{});
            bool record(RHI::RHICommandBuffer *cmd, const Math::Vec3 &eye, const Math::Vec3 &target,
                        float fov_degrees, const HybridRenderSettings &settings, bool preview_trace = false);
            std::vector<RHI::RHITexture *> previewTextures() const;

            // Explicit diagnostic after submission. Normal rendering never maps the queue.
            bool captureTileCount(uint32_t &count);
            bool capturePixels(std::vector<uint8_t> &rgba);
            bool available() const;
            const char *lastError() const;

            RHI::RHITexture *outputTexture() const;
            RHI::RHISampler *sampler() const;
            RHI::RHITexture *gbufferPosition() const;
            RHI::RHITexture *gbufferNormal() const;
            RHI::RHITexture *gbufferAlbedo() const;
            RHI::RHITexture *gbufferMaterial() const;
            RHI::RHIBuffer *sharedVertexBuffer() const;
            RHI::RHIBuffer *sharedIndexBuffer() const;
            RHI::RHIAccelerationStructure *blas() const;
            RHI::RHIAccelerationStructure *tlas() const;
            const HybridRenderStats &stats() const;
            RHI::Feature selectedRoute() const;
            std::string backendName() const;

        private:
            struct Impl;
            std::unique_ptr<Impl> impl_;
        };

    } // namespace Render
} // namespace Genesis

#endif // __GENESIS_RENDERER_HYBRID_PIPELINE_HPP__
