/*
 * Genesis Render - P1-6 Mesh / Task Shader & Meshlet Rendering Pipeline
 *
 * Splits triangle meshes into spatially coherent 64-vertex / 124-triangle
 * meshlets with per-meshlet bounding spheres and conservative backface normal
 * cones, and dispatches them through the best available hardware route:
 *   - Metal 3 (Apple7+ / macOS 13+): Native hardware [[object]] + [[mesh]]
 *     pipeline via MTLMeshRenderPipelineDescriptor & drawMeshThreadgroups.
 *   - Vulkan (VK_EXT_mesh_shader): Native hardware Task + Mesh SPIR-V 1.4
 *     pipeline via vkCmdDrawMeshTasksEXT.
 *   - Vulkan (MoltenVK) / WebGPU: Portable compute meshlet frustum+cone cull
 *     compacting surviving triangle indices into drawIndexedIndirect.
 *   - OpenGL 4.1 (macOS): Honest CPU meshlet frustum+cone cull feeding
 *     glDrawElementsIndirect.
 */
#ifndef __GENESIS_MESHLET_HPP__
#define __GENESIS_MESHLET_HPP__

#include "renderer/frame_resources.hpp"
#include "renderer/pipeline_cache.hpp"
#include "renderer/render_scene.hpp"
#include "renderer/render_ubo.hpp"
#include "rhi/rhi.hpp"

#include <cstdint>
#include <functional>
#include <unordered_map>
#include <vector>

namespace Genesis
{
    namespace Render
    {
        static constexpr uint32_t kMaxMeshletVertices = 64;
        static constexpr uint32_t kMaxMeshletTriangles = 124;

        struct alignas(16) GpuMeshlet
        {
            uint32_t vertex_offset = 0;   // offset into meshlet_vertices (native) or expanded_vertices (emulation)
            uint32_t triangle_offset = 0; // offset into meshlet_triangles_packed
            uint32_t vertex_count = 0;    // 1..64
            uint32_t triangle_count = 0;  // 1..124
            float bounds_center[3] = {0.0f, 0.0f, 0.0f};
            float bounds_radius = 0.0f;
            float cone_apex[3] = {0.0f, 0.0f, 0.0f};
            float cone_cutoff = 1.0f;     // sin(half_angle); >= 0.999 disables cone cull
            float cone_axis[3] = {0.0f, 1.0f, 0.0f};
            float meshlet_id = 0.0f;      // sequential cluster index for debug coloring
        };
        static_assert(sizeof(GpuMeshlet) == 64, "GpuMeshlet std430 size must be 64 bytes");

        struct alignas(16) GpuMeshletDrawUBO
        {
            GpuMat4 model;
            GpuMat4 normal_matrix;
            GpuVec4 cull_planes[6];
            GpuVec4 cull_camera; // xyz = cull camera world pos, w = max abs scale
            uint32_t counts[4] = {0, 0, 0, 0}; // x = meshlet_count, y = flags, z = debug_mode/ind_base, w = out_idx_base
        };
        static_assert(sizeof(GpuMeshletDrawUBO) == 256, "GpuMeshletDrawUBO std140 size must be 256 bytes");

        // Typed vertex record for the emulation Meshlet path (Vulkan MoltenVK, WebGPU, OpenGL 4.1).
        // Carries exact per-meshlet bounding sphere, normal cone, and cluster ID so emulation shaders
        // evaluate the exact same culling/cone-ratio math as native Metal 3 / Vulkan Task+Mesh shaders.
        struct MeshletEmuVertex
        {
            float position[3] = {0.0f, 0.0f, 0.0f};
            float normal[3] = {0.0f, 0.0f, 1.0f};
            float tangent[4] = {1.0f, 0.0f, 0.0f, 1.0f};
            float uv0[2] = {0.0f, 0.0f};
            float uv1[2] = {0.0f, 0.0f};
            float meshlet_bounds[4] = {0.0f, 0.0f, 0.0f, 0.0f}; // xyz = local bounds center, w = local radius
            float meshlet_cone[4] = {0.0f, 1.0f, 0.0f, 1.0f};   // xyz = local cone axis, w = cone_cutoff
            float meshlet_meta[4] = {0.0f, 0.0f, 0.0f, 0.0f};   // x = meshlet_id, yzw = reserved
        };
        static_assert(sizeof(MeshletEmuVertex) == 104, "MeshletEmuVertex must match VertexLayoutKind::MeshletEmu");

