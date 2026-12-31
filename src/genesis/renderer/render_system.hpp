/*
 * Genesis Render - render system
 *
 * Responsibilities
 *   1. Synchronise the ECS world into the GPU-side RenderScene (camera,
 *      lights, environment / IBL requests, draw items).
 *   2. Own every resource layout, render target and transient allocator used
 *      by a frame (pipelines come from the PipelineCache).
 *   3. Bake image based lighting (equirect -> cubemap -> irradiance ->
 *      prefiltered specular -> BRDF LUT) with raster passes, identically on
 *      OpenGL, Vulkan and Metal.
 *   4. Execute the built-in or custom scene pipeline, then composite screen
 *      media, AfterPost effects and the Overlay HUD on the game output.
 *
 * Frame orientation
 *   Offscreen targets always receive NDC y = -1 in row 0 (the bottom of the
 *   view) on every backend.  Only when an image is *displayed* (present pass,
 *   capture readback, 2D screen space drawing, UI) is the orientation of the
 *   destination taken into account (TargetRef::row0_top).
 */
#ifndef __GENESIS_RENDER_SYSTEM_HPP__
#define __GENESIS_RENDER_SYSTEM_HPP__

#include "ecs/components.hpp"
#include "framegraph/framegraph.h"
#include "renderer/command_buffer.hpp"
#include "renderer/frame_resources.hpp"
#include "renderer/gaussian_splat_gpu.hpp"
#include "renderer/forward_plus.hpp"
#include "renderer/gpu_driven.hpp"
#include "renderer/virtual_texture.hpp"
#include "renderer/gpu_skinning.hpp"
#include "renderer/gpu_particles.hpp"
#include "renderer/terrain_renderer.hpp"
#include "renderer/irradiance.hpp"
#include "renderer/meshlet.hpp"
#include "renderer/pipeline_cache.hpp"
#include "renderer/pipeline_graph.hpp"
#include "renderer/render_scene.hpp"
#include "renderer/render_texture.hpp"
#include "renderer/render_ubo.hpp"
#include "renderer/shadow_csm.hpp"
#include "renderer/taa.hpp"
#include "renderer/resolution.hpp"
#include "renderer/effect_quality.hpp"
#include "renderer/transparent_overdraw.hpp"
#include <deque>