        struct MeshletBuildResult
        {
            std::vector<GpuMeshlet> meshlets;
            std::vector<uint32_t> meshlet_vertices;         // maps meshlet-local vertex -> original mesh vertex index
            std::vector<uint32_t> meshlet_triangles_packed; // 1 uint32 per triangle: i0 | (i1<<8) | (i2<<16)
            std::vector<MeshletEmuVertex> expanded_vertices;
            uint32_t total_triangles = 0;

            bool valid() const { return !meshlets.empty() && total_triangles > 0; }
        };

        // Pure CPU spatially coherent meshlet builder (64 verts / 124 tris max).
        MeshletBuildResult buildMeshlets(const MeshData &mesh);

        enum class MeshletCullOutcome : uint8_t
        {
            Visible = 0,
            FrustumCulled = 1,
            ConeCulled = 2,
        };

        // CPU mirror of the exact sphere-frustum + conservative normal-cone test
        // executed by Metal 3 object_main, Vulkan meshlet.task, and meshlet_cull.comp.
        MeshletCullOutcome evaluateMeshletCull(const GpuMeshlet &m, const Math::Mat4 &model,
                                               const Math::Mat4 &normal_matrix, float max_scale,
                                               const Math::Frustum &frustum, const Math::Vec3 &cull_camera,
                                               bool frustum_cull, bool cone_cull);

        struct MeshletFrameStats
        {
            uint32_t total_meshlets = 0;
            uint32_t visible_meshlets = 0;
            uint32_t frustum_culled = 0;
            uint32_t cone_culled = 0;
            uint32_t draws = 0;
            uint32_t triangles = 0;
        };

        class MeshletRenderer
        {
        public:
            MeshletRenderer() = default;
            ~MeshletRenderer();

            bool initialize(RHI::RHIDevice *device, FrameAllocator *frames, PipelineCache *pipelines,
                            RHI::RHIResourceLayout *mesh_layout);
            void shutdown();
            void clearMeshCache();

            bool ready() const { return initialized_; }
            bool usesNativeMeshShader() const { return native_mesh_path_; }
            bool usesComputeEmulation() const { return !native_mesh_path_ && compute_path_; }
            const char *pathName() const
            {
                if (!initialized_) return "off";
                if (native_mesh_path_)
                    return (device_ && device_->backend() == RHI::BackendType::Metal) ? "metal_mesh_task" : "vk_mesh_task";
                return compute_path_ ? "compute_meshlet_cull" : "cpu_meshlet_cull";
            }

            void beginFrame(uint32_t slot);

            // Returns true if `item` is eligible for Meshlet rendering (opaque, unskinned,
            // static vertex stream, has CPU MeshData).
            static bool isEligible(const RenderItem &item);

            struct PreparedItem
            {
                const RenderItem *item = nullptr;
                uint32_t meshlet_count = 0;
                uint32_t total_triangles = 0;
                uint64_t indirect_byte_offset = 0;
                uint32_t out_index_base = 0;
                uint32_t visible_meshlets = 0;
                uint32_t frustum_culled = 0;
                uint32_t cone_culled = 0;
                uint32_t visible_triangles = 0;
            };

            // Prepares meshlet GPU caches and (on emulation backends) dispatches compute
            // or CPU culling + indirect index compaction OUTSIDE any render pass.
            std::vector<PreparedItem> prepareItems(RHI::RHICommandBuffer *cmd,
                                                   const std::vector<const RenderItem *> &items,
                                                   const Math::Frustum &cull_frustum,
                                                   const Math::Vec3 &cull_camera,
                                                   bool frustum_cull, bool cone_cull,
                                                   uint32_t debug_mode,
                                                   MeshletFrameStats &stats_out);

            // Renders all prepared items inside an active render pass using either native
            // Metal 3 / Vulkan Task+Mesh shaders or compacted indirect emulation draws.
            uint32_t drawItems(RHI::RHICommandBuffer *cmd,
                               const std::vector<PreparedItem> &prepared,
                               RenderScene &scene,
                               RHI::RHIDescriptorSet *scene_set,
                               uint32_t view_offset, uint32_t lights_offset, uint32_t env_offset,
                               const std::function<uint32_t(Material &)> &material_offset_fn,
                               const Math::Frustum &cull_frustum,
                               const Math::Vec3 &cull_camera,
                               bool frustum_cull, bool cone_cull, uint32_t debug_mode,
                               RHI::PixelFormat color_format, RHI::PixelFormat depth_format,
                               bool wireframe, uint32_t &triangles_out);

            // Diagnostic accessor for automated tests (native GPU stats / indirect readback).
            RHI::RHIBuffer *currentStatsBuffer() const;
            uint64_t gpuMemoryBytes() const;

        private:
            struct CachedMeshletGpu
            {
                std::vector<GpuMeshlet> cpu_meshlets;
                std::vector<uint32_t> cpu_triangles;
                uint32_t total_triangles = 0;
                RHI::RHIBuffer *meshlet_buf = nullptr;
                RHI::RHIBuffer *meshlet_vert_buf = nullptr;
                RHI::RHIBuffer *meshlet_tri_buf = nullptr;
                RHI::RHIBuffer *expanded_vb = nullptr;
                std::vector<RHI::RHIDescriptorSet *> native_draw_sets; // 1 per flight slot
                std::vector<RHI::RHIDescriptorSet *> compute_cull_sets; // 1 per flight slot
                uint64_t compute_bound_indirect_gen = 0;
                uint64_t compute_bound_out_gen = 0;
            };

            struct FlightSlot
            {
                RHI::RHIBuffer *stats_buf = nullptr;        // native path: 4 uint32 atomic counters
                RHI::RHIBuffer *indirect_buf = nullptr;     // emulation path: 16 uint32 (64B) per prepared item
                RHI::RHIBuffer *out_indices_buf = nullptr;  // emulation path: compacted uint32 triangle indices
                uint32_t indirect_item_cap = 0;
                uint32_t out_index_cap = 0;
                uint64_t indirect_gen = 1;
                uint64_t out_gen = 1;
                uint32_t indirect_cursor = 0;
                uint32_t out_index_cursor = 0;
            };

            CachedMeshletGpu *getOrBuild(GpuMesh *gpu_mesh, const MeshData *cpu_mesh);
            bool ensureEmulationCapacity(FlightSlot &s, uint32_t items_needed, uint32_t indices_needed);
            RHI::RHIPipeline *getNativeMeshPipeline(const Material &m, RHI::PixelFormat color_fmt,
                                                    RHI::PixelFormat depth_fmt, bool wireframe);
            void destroyEntry(CachedMeshletGpu &e, bool defer);

            RHI::RHIDevice *device_ = nullptr;
            FrameAllocator *frames_ = nullptr;
            PipelineCache *pipelines_ = nullptr;
            RHI::RHIResourceLayout *mesh_layout_ = nullptr;
            bool initialized_ = false;
            bool native_mesh_path_ = false;
            bool compute_path_ = false;

            RHI::RHIResourceLayout *native_layout_ = nullptr;
            RHI::RHIResourceLayout *emu_layout_ = nullptr;
            RHI::RHIDescriptorSet *emu_draw_set_ = nullptr;
            RHI::RHIResourceLayout *cull_layout_ = nullptr;
            RHI::RHIPipeline *cull_pipeline_ = nullptr;
            std::unordered_map<uint64_t, RHI::RHIPipeline *> native_pipelines_;
            std::unordered_map<GpuMesh *, std::unique_ptr<CachedMeshletGpu>> cache_;

            std::vector<FlightSlot> slots_;
            uint32_t active_slot_ = 0;
        };

    } // namespace Render
} // namespace Genesis

#endif /* __GENESIS_MESHLET_HPP__ */