namespace Genesis::Profile { struct GPU; }
#include "rhi/rhi.hpp"
#include "rhi/capabilities.hpp"
#include "text/font.hpp"

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace Genesis
{
    namespace Render
    {
#ifndef GENESIS_BATCH_VERTEX_DEFINED
#define GENESIS_BATCH_VERTEX_DEFINED
        struct BatchVertex
        {
            float position[3];
            float uv[2];
            float color[4];
            float params[4];
            float outline[4];
        };
        static_assert(sizeof(BatchVertex) == 68, "BatchVertex: 12 + 8 + 16 + 16 + 16");
#endif
        //==================================================================
        enum class GaussianComputeMode { Auto, Gpu, Cpu };

        struct RenderSettings
        {
            GaussianComputeMode gaussian_compute_mode = GaussianComputeMode::Auto;
            uint64_t gaussian_gpu_budget_bytes = 0; // 0: 128 MiB mobile, 512 MiB desktop.
            ShadingMode shading_mode = ShadingMode::CookTorrance;
            TonemapMode tonemap_mode = TonemapMode::Aces;
            SkyMode sky_mode = SkyMode::Procedural;

            float exposure = 1.0f;
            float gamma = 2.2f;
            float saturation = 1.0f;
            float vignette = 0.0f;

            // Built-in post effect applied by the present pass.
            PostEffect post_effect = PostEffect::None;
            Math::Vec4 post_params = Math::Vec4(1.0f, 2.0f, 0.0f, 0.0f); // strength, radius / size, extra, extra
            Math::Color post_tint = Math::Color(1.0f, 0.85f, 0.6f, 1.0f);

            Math::Color ambient_color = Math::Color(0.03f, 0.035f, 0.045f);
            float ambient_intensity = 1.0f;
            Math::Color sky_tint = Math::Color(0.35f, 0.55f, 0.95f);
            Math::Color ground_tint = Math::Color(0.10f, 0.09f, 0.08f);

            float env_intensity = 1.0f;
            float env_rotation_degrees = 0.0f;
            bool use_ibl = true;
            bool show_skybox = true;
            bool wireframe = false;
            bool frustum_culling = true;
            bool draw_text_components = true;

            PipelineMode pipeline_mode = PipelineMode::Forward;

            // ---- v6 FrameGraph driven dynamic pipeline ----------------
            // When true, renderFrame builds, compiles (cull/pool/order) and
            // executes an explicit FrameGraph instead of the legacy forward
            // sequence.  The legacy path stays the default and is untouched.
            bool framegraph = false;
            bool fg_shadows = true;
            bool ddgi = false, volume_fog = false, volume_clouds = false;
            float ddgi_strength = 1.f, probe_spacing = 3.f;
            Math::Vec3 probe_center{0,3.25f,0};
            uint32_t probe_budget = 12, volume_steps = 16;
            float fog_density = 0.04f, fog_height = 0.f;
            uint32_t vt_budget = 4;
            bool vt_borders = false;
            float cloud_cover = 0.68f, cloud_base = 9.f, cloud_speed = 0.035f;

            bool fg_ssao = true;
            bool fg_bloom = true;
            bool fg_show_graph_viz = false; // UI-only toggle

            // ---- v8 Data-driven Visual Pipeline Graph -----------------
            // When true, renderFrame compiles and executes `RenderSystem::pipelineGraph()`
            // (editable node DAG with parallel branches, FX filters, blend/wipe & solo).
            bool use_pipeline_graph = false;
            // Fold the display transfer into eligible terminal filters at 1:1 resolution.
            bool fuse_output = true;
            // Opt in to a bounded synchronous graphics pipeline warmup at scene load.
            bool prewarm_pipelines = false;
            // When false (default), intermediate transient RTs whose downstream consumers
            // have all finished are recycled immediately (ping-pong pooling). Set to true
            // when the Graph Studio UI needs every node's live thumbnail simultaneously.
            bool pipeline_graph_keep_node_textures = false;

            // Dynamic directional shadows (also usable on the legacy path via
            // the "shadows_enabled" master switch).
            bool shadows_enabled = false;
            uint32_t shadow_map_size = 1024;
            float shadow_bias = 0.0007f;
            float shadow_normal_bias = 0.02f;
            float shadow_strength = 0.85f;
            float shadow_pcf_radius = 1.6f;
            uint32_t shadow_cascades = 4;        // 1..4 CSM cascades in 2x2 atlas
            float shadow_max_distance = 80.0f;   // max shadow range along view -Z
            float shadow_cascade_lambda = 0.65f; // PSSM log/linear split factor
            bool shadow_debug_cascades = false;  // tint surfaces by cascade index

            // Forward+ tiled dynamic light culling (up to kMaxLights = 128)
            bool forward_plus_enabled = true;
            uint32_t forward_plus_tile_size = 16; // screen tile size in pixels (8..64)
            bool forward_plus_debug_heatmap = false;

            // Temporal Anti-Aliasing (TAA)
            bool taa_enabled = false;         // opt-in so deterministic single-frame tests stay unjittered
            float taa_blend = 0.88f;          // history accumulation weight [0..0.96]
            float taa_variance_gamma = 1.25f; // YCoCg 3x3 variance box scale [0.5..3.0]
            float taa_sharpen = 0.15f;        // mild post-resolve contrast sharpen [0..0.5]

            // P1-5: GPU Driven indirect rendering and GPU frustum/distance culling
            bool gpu_driven_enabled = true;      // auto-batches opaque shared meshes (>= min_batch) via drawIndexedIndirect
            bool gpu_cull_enabled = true;        // GPU compute sphere-frustum culling (CPU fallback on GL 4.1)
            bool gpu_cull_freeze_camera = false; // debug: freeze culling frustum and draw its wireframe
            float gpu_cull_max_distance = 0.0f;  // optional distance culling threshold (<= 0 disables)
            uint32_t gpu_driven_min_batch = 2;   // minimum shared instances per (mesh, material) to batch

            bool vrs_enabled = false;
            EffectTier effect_tier = EffectTier::Inherit;
            // Explicit fixed 1x is distinct from inheriting the Player's policy.
            // Keep that distinction through Editor saves and package exports.
            bool resolution_authored = false;
            bool resolution_floor_authored = false;
            bool resolution_budget_authored = false;
            bool dynamic_resolution = false;
            float render_scale = 1.f; // fixed scale, or ceiling when automatic
            float min_render_scale = 0.5f;
            float target_gpu_ms = 16.67f;

            void setResolutionDefaults(ResolutionPreset preset, bool authored)
            {
                resolution_authored = authored;
                resolution_floor_authored = false;
                resolution_budget_authored = false;
                const auto policy = ResolutionDefaults::forScene(preset, authored);
                dynamic_resolution = policy.automatic;
                render_scale = policy.ceiling;
                min_render_scale = policy.floor;
                target_gpu_ms = policy.target_ms;
            }

            bool inheritsResolution(ResolutionPreset preset) const
            {
                const auto policy = ResolutionDefaults::forScene(preset, false);
                return !resolution_authored && dynamic_resolution == policy.automatic &&
                       render_scale == policy.ceiling;
            }

            float resolutionCeiling(float adaptive_cap) const
            {
                if (pipeline_mode == PipelineMode::Custom) return 1.f;
                if (adaptive_cap >= 1.f || !inheritsResolution(ResolutionPreset::Adaptive))
                    return render_scale;
                return std::max(ResolutionController::clampScale(min_render_scale), adaptive_cap);
            }

            bool async_compute = false;          // opt in to a second queue for independent compute batches

            // P1-6: Mesh / Task Shader & Meshlet rendering pipeline
            bool mesh_shader_enabled = false;    // opt-in Meshlet / Object+Mesh shader path for static opaque meshes
            bool meshlet_frustum_cull = true;    // per-meshlet 6-plane frustum culling
            bool meshlet_cone_cull = true;       // per-meshlet conservative backface normal-cone culling
            bool meshlet_freeze_cull = false;    // debug: freeze meshlet cull camera (frustum + normal-cone) & draw wireframe
            uint32_t meshlet_debug_mode = 0;     // 0 = PBR, 1 = Meshlet clusters, 2 = Normal-cone heatmap

            // M3-5: Transparent overdraw analysis & optimization
            bool transparent_overdraw_view = false;       // pixel-exact GPU overdraw heatmap
            bool transparent_batch_coalescing = true;     // coalesce screen-disjoint & commutative additive batches
            bool transparent_tight_billboards = true;     // crop & octagon-chamfer sparse particle sprites
            bool transparent_alpha_discard = true;        // discard near-zero-alpha / occluded transparent pixels
            TransparentResolution transparent_particle_resolution = TransparentResolution::Full;
            float transparent_auto_half_res_fill = 2.0f;  // particle screen-fill threshold for Auto half-res
            bool transparent_transmittance_cull = false;  // front-to-back CPU alpha transmittance occlusion cull
            float transparent_max_particle_screen_size = 0.0f; // 0 = off, >0 fades/culls giant near-camera particles
            uint32_t transparent_overdraw_budget = 0;     // 0 = unlimited, >0 caps overlapping CPU particle layers

            // SSAO
            float ssao_radius = 0.35f;
            float ssao_bias = 0.025f;
            float ssao_intensity = 1.6f;
            float ssao_power = 2.2f;

            // Bloom
            float bloom_threshold = 1.0f;
            float bloom_knee = 0.5f;
            float bloom_intensity = 0.55f;
            float bloom_blur_radius = 1.5f;

            uint32_t hdr_width = 1280;
            uint32_t hdr_height = 720;
        };

        //==================================================================
        enum class PassDisplay { Color, Depth, Red, Hdr, Normal, Position, Linear };

        struct GraphSourcePass
        {
            RHI::RHITexture *texture;
            PassDisplay display;
        };

        struct GraphSourceImage
        {
            RHI::RHITexture *color = nullptr;
            bool row0_top = false;
            std::vector<GraphSourcePass> passes;
            std::string error;
            bool ray_queue = false;
            bool ray_tile_overlay = false;
            uint32_t ray_tile_capacity = 0;
            RHI::Feature route;
            std::string fallback_reason;
        };

        struct PassRoute
        {
            uint32_t node;
            RHI::Feature feature;
            std::string detail;
            const char *reason() const { return detail.empty() ? feature.reason : detail.c_str(); }
        };

        struct PassPreview
        {
            std::string pass;
            std::string attachment;
            uint32_t node = 0;
            uint32_t width = 0, height = 0;
            bool depth = false;
            RenderTexturePtr thumbnail;
        };

        // Logical color attachment sizes. Excludes tile compression, GPU caches
        // and any driver padding. This is not a measurement of DRAM traffic.
        struct PipelineWarmup
        {
            PipelineCounts warm, first, last;
            double elapsed_ms = 0;
            bool requested = false, limited = false, first_ready = false;
        };

        struct PostStats
        {
            uint32_t draws = 0;
            uint32_t targets = 0;
            uint64_t write_bytes = 0;
            uint64_t target_bytes = 0; // SSAO, bloom and Visual Graph pool
            uint64_t capture_bytes = 0;
            const char *output = "standard";
        };

        struct RenderStats
        {
            Gaussian::SplatRenderStats gaussian;
            uint32_t draw_calls = 0;
            uint32_t triangles = 0;
            uint32_t opaque_items = 0;
            uint32_t transparent_items = 0;
            uint32_t culled_items = 0;
            uint32_t active_lights = 0;
            uint32_t meshes = 0;
            uint32_t materials = 0;
            uint32_t command_buffers = 0;
            uint32_t commands = 0;
            uint32_t batched_quads = 0;
            uint32_t passes = 0;
            PostStats post;
            uint32_t feedback_skips = 0; // draws skipped because they sampled the target being rendered
            uint32_t particles = 0;
            uint32_t particle_batches = 0;
            uint32_t gpu_particle_emitters = 0, gpu_particles = 0, particle_fallbacks = 0;
            uint32_t particle_dispatches = 0;
            uint64_t particle_upload_bytes = 0;
            uint32_t mesh_particles = 0, particle_mesh_draws = 0, particle_mesh_fallbacks = 0;
            uint32_t soft_particles = 0, particle_depth_passes = 0, particle_depth_fallbacks = 0;
            uint32_t surface_layer_draws = 0, surface_layer_shadow_draws = 0;
            uint32_t surface_fx_draws = 0, surface_fx_depth_passes = 0, surface_fx_fallbacks = 0;
            uint32_t background_captures = 0; // shared by transmission and distortion
            uint32_t trails = 0;
            uint32_t trail_segments = 0;
            TransparentOverdrawStats overdraw;
            EffectQuality quality;
            uint32_t shadow_atlas = 0, shadow_cascades = 0;
            uint32_t reflection_steps = 0, volume_steps = 0;
            uint32_t fp_tiles_x = 0;
            uint32_t fp_tiles_y = 0;
            uint32_t fp_local_lights = 0;
            uint32_t fp_max_lights_per_tile = 0;
            float fp_avg_lights_per_tile = 0.0f;
            bool taa_active = false;
            uint32_t taa_history_frames = 0;
            RHI::ShadingRateResult vrs;
            bool vrs_requested = false;
            uint32_t scene_width = 0, scene_height = 0, output_width = 0, output_height = 0;
            float render_scale = 1;
            const char *resolution_source = "fixed";
            double resolution_ms = 0;
            CullQueueStats cull_queue;
            uint32_t hybrid_width = 0, hybrid_height = 0; // Last rendered Hybrid source
            uint32_t ray_queues = 0, ray_tile_capacity = 0;
            bool ray_tile_overlay = false;
            StreamingStats streaming;
            AtmosphereStats atmosphere;
            uint32_t terrain_tiles = 0, terrain_uploads = 0, vegetation_instances = 0, vegetation_far = 0;
            uint32_t skin_gpu = 0, skin_cpu = 0, skin_dispatches = 0;
            uint32_t ik_solved = 0, lod_characters = 0;
            uint32_t gpu_driven_batches = 0;
            uint32_t gpu_driven_submitted_instances = 0;
            uint32_t gpu_driven_visible_instances = 0;
            uint32_t gpu_driven_culled_instances = 0;
            uint32_t gpu_driven_indirect_draws = 0;
            uint32_t gpu_driven_shadow_indirect_draws = 0;
            const char *gpu_driven_path = "off";
            uint32_t meshlet_total = 0;
            uint32_t meshlet_visible = 0;
            uint32_t meshlet_frustum_culled = 0;
            uint32_t meshlet_cone_culled = 0;
            uint32_t meshlet_draws = 0;
            const char *meshlet_path = "off";
            double scene_ms = 0.0;
            double present_ms = 0.0;
            uint64_t uniform_bytes = 0;
            uint64_t frame_index = 0;
            bool editor_skipped_main = false; // actual execution, not the host's request
            const char *requested_pipeline = "none";
            const char *effective_pipeline = "none";
            std::string pipeline_fallback;
        };

        //==================================================================
        class RenderSystem : public ECS::System
        {
        public:
            explicit RenderSystem(RHI::RHIDevice *device);
            ~RenderSystem() override;

            bool initialize(uint32_t width, uint32_t height, const std::string &ttf_path = "");
            void shutdown();
            void resize(uint32_t width, uint32_t height);
            uint32_t width() const { return settings_.hdr_width; }
            uint32_t height() const { return settings_.hdr_height; }
            // Optional logical viewport override reported to scripts (`renderer.width/height`)
            // when an embedded preview viewport (e.g. Editor Game Tab) hosts the game.
            // Pass (0, 0) to restore the main render target dimensions.
            void setLogicalViewportSize(uint32_t w, uint32_t h) { logical_w_ = w; logical_h_ = h; }
            bool hasLogicalViewportOverride() const { return logical_w_ > 0 && logical_h_ > 0; }
            uint32_t logicalWidth() const { return logical_w_ ? logical_w_ : width(); }
            uint32_t logicalHeight() const { return logical_h_ ? logical_h_ : height(); }
            // When true, suppresses screen media and built-in AfterPost/Overlay on the main present target
            // (used by Editor when overlays are routed into an offscreen Game Preview viewport).
            void setSuppressPresentOverlays(bool suppress) { suppress_present_overlays_ = suppress; }
            bool suppressPresentOverlays() const { return suppress_present_overlays_; }

            const char *name() const override { return "RenderSystem"; }
            int32_t order() const override { return 200; }
            void update(ECS::World &world, float delta_time) override;

            // ---- frame -----------------------------------------------
            void syncFromWorld(ECS::World &world, float delta_time);
            void resetResolution()
            {
                resolution_ = {};
                calibration_ = {};
                resolution_pending_.clear();
                resolution_ms_ = 0;
                missing_timings_ = 0;
            }
            bool calibratingQuality() const
            {
                if (!quality_device_.mobile || !calibration_.active() ||
                    settings_.pipeline_mode == PipelineMode::Custom) return false;
                const auto q = effectQuality();
                return q.requested == EffectTier::Auto && q.effective != EffectTier::Low;
            }
            void sampleResolution(const std::shared_ptr<Profile::GPU> &gpu);
            void setQualityDefaults(EffectTier tier, uint32_t ram_mib, bool mobile = false)
            {
                default_tier_ = tier;
                quality_device_ = {ram_mib, device_->info().max_texture_size, device_->info().supports_compute, mobile};
                calibration_ = {};
            }
            const QualityDevice &qualityDevice() const { return quality_device_; }
            EffectQuality effectQuality() const
            {
                return EffectQuality::resolve(settings_.effect_tier == EffectTier::Inherit ?
                                              default_tier_ : settings_.effect_tier, quality_device_, calibration_.cap());
            }
            void setAdaptiveCap(float cap) { adaptive_cap_ = ResolutionController::clampScale(cap); }
            void renderFrame(ECS::World &world, float delta_time, bool present_to_swapchain);
            // Renders into an internal RGBA8 target and reads it back
            // (row 0 = top of the image).  Used by tests and screenshots.
            bool renderAndCapture(ECS::World &world, float delta_time,
                                  std::vector<uint8_t> &rgba_out, uint32_t &width, uint32_t &height);

            // Negative preview time restores the runtime clock. Never change global shader time when scrubbing.
            void previewSurfaceFx(float seconds) { surface_preview_ = seconds; }
            void resetSurfaceFx() { surface_start_ = time_; surface_preview_ = -1.f; auto_half_res_latched_ = false; }
            float surfaceTime() const { return surface_preview_ >= 0.f ? surface_preview_ : float(time_ - surface_start_); }
            RenderSettings &settings() { return settings_; }
            const RenderSettings &settings() const { return settings_; }
            RenderScene &scene() { return *scene_; }
            const RenderScene &scene() const { return *scene_; }
            RenderStats &stats() { return stats_; }
            const RenderStats &stats() const { return stats_; }
            CameraState &camera() { return camera_; }
            // Inspect the last main-view gather synchronously. GPU-driven draws
            // can defer culling; these bounds are not proof of visible pixels.
            template <class Visitor>
            void visitMainViewBounds(Visitor &&visit) const
            {
                for (const auto &item : opaque_items_) visit(item.entity, item.world_bounds);
                for (const auto &item : transparent_items_) visit(item.entity, item.world_bounds);
            }
            RHI::RHIDevice *device() { return device_; }
            FrameAllocator &frames() { return frames_; }
            PipelineCache &pipelines() { return pipelines_; }
            const PipelineWarmup &pipelineWarmup() const { return warmup_; }
            void onSceneLoaded(ECS::World &world, bool headless);
            void prewarmPipelines(ECS::World &world, bool headless);
            Text::Font *font() { return font_.ready() ? &font_ : nullptr; }
            const GpuSkinning &skinning() const { return skinning_; }
            // Submissions are consumed once per frame. The caller owns the cloud
            // and must keep it alive and unchanged until rendering finishes.
            void submitGaussianCloud(const Gaussian::GaussianSplatCloud *cloud,
                                     const Gaussian::SplatSettings &settings = Gaussian::SplatSettings::gsplatExact());
            bool supportsGaussianGpuCompute();
            void setGaussianAssetRoot(const std::string &root);
            // Borrowed until cache eviction or shutdown. A failed reload keeps the last valid cloud.
            const Gaussian::GaussianSplatCloud *getOrLoadGaussianCloud(const std::string &path,
                                                                       std::string *error = nullptr);
            bool reloadGaussianCloud(const std::string &path, std::string *error = nullptr);
            void invalidateGaussianCloud(const std::string &path);
            const Gaussian::SplatRenderStats &lastGaussianStats() const { return stats_.gaussian; }
            const GpuParticles &gpuParticles() const { return gpu_particles_; }
            const RenderTexturePtr &hdrTarget() const { return hdr_target_; }
            // Compiled FrameGraph of the last FG-mode frame (may be null).
            FrameGraph::FrameGraph *frameGraph() const { return fg_.get(); }
            // Editable Visual Pipeline Graph (node/pin/link DAG).
            PipelineGraph &pipelineGraph() { return pipeline_graph_; }
            const PipelineGraph &pipelineGraph() const { return pipeline_graph_; }
            // Returns the GPU texture produced by `node_id` (slot 0) on the last
            // visual-graph frame, or nullptr if not available (for node thumbnails).
            RHI::RHITexture *pipelineNodeTexture(uint32_t node_id) const;
            using GraphImageSource = std::function<GraphSourceImage(const GraphNode &, const CameraState &, RHI::RHICommandBuffer *, bool)>;
            void setRaySources(GraphImageSource ray, GraphImageSource hybrid)
            { ray_source_ = std::move(ray); hybrid_source_ = std::move(hybrid); }

            // Host-owned commands run once per frame, independent of scene camera events.
            void setEditorViewCommands(CommandBufferPtr commands)
            {
                editor_view_commands_ = std::move(commands);
                setEditorViewportOutput({}, false);
            }
            // One frame only. The host UI displays this resolved 3D viewport and
            // may declare the main image behind it unused. Captures always keep it.
            void setEditorViewportOutput(RenderTexturePtr output, bool allow_skip_main)
            {
                editor_viewport_output_ = std::move(output);
                editor_allow_skip_main_ = allow_skip_main;
                editor_canvas_only_ = false;
            }
            // Display a node on its actual mesh for the next rendered frame.
            // Never changes the material, descriptors, saved graph or undo history.
            bool previewMaterialNode(const MaterialPtr &material, int node, std::string &error);
            // A 2D canvas is composed by the UI callback, without a 3D resolve.
            void setEditorCanvasOnly()
            {
                setEditorViewportOutput({}, true);
                editor_canvas_only_ = true;
            }
            // Editor-only display target for the actual game frame before host UI.
            void setGameViewTarget(RenderTexturePtr target) { game_view_target_ = std::move(target); }
            const std::string &pipelineSourceError() const { return source_error_; }
            void inspectRoutes(bool enable) { inspect_routes_ = enable; }
            const std::vector<PassRoute> &passRoutes() const { return pass_routes_; }
            void inspectPasses(bool enable, int expanded = -1) { inspect_passes_ = enable; expanded_preview_ = expanded; }
            const std::vector<PassPreview> &passPreviews() const { return pass_previews_; }

            // Dynamic shadow map colour-depth texture (null until enabled).
            RHI::RHITexture *shadowMapTexture() const;
            // Forward+ tiled light grid texture (8 RGBA8 texels per tile).
            RHI::RHITexture *lightGridTexture() const { return light_grid_tex_; }
            const ForwardPlusCuller &forwardPlusCuller() const { return fp_culler_; }
            const CascadeShadowData &shadowCascades() const { return shadow_csm_; }
            void resetTaaHistory();
            GpuDrivenRenderer &gpuDriven() { return gpu_driven_; }
            const GpuDrivenRenderer &gpuDriven() const { return gpu_driven_; }
            void resetFrozenCullFrustum() { gpu_cull_frozen_valid_ = false; }
            MeshletRenderer &meshlets() { return meshlet_; }
            const MeshletRenderer &meshlets() const { return meshlet_; }
            void resetFrozenMeshletCull() { meshlet_frozen_valid_ = false; }
            // P1-4: GPU memory accounting & safe deferred LRU texture eviction.
            void collectGpuMemoryStats(Assets::MemoryCategoryStats &out_textures,
                                       Assets::MemoryCategoryStats &out_meshes,
                                       Assets::MemoryCategoryStats &out_render_targets,
                                       Assets::MemoryCategoryStats &out_transient_rings,
                                       std::vector<Assets::ResidentResourceInfo> *out_items = nullptr) const;
            Assets::EvictionResult enforceGpuTextureBudget(uint64_t max_bytes, uint64_t min_age_frames = 2);
            bool iblReady() const { return ibl_ready_; }
            ECS::World *currentWorld() const { return world_; }

            // ---- IBL -------------------------------------------------
            struct IblBakeSettings
            {
                uint32_t cubemap_size = 256;
                uint32_t irradiance_size = 64;
                uint32_t prefiltered_size = 256;
                uint32_t brdf_lut_size = 256;
                uint32_t prefilter_samples = 256;
                uint32_t brdf_samples = 512;
            };
            bool bakeIBL(const std::string &hdr_equirect_path, const IblBakeSettings &settings);
            bool bakeIBLFromImage(const ImageData &image, const IblBakeSettings &cfg);
            bool bakeProceduralIBL(const IblBakeSettings &settings);
            const std::string &environmentSource() const { return env_source_path_; }
            void releaseIBL();

            // ---- scene registration ----------------------------------
            uint32_t registerModel(const ModelData &model, const std::string &name_hint = "");
            struct EntityMeshBinding
            {
                ECS::Entity entity;
                std::vector<uint32_t> mesh_indices;
                std::vector<int32_t> material_overrides;
                std::vector<RHI::RHIBuffer *> animated_vertex_buffers;
            };
            void bindEntityMeshes(const EntityMeshBinding &binding);
            const std::unordered_map<uint32_t, EntityMeshBinding> &bindings() const { return bindings_; }
            const EntityMeshBinding *binding(ECS::Entity e) const;
            // Shared by the inspector and the renderer, excluding the cube fallback.
            GpuMesh *particleSourceMesh(const ECS::World &world, ECS::Entity source) const;

            // ---- programmable rendering ------------------------------
            RenderTexturePtr createRenderTexture(const std::string &name, uint32_t width, uint32_t height,
                                                 bool hdr = false, bool depth = true);
            void addCommandBuffer(CameraEvent event, const CommandBufferPtr &cb);
            void removeCommandBuffer(CameraEvent event, const CommandBufferPtr &cb);
            void clearCommandBuffers();
            // Tag registrations made during a script call, not the buffer itself:
            // the same buffer may also be submitted independently by the host.
            class ScriptCommandScope
            {
            public:
                ScriptCommandScope(RenderSystem *render, const void *owner);
                ~ScriptCommandScope();
                ScriptCommandScope(const ScriptCommandScope &) = delete;
                ScriptCommandScope &operator=(const ScriptCommandScope &) = delete;
            private:
                RenderSystem *render_;
                const void *previous_;
            };
            // A null owner removes all script registrations on scene replacement.
            void clearScriptCommandBuffers(const void *owner = nullptr);
            const std::vector<CommandBufferPtr> &commandBuffers(CameraEvent event) const
            {
                return injected_[(size_t)event].buffers;
            }
            // Executed once, next frame (Forward: before post; Custom: in
            // submission order), then dropped.
            void executeCommandBuffer(const CommandBufferPtr &cb);
            // Command buffers that build the whole frame in PipelineMode::Custom.
            void addCustomCommandBuffer(const CommandBufferPtr &cb);
            void removeCustomCommandBuffer(const CommandBufferPtr &cb);
            const std::vector<CommandBufferPtr> &customCommandBuffers() const { return custom_.buffers; }
            // Per-frame immediate buffers (cleared after each frame).
            CommandBuffer &immediate(CameraEvent event) { return immediate_[(size_t)event]; }

            // Persistent scene underlay. Supply tightly packed top-down sRGB RGBA8
            // before renderFrame; the source pixels can be reused immediately.
            bool updateSceneBackground(const std::vector<uint8_t> &rgba, uint32_t width, uint32_t height, bool mirror);
            void clearSceneBackground();
            // Borrowed, uncropped and unmirrored. Rebind on size change or clear.
            RHI::RHITexture *sceneBackgroundTexture() const { return background_.texture; }

            // Replace this frame's z-sorted ECS sprite/video layer. It is drawn
            // after scene post-processing, before AfterPost and the Overlay HUD,
            // independently of script registrations and immediate().clear().
            CommandBuffer &beginWorld2D() { world_2d_.clear(); return world_2d_; }
            CommandBuffer &beginUICanvas() { ui_canvas_.clear(); return ui_canvas_; }
            CommandBuffer &beginScreenMedia()
            {
                screen_media_.clear();
                return screen_media_;
            }

            // Submit once per frame. Each scene pass resolves the entity after
            // transform propagation and sorts the quad with its own camera.
            struct WorldSprite
            {
                ECS::Entity entity;
                RHI::RHITexture *texture;
                RHI::RHISampler *sampler;
                Math::Vec2 size;
                Math::Vec4 uv;
                Math::Color tint;
                bool billboard;
                bool depth_test;
            };
            void submitWorldSprite(const WorldSprite &sprite) { world_sprites_.push_back(sprite); }

            // Descriptor set binding `texture` for a batch / UI draw (cached,
            // released automatically when the texture goes away).
            RHI::RHIDescriptorSet *textureSet(RHI::RHIResourceLayout *layout, RHI::RHITexture *texture,
                                              RHI::RHISampler *sampler, bool dynamic_ubo_at_binding0);
            void forgetTexture(RHI::RHITexture *texture);
            // Hot-reloads any cached texture & material slots referencing `path` (and IBL if matching).
            size_t reloadImportedTexture(const std::string &path);
            // Hot-reloads the global SDF font atlas from a TTF/OTF file.
            bool reloadFont(const std::string &ttf_path, uint32_t atlas_size = 1024, float glyph_pixels = 56.0f);

            // UI hook, called inside the final pass on the presented image.
            using PostPresentCallback = void (*)(RHI::RHICommandBuffer *cmd, const TargetRef &target, void *user);
            void setPostPresentCallback(PostPresentCallback cb, void *user)
            {
                post_present_callback_ = cb;
                post_present_user_ = user;
            }

            // ---- debug drawing (flushed every frame) -----------------
            void drawLine(const Math::Vec3 &a, const Math::Vec3 &b, const Math::Color &color);
            void drawBox(const Math::AABB &box, const Math::Color &color);
            void drawSphere(const Math::Vec3 &center, float radius, const Math::Color &color, int segments = 24);
            void clearDebugLines();

            // Layouts shared with the UI renderer.
            RHI::RHIResourceLayout *uiLayout() const { return ui_layout_; }
            RHI::RHIResourceLayout *batchLayout() const { return batch_layout_; }
            RHI::RHISampler *linearClampSampler() const { return linear_clamp_; }

        private:
            friend class FrameExecutor;
            RHI::RHIResourceLayout *surfaceLayerLayout(bool shadow);
            RHI::RHIDescriptorSet *surfaceLayerSet(bool shadow, RHI::RHITexture *depth = nullptr);
            RHI::RHIResourceLayout *surfaceFxLayout();
            RHI::RHIDescriptorSet *surfaceFxSet(RHI::RHITexture *background, RHI::RHITexture *depth);

            PipelineKey batchKey(const TargetRef &target, bool test, BlendPreset blend, bool overdraw = false) const;
            struct ParticleVariant { bool soft, mesh, gpu; };
            RHI::RHIResourceLayout *particleLayout(ParticleVariant variant);
            PipelineKey particleKey(const TargetRef &target, bool test, BlendPreset blend, ParticleVariant variant,
                                    bool overdraw = false);
            RHI::RHIDescriptorSet *particleDepthSet(RHI::RHITexture *color, RHI::RHISampler *sampler,
                                                     RHI::RHITexture *depth);
            PipelineKey shadowKey(const TargetRef &target, bool layer = false) const;
            PipelineKey meshKey(const Material &material, ShadingMode mode, bool background, const TargetRef &target,
                                bool compact, bool overdraw = false) const;
            Material *meshMaterial(const ECS::MeshComponent &mc, const EntityMeshBinding &binding,
                                   size_t slot, const GpuMesh &mesh) const;
            bool createLayouts();
            bool createTargets(uint32_t width, uint32_t height);
            bool ensureCaptureTarget();
            void collectPostStats();
            void destroyTargets();
            RHI::RHIFramebuffer *faceFramebuffer(RHI::RHITexture *texture, uint32_t mip, uint32_t layer,
                                                 RHI::PixelFormat format, const std::string &name);
            RHI::RHITexture *createCubeTexture(uint32_t size, uint32_t mips, const std::string &name,
                                               RHI::PixelFormat &format_inout);
            void writeSceneDescriptorSet();
            void writeSceneDescriptorSet(RHI::RHIDescriptorSet *set, RHI::RHITexture *shadow_tex,
                                         RHI::RHITexture *light_grid_tex);
            void writeSkyboxDescriptorSet();
            void executeFrame(RHI::RHICommandBuffer *cmd, ECS::World &world, float delta_time, const TargetRef &present,
                              bool run_ui);
            void finishFrame();
            TargetRef swapchainTarget();

            RHI::RHIDevice *device_ = nullptr;
            std::unique_ptr<RenderScene> scene_;
            RenderSettings settings_;
            RenderStats stats_;
            CameraState camera_;
            VirtualStreamer streamer_;
            FrameAllocator frames_;
            PipelineCache pipelines_;
            PipelineWarmup warmup_;
            PipelineCounts frame_start_;
            Text::Font font_;
            ECS::World *world_ = nullptr;
            bool initialized_ = false;
            bool ibl_ready_ = false;
            double time_ = 0.0, surface_start_ = 0.0;
            float surface_preview_ = -1.f;
            double wind_offset_ = 0.0;
            uint64_t wind_revision_ = 0;
            uint64_t exec_serial_ = 0;       // unique per executed frame (material UBO caching)
            float camera_aspect_override_ = 0.0f;

            // Resource layouts
            RHI::RHIResourceLayout *physical_layout_ = nullptr;
            RHI::RHIResourceLayout *surface_layer_layout_ = nullptr, *shadow_layer_layout_ = nullptr;
            RHI::RHIResourceLayout *surface_fx_layout_ = nullptr;
            RHI::RHIResourceLayout *transmission_layout_ = nullptr;
            RHI::RHIResourceLayout *mesh_layout_ = nullptr;   // sets 0..2 of the mesh pipelines
            RHI::RHIResourceLayout *skybox_layout_ = nullptr; // set 0 scene + set 1 sky textures
            RHI::RHIResourceLayout *post_layout_ = nullptr;   // set 0: PostParams (dyn) + source
            RHI::RHIResourceLayout *ibl_layout_ = nullptr;    // set 0: IBLParams (dyn) + sources
            RHI::RHIResourceLayout *line_layout_ = nullptr;   // push constants only
            RHI::RHIResourceLayout *shadow_layout_ = nullptr; // 2 mat4 push constants, no sets
            RHI::RHIResourceLayout *batch_layout_ = nullptr;  // set 0: BatchParams (dyn) + texture
            RHI::RHIResourceLayout *ui_layout_ = nullptr;     // push constants + texture

            // Long lived descriptor sets (immutable while frames are in flight)
            RHI::RHIDescriptorSet *scene_set_ = nullptr;
            RHI::RHIDescriptorSet *per_draw_set_ = nullptr;
            RHI::RHIResourceLayout *particle_layouts_[2][3]{}; // [depth fade][sprite, CPU mesh, GPU mesh]
            RHI::RHIDescriptorSet *particle_chunk_ = nullptr;
            RHI::RHIDescriptorSet *skybox_set_ = nullptr;
            RHI::RHIDescriptorSet *ibl_set_equirect_ = nullptr;
            RHI::RHIDescriptorSet *ibl_set_cube_ = nullptr;
            struct TextureSetEntry
            {
                RHI::RHIDescriptorSet *set = nullptr;
                RHI::RHITexture *texture = nullptr;
            };
            std::unordered_map<uint64_t, TextureSetEntry> texture_sets_;

            // IBL resources
            RHI::RHITexture *env_equirect_ = nullptr;
            RHI::RHITexture *env_cubemap_ = nullptr;
            RHI::RHITexture *irradiance_cubemap_ = nullptr;
            RHI::RHITexture *prefiltered_cubemap_ = nullptr;
            RHI::RHITexture *brdf_lut_ = nullptr;
            RHI::RHISampler *ibl_sampler_ = nullptr;
            RHI::RHISampler *linear_clamp_ = nullptr;
            RHI::RHISampler *nearest_clamp_ = nullptr;
            uint32_t prefilter_mip_levels_ = 1;
            std::string env_source_path_;
            std::unordered_map<uint64_t, RHI::RHIFramebuffer *> face_framebuffers_;

            // Targets
            void prepareResolution(RHI::RHICommandBuffer *cmd, const TargetRef &output);
            ResolutionController resolution_;
            EffectTier default_tier_ = EffectTier::Scene;
            QualityDevice quality_device_;
            QualityCalibration calibration_;
            float adaptive_cap_ = 1.f;
            std::deque<std::shared_ptr<Profile::GPU>> resolution_pending_;
            double resolution_ms_ = 0;
            unsigned missing_timings_ = 0;
            RenderTexturePtr hdr_target_;     // camera HDR scene colour + depth
            Gaussian::GaussianSplatRenderer graph_splat_renderer_;
            Gaussian::GaussianGpuPipeline gaussian_gpu_;
            bool gaussian_gpu_checked_ = false;
            std::vector<Gaussian::CloudBatchEntry> gaussian_submissions_;
            struct SplatSource
            {
                Gaussian::GaussianSplatCloud cloud;
                std::string error;
                uint64_t last_used = 0, next_check = 0;
                int64_t modified = 0;
                bool dirty = true;
            };
            std::string gaussian_root_;
            std::string gaussianPath(const std::string &path) const;
            std::unordered_map<std::string, SplatSource> gaussian_sources_;
            std::string source_error_;
            bool inspect_routes_ = false;
            std::vector<PassRoute> pass_routes_;
            GraphImageSource ray_source_, hybrid_source_;
            bool inspect_passes_ = false;
            int expanded_preview_ = -1;
            std::vector<RenderTexturePtr> graph_scene_targets_;
            struct NodePreview
            {
                std::weak_ptr<Material> target;
                std::weak_ptr<const MaterialProgram> source;
                int node = 0;
                MaterialGraphCode code{};
            } node_preview_;
            CommandBufferPtr editor_view_commands_;
            RenderTexturePtr editor_viewport_output_;
            bool editor_allow_skip_main_ = false;
            bool editor_canvas_only_ = false;
            // The game and graph may consume their own shadow map in the same frame.
            RenderTexturePtr editor_shadow_rt_;
            RHI::RHIDescriptorSet *editor_scene_set_ = nullptr;
            RHI::RHITexture *default_light_grid_ = nullptr; // 8x1 zero-count fallback grid
            RHI::RHITexture *light_grid_tex_ = nullptr;
            uint32_t light_grid_w_ = 0, light_grid_h_ = 0;
            std::vector<uint8_t> light_grid_last_bytes_;
            RHI::RHITexture *editor_light_grid_tex_ = nullptr;
            uint32_t editor_light_grid_w_ = 0, editor_light_grid_h_ = 0;
            std::vector<uint8_t> editor_light_grid_last_bytes_;
            ForwardPlusCuller fp_culler_;
            GpuDrivenRenderer gpu_driven_;
            GpuSkinning skinning_;
            GpuParticles gpu_particles_;
            TerrainRenderer terrain_;
            std::unique_ptr<IrradianceVolume> volume_;
            RenderTexturePtr atmosphere_target_;
            RenderTexturePtr transparent_half_rt_;
            bool auto_half_res_latched_ = false;
            ScreenOverdrawAnalyzer overdraw_analyzer_;
            RHI::RHIResourceLayout *atmosphere_layout_ = nullptr;
            RHI::RHIDescriptorSet *atmosphereSet(RHI::RHITexture *hdr, RHI::RHITexture *depth);
            MeshletRenderer meshlet_;
            bool gpu_cull_frozen_valid_ = false;
            Math::Mat4 gpu_cull_frozen_vp_ = Math::Mat4::identity();
            Math::Mat4 gpu_cull_frozen_inv_vp_ = Math::Mat4::identity();
            Math::Vec3 gpu_cull_frozen_pos_ = Math::Vec3(0.0f);
            bool gpu_cull_frozen_z01_ = false;
            bool meshlet_frozen_valid_ = false;
            Math::Mat4 meshlet_frozen_vp_ = Math::Mat4::identity();
            Math::Mat4 meshlet_frozen_inv_vp_ = Math::Mat4::identity();
            Math::Vec3 meshlet_frozen_pos_ = Math::Vec3(0.0f);
            bool meshlet_frozen_z01_ = false;
            RenderTexturePtr game_view_target_;
            std::vector<PassPreview> pass_previews_;
            RenderTexturePtr capture_target_; // RGBA8, row 0 = top (renderAndCapture)
            std::vector<std::weak_ptr<RenderTexture>> render_textures_;
            RHI::RHIRenderPass *swapchain_load_pass_ = nullptr;
            RHI::PixelFormat swapchain_load_format_ = RHI::PixelFormat::Undefined;
            struct ScratchTarget
            {
                RenderTexturePtr texture;
                uint64_t last_frame = 0;
            };
            std::vector<ScratchTarget> scratch_targets_; // blit and transmission snapshots

            // ---- FrameGraph extended-effect chain (v6) ------------------
            // Persistent square directional shadow map (RGBA16F depth + depth).
            RenderTexturePtr shadow_rt_;
            uint32_t shadow_rt_size_ = 0;
            CascadeShadowData shadow_csm_;
            bool shadow_active_ = false;
            // Ping-pong HDR history buffers for Temporal Anti-Aliasing (TAA).
            RenderTexturePtr taa_history_[2];
            uint32_t taa_w_ = 0, taa_h_ = 0;
            uint32_t taa_write_index_ = 0;
            bool taa_history_valid_ = false;
            uint32_t taa_history_frames_ = 0;
            uint64_t taa_sample_index_ = 0;
            Math::Mat4 taa_prev_vp_ = Math::Mat4::identity();
            Math::Vec3 taa_prev_cam_pos_ = Math::Vec3(0.0f);
            Math::Vec3 taa_prev_cam_fwd_ = Math::Vec3(0.0f, 0.0f, -1.0f);
            Math::Vec2 taa_prev_jitter_uv_ = Math::Vec2(0.0f);
            // Half-resolution SSAO / bloom targets (created on demand).
            // Each chain overwrites its raw image with blurV only after
            // blurH has consumed it. The two chains share horizontal scratch.
            RenderTexturePtr fg_temp_a_;
            RenderTexturePtr fg_ao_final_;
            RenderTexturePtr fg_bloom_final_;
            uint32_t fg_chain_w_ = 0, fg_chain_h_ = 0;
            RHI::RHIResourceLayout *fg_single_layout_ = nullptr;    // FgParams + 1 filterable texture
            RHI::RHIResourceLayout *fg_nearest_layout_ = nullptr;     // FgParams + 1 nearest-only texture
            RHI::RHIResourceLayout *fg_composite_layout_ = nullptr; // FgParams + hdr/ao/bloom
            RHI::RHIResourceLayout *fg_color_depth_layout_ = nullptr;       // FgParams + hdr/history/depth(unfilterable)
            struct FgSetEntry
            {
                RHI::RHIDescriptorSet *set = nullptr;
                RHI::RHITexture *textures[3] = {nullptr, nullptr, nullptr};
            };
            std::unordered_map<uint64_t, FgSetEntry> fg_sets_;
            std::unique_ptr<FrameGraph::FrameGraph> fg_;
            PipelineGraph pipeline_graph_;
            std::vector<RenderTexturePtr> graph_rt_pool_;
            std::unordered_map<uint32_t, RHI::RHITexture *> graph_node_textures_;

            RenderTexturePtr acquireGraphTarget(size_t slot_index, uint32_t w, uint32_t h, RHI::RHICommandBuffer *cmd);
            void ensureShadowMap();
            bool ensureEditorSceneSet(bool needs_shadow, uint32_t grid_w = 0, uint32_t grid_h = 0);
            bool uploadLightGrid(bool editor, uint32_t grid_w, uint32_t grid_h, const std::vector<uint8_t> &rgba);
            bool ensureTaaTargets(uint32_t w, uint32_t h, RHI::RHICommandBuffer *cmd);
            void ensureEffectChain(uint32_t full_w, uint32_t full_h, bool ao, bool bloom,
                                   RHI::RHICommandBuffer *cmd);
            void destroyEffectChain();
            // Descriptor set for a single-source FG effect (dynamic FgParams
            // at binding 0 + combined sampler at binding 1).
            RHI::RHIDescriptorSet *fgSingleSet(RHI::RHIResourceLayout *layout, RHI::RHITexture *texture, bool nearest = false);
            // Three-source composite set (bindings 1 hdr, 2 ao, 3 bloom).
            RHI::RHIDescriptorSet *fgCompositeSet(RHI::RHITexture *hdr, RHI::RHITexture *ao,
                                                  RHI::RHITexture *bloom);
            // TAA and camera filters use HDR, optional history and nearest-only depth.
            RHI::RHIDescriptorSet *fgColorDepthSet(RHI::RHITexture *hdr, RHI::RHITexture *history,
                                                   RHI::RHITexture *depth);

            // Fullscreen quad
            RHI::RHIBuffer *quad_vb_ = nullptr;
            RHI::RHITexture *white_ = nullptr;         // 1x1 white for untextured batches
            RHI::RHITexture *soft_particle_ = nullptr; // 64x64 procedural radial soft disc
            RHI::RHITexture *spark_particle_ = nullptr; // 64x64 procedural streak/spark
            RHI::RHITexture *ring_particle_ = nullptr;  // 64x64 procedural shockwave ring
            RHI::RHITexture *smoke_particle_ = nullptr; // 64x64 procedural organic smoke puff
            RHI::RHITexture *star_particle_ = nullptr;  // 64x64 procedural 4-point flare star
            TextureAlphaHull soft_hull_{}, spark_hull_{}, ring_hull_{}, smoke_hull_{}, star_hull_{};

            struct SceneBackground
            {
                RHI::RHITexture *texture = nullptr;
                std::vector<RHI::RHIBuffer *> uploads;
                RHI::RHIBuffer *pending = nullptr;
                bool mirror = false;
            } background_;
            void uploadSceneBackground(RHI::RHICommandBuffer *cmd);

            // Draw lists of the main camera
            std::vector<RenderItem> opaque_items_;
            std::vector<RenderItem> transparent_items_;
            std::unordered_map<uint32_t, EntityMeshBinding> bindings_;

            // Programmable rendering
            struct CommandList
            {
                std::vector<CommandBufferPtr> buffers;
                std::vector<const void *> owners; // opaque identity only, null for host submissions
                auto begin() const { return buffers.begin(); }
                auto end() const { return buffers.end(); }
                bool empty() const { return buffers.empty(); }
                void clear() { buffers.clear(); owners.clear(); }
                void add(const CommandBufferPtr &cb, const void *owner, bool once = false);
                void remove(const CommandBufferPtr &cb);
                void clearScripts(const void *owner);
            };
            const void *script_owner_ = nullptr;
            CommandList injected_[(size_t)CameraEvent::Count];
            CommandList once_;
            CommandList custom_;
            CommandBuffer immediate_[(size_t)CameraEvent::Count];
            CommandBuffer world_2d_{"World 2D"};
            CommandBuffer ui_canvas_{"UI Canvas"};
            CommandBuffer screen_media_{"Screen media"};
            std::vector<WorldSprite> world_sprites_;

            PostPresentCallback post_present_callback_ = nullptr;
            void *post_present_user_ = nullptr;
            uint32_t logical_w_ = 0;
            uint32_t logical_h_ = 0;
            bool suppress_present_overlays_ = false;

            // Debug lines
            struct DebugVertex
            {
                float position[3];
                float color[4];
            };
            std::vector<DebugVertex> debug_vertices_;

            // Reusable CPU scratch buffers across FrameExecutor invocations
            // (eliminates per-frame dynamic vector allocations).
            struct ExecutorScratch
            {
                struct Segment
                {
                    RHI::RHITexture *texture = nullptr;
                    RHI::RHISampler *sampler = nullptr;
                    bool is3d = false;
                    bool depth_test = false;
                    BlendPreset blend = BlendPreset::Alpha;
                    uint32_t matrix_offset = 0;
                    float soft_distance = 0.f;
                    uint32_t first_index = 0;
                    uint32_t index_count = 0;
                };
                struct TransparentEntry
                {
                    float depth = 0.0f;
                    uint32_t sprite_index = UINT32_MAX;
                    const RenderItem *item = nullptr;
                    const ECS::Particle *particle = nullptr;
                    GpuMesh *particle_mesh = nullptr;
                    ECS::ParticleEmitterComponent *particle_emitter = nullptr;
                    uint32_t particle_index = UINT32_MAX;
                    const ECS::TrailRendererComponent *trail = nullptr;
                    ECS::Entity particle_entity = ECS::nullEntity();
                    RHI::RHITexture *particle_tex = nullptr;
                    RHI::RHISampler *particle_sampler = nullptr;
                    TextureAlphaHull particle_hull{};
                    BlendPreset particle_blend = BlendPreset::Alpha;
                    ScreenOverdrawAnalyzer::ScreenRect screen_rect{};
                    float fade_scale = 1.0f;
                    bool culled = false;
                    uint64_t stable_id = 0;
                };
                struct GraphPinState
                {
                    RHI::RHITexture *tex = nullptr;
                    uint32_t w = 1;
                    uint32_t h = 1;
                    // Texture format alone cannot distinguish tone-mapped
                    // linear colour from display-encoded images and data masks.
                    enum class Encoding { Data, HDR, Linear, Display };
                    Encoding encoding = Encoding::Data;
                    float gain = 1.0f;
                    uint32_t fg_rid = UINT32_MAX;
                    int32_t pool_slot = -1;
                    int32_t remaining_reads = 0;
                    GraphPinState *alias = nullptr; // bypassed filter, points inside the fixed per-frame pin array
                };
                // Reused only for graphs mixing lit and unlit transmission.
                std::vector<RenderItem> alternate_opaque, alternate_transparent;
                std::vector<RenderItem> view_opaque;
                std::vector<RenderItem> view_transparent;
                std::vector<BatchVertex> vertices;
                std::vector<uint32_t> indices;
                std::vector<Segment> segments;
                std::vector<TransparentEntry> transparent_entries;
                std::vector<GraphPinState> pg_pins;
                std::vector<size_t> pg_free_rt_slots;
            } exec_scratch_;
        };

    } // namespace Render
} // namespace Genesis

#endif /* __GENESIS_RENDER_SYSTEM_HPP__ */
