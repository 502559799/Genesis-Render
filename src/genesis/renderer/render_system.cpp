/*
 * Genesis Render - render system: lifetime, layouts, targets, registration.
 *
 * Descriptor / binding plan (mirrors shaders/common/genesis_shader.h):
 *
 *   mesh pipelines : set 0 = scene (PerFrame, Lights, Environment = dynamic
 *                    UBOs in the frame ring + IBL textures),
 *                    set 1 = material (dynamic UBO + 5 textures),
 *                    set 2 = per draw (dynamic UBO)
 *   skybox         : set 0 = scene, set 1 = sky textures
 *   post / blit    : set 0 = PostParams (dynamic) + source texture
 *   batch          : set 0 = BatchParams (dynamic) + texture
 *   IBL bakes      : set 0 = IBLParams (dynamic) + source textures
 *   debug lines    : push constants only
 *   ImGui          : push constants + texture
 *
 * Every uniform that changes per frame / view / draw is a dynamic offset into
 * FrameAllocator's ring, so descriptor sets are written once and never
 * touched while a frame that uses them is in flight.
 */
#include "renderer/render_system.hpp"
#include "renderer/render_internal.hpp"
#include "foundation_layer/genesis_log.hpp"

#include "resource/resource_types.hpp"
#include <filesystem>
#include <algorithm>
#include <cstdlib>
#include <cmath>
#include <cstring>

namespace Genesis
{
    namespace Render
    {
        namespace
        {
            constexpr uint64_t kUniformRingPerFrame = 8ull * 1024 * 1024;
            constexpr uint64_t kVertexRingPerFrame = 16ull * 1024 * 1024;

            RHI::ResourceBinding ubo(uint32_t set, uint32_t binding, const char *name, bool dynamic = true)
            {
                RHI::ResourceBinding b;
                b.set = set;
                b.binding = binding;
                b.name = name;
                b.stages = (uint32_t)RHI::ShaderStageFlagBits::Vertex | (uint32_t)RHI::ShaderStageFlagBits::Fragment;
                b.type = dynamic ? RHI::ResourceType::UniformBufferDynamic : RHI::ResourceType::UniformBuffer;
                return b;
            }

            RHI::ResourceBinding tex(uint32_t set, uint32_t binding, const char *name)
            {
                RHI::ResourceBinding b;
                b.set = set;
                b.binding = binding;
                b.name = name;
                b.stages = (uint32_t)RHI::ShaderStageFlagBits::Vertex | (uint32_t)RHI::ShaderStageFlagBits::Fragment;
                b.type = RHI::ResourceType::CombinedImageSampler;
                return b;
            }

            std::vector<RHI::ResourceBinding> sceneBindings()
            {
                return {ubo(0, 0, "PerFrame"), ubo(0, 1, "Lights"), ubo(0, 2, "Environment"),
                        tex(0, 3, "u_irradiance_map"), tex(0, 4, "u_prefilter_map"), tex(0, 5, "u_brdf_lut"),
                        tex(0, 6, "u_light_grid"), tex(0, 7, "u_shadow_map")};
            }
        } // namespace

        //==================================================================
        // Lifetime
        //==================================================================
        RenderSystem::RenderSystem(RHI::RHIDevice *device) : device_(device) {}

        RenderSystem::~RenderSystem()
        {
            shutdown();
        }

        bool RenderSystem::initialize(uint32_t width, uint32_t height, const std::string &ttf_path)
        {
            if (!device_)
            {
                GEN_LOG_ERROR("[Render] no RHI device");
                return false;
            }
            camera_.depth_zero_to_one = device_->info().clip_depth_zero_to_one;
            settings_.hdr_width = width;
            settings_.hdr_height = height;

            // Headless / CI switch for the FrameGraph executor (the demo UI
            // and scripts toggle RenderSettings::framegraph at runtime).
            if (const char *fg = std::getenv("GENESIS_FRAMEGRAPH"))
                settings_.framegraph = (fg[0] != '0' && fg[0] != '\0');
            if (const char *sh = std::getenv("GENESIS_SHADOWS"))
                settings_.shadows_enabled = (sh[0] != '0' && sh[0] != '\0');
            if (const char *v = std::getenv("GENESIS_FG_SSAO"))
                settings_.fg_ssao = (v[0] != '0');
            if (const char *v = std::getenv("GENESIS_FG_BLOOM"))
                settings_.fg_bloom = (v[0] != '0');

            if (!frames_.initialize(device_, kUniformRingPerFrame, kVertexRingPerFrame)) return false;
            pipelines_.initialize(device_);
            if (!createLayouts()) return false;

            // Fullscreen quad + 1x1 white texture.
            {
                RHI::BufferDesc d;
                d.name = "fullscreen-quad";
                d.size = sizeof(detail::QuadVertex) * 6;
                d.usage = (uint32_t)RHI::BufferUsageFlagBits::Vertex | (uint32_t)RHI::BufferUsageFlagBits::TransferDst;
                d.memory_usage = RHI::MemoryUsage::GpuOnly;
                d.initial_data = detail::quadVertices();
                d.initial_data_size = d.size;
                quad_vb_ = device_->createBuffer(d);

                RHI::TextureDesc wt;
                wt.format = RHI::PixelFormat::RGBA8_UNORM;
                wt.width = wt.height = 1;
                wt.usage = (uint32_t)RHI::TextureUsageFlagBits::Sampled | (uint32_t)RHI::TextureUsageFlagBits::TransferDst;
                wt.name = "batch.white";
                white_ = device_->createTexture(wt);
                const uint32_t pixel = 0xFFFFFFFFu;
                if (white_) device_->writeTexture(white_, &pixel, 4, 1, 1, 0, 0, 1);

                RHI::TextureDesc lgt;
                lgt.format = RHI::PixelFormat::RGBA8_UNORM;
                lgt.width = kForwardPlusTexelsPerTile;
                lgt.height = 1;
                lgt.usage = (uint32_t)RHI::TextureUsageFlagBits::Sampled | (uint32_t)RHI::TextureUsageFlagBits::TransferDst;
                lgt.name = "fp.default_light_grid";
                default_light_grid_ = device_->createTexture(lgt);
                const uint8_t zeros[kForwardPlusTexelsPerTile * 4] = {};
                if (default_light_grid_)
                    device_->writeTexture(default_light_grid_, zeros, sizeof(zeros), kForwardPlusTexelsPerTile, 1, 0, 0, 1);

                RHI::TextureDesc spt;
                spt.format = RHI::PixelFormat::RGBA8_UNORM;
                spt.width = spt.height = 64;
                spt.usage = (uint32_t)RHI::TextureUsageFlagBits::Sampled | (uint32_t)RHI::TextureUsageFlagBits::TransferDst;
                spt.name = "particle.soft_default";
                soft_particle_ = device_->createTexture(spt);
                if (soft_particle_)
                {
                    std::vector<uint8_t> soft_rgba(64u * 64u * 4u, 255u);
                    for (uint32_t py = 0; py < 64; ++py)
                    {
                        for (uint32_t px = 0; px < 64; ++px)
                        {
                            const float dx = ((float)px + 0.5f) / 32.0f - 1.0f;
                            const float dy = ((float)py + 0.5f) / 32.0f - 1.0f;
                            const float r = std::sqrt(dx * dx + dy * dy);
                            const float t = Math::saturate(1.0f - r);
                            const float alpha = t * t * (3.0f - 2.0f * t);
                            soft_rgba[(py * 64u + px) * 4u + 3u] = (uint8_t)std::round(alpha * 255.0f);
                        }
                    }
                    device_->writeTexture(soft_particle_, soft_rgba.data(), soft_rgba.size(), 64, 64, 0, 0, 1);
                    soft_hull_ = TextureAlphaHull::analyzeRGBA8(soft_rgba.data(), 64, 64);
                }

                auto makeProceduralVfxTex = [&](const char *name, TextureAlphaHull &hull_out, auto alpha_fn) -> RHI::RHITexture * {
                    RHI::TextureDesc td = spt;
                    td.name = name;
                    RHI::RHITexture *tex = device_->createTexture(td);
                    if (!tex) return nullptr;
                    std::vector<uint8_t> rgba(64u * 64u * 4u, 255u);
                    for (uint32_t py = 0; py < 64; ++py)
                    {
                        for (uint32_t px = 0; px < 64; ++px)
                        {
                            const float dx = ((float)px + 0.5f) / 32.0f - 1.0f;
                            const float dy = ((float)py + 0.5f) / 32.0f - 1.0f;
                            const float a = Math::saturate(alpha_fn(dx, dy));
                            rgba[(py * 64u + px) * 4u + 3u] = (uint8_t)std::round(a * 255.0f);
                        }
                    }
                    device_->writeTexture(tex, rgba.data(), rgba.size(), 64, 64, 0, 0, 1);
                    hull_out = TextureAlphaHull::analyzeRGBA8(rgba.data(), 64, 64);
                    return tex;
                };
                spark_particle_ = makeProceduralVfxTex("particle.spark_default", spark_hull_, [](float dx, float dy) {
                    const float r = std::sqrt(dx * dx + dy * dy);
                    const float edge = Math::saturate((1.0f - r) * 5.0f);
                    const float streak = std::exp(-(dx * dx * 16.0f + dy * dy * 2.1f));
                    const float core = std::exp(-(dx * dx * 28.0f + dy * dy * 28.0f));
                    return std::max(streak, core) * edge;
                });
                ring_particle_ = makeProceduralVfxTex("particle.ring_default", ring_hull_, [](float dx, float dy) {
                    const float r = std::sqrt(dx * dx + dy * dy);
                    const float d = std::fabs(r - 0.72f) / 0.17f;
                    const float t = Math::saturate(1.0f - d);
                    const float ring = t * t * (3.0f - 2.0f * t);
                    const float inner = 0.16f * Math::saturate(1.0f - std::fabs(r - 0.56f) / 0.24f);
                    const float outer_fade = Math::saturate((0.96f - r) / 0.08f);
                    return (ring + inner) * outer_fade;
                });
                smoke_particle_ = makeProceduralVfxTex("particle.smoke_default", smoke_hull_, [](float dx, float dy) {
                    const float r = std::sqrt(dx * dx + dy * dy);
                    const float ang = std::atan2(dy, dx);
                    const float wobble = 0.09f * std::sin(ang * 3.0f + 0.7f) +
                                         0.06f * std::cos(ang * 5.0f - 1.1f) +
                                         0.04f * std::sin(ang * 7.0f + r * 4.0f);
                    const float t = Math::saturate(1.0f - (r + wobble) / 0.94f);
                    const float base = t * t * (3.0f - 2.0f * t);
                    const float billow = 0.78f + 0.22f * std::cos(dx * 5.2f + 0.4f) * std::cos(dy * 5.2f - 0.6f);
                    return base * billow;
                });
                star_particle_ = makeProceduralVfxTex("particle.star_default", star_hull_, [](float dx, float dy) {
                    const float r = std::sqrt(dx * dx + dy * dy);
                    const float edge = Math::saturate((0.96f - r) / 0.18f);
                    const float ax = std::exp(-(dx * dx * 3.2f + dy * dy * 42.0f));
                    const float ay = std::exp(-(dy * dy * 3.2f + dx * dx * 42.0f));
                    const float core = std::exp(-r * r * 14.0f);
                    return std::max(core, std::max(ax, ay) * 0.95f) * edge;
                });

                RHI::SamplerDesc sd;
                sd.min_filter = sd.mag_filter = RHI::FilterMode::Linear;
                sd.mipmap_mode = RHI::MipmapMode::Linear;
                sd.address_u = sd.address_v = sd.address_w = RHI::AddressMode::ClampToEdge;
                sd.max_lod = 16.0f;
                sd.name = "ibl-sampler";
                ibl_sampler_ = device_->createSampler(sd);
                sd.mipmap_mode = RHI::MipmapMode::Nearest;
                sd.max_lod = 0.0f;
                sd.name = "linear-clamp";
                linear_clamp_ = device_->createSampler(sd);
                sd.min_filter = sd.mag_filter = RHI::FilterMode::Nearest;
                sd.name = "nearest-clamp";
                nearest_clamp_ = device_->createSampler(sd);
                if (!quad_vb_ || !white_ || !default_light_grid_ || !ibl_sampler_ || !linear_clamp_ || !nearest_clamp_) return false;
            }

            scene_ = std::make_unique<RenderScene>(device_, mesh_layout_, &frames_);

            scene_set_ = device_->createDescriptorSet(mesh_layout_, 0);
            per_draw_set_ = device_->createDescriptorSet(mesh_layout_, 2);
            skybox_set_ = device_->createDescriptorSet(skybox_layout_, 1);
            if (!scene_set_ || !per_draw_set_ || !skybox_set_)
            {
                GEN_LOG_ERROR("[Render] failed to allocate descriptor sets");
                return false;
            }
            {
                RHI::DescriptorBufferInfo info{frames_.uniformBuffer(), 0, sizeof(PerDrawUBO)};
                RHI::WriteDescriptorSet w{0, 0, 1, RHI::ResourceType::UniformBufferDynamic, &info, nullptr};
                per_draw_set_->write(&w, 1);
            }
            writeSceneDescriptorSet();
            writeSkyboxDescriptorSet();

            if (!createTargets(width, height)) return false;

            if (!gpu_driven_.initialize(device_, &frames_, &pipelines_, mesh_layout_))
                GEN_LOG_WARN("[Render] GPU Driven indirect path unavailable on this device");
            if (!meshlet_.initialize(device_, &frames_, &pipelines_, mesh_layout_))
                GEN_LOG_WARN("[Render] Meshlet / Mesh shader path unavailable on this device");

            if (!ttf_path.empty())
            {
                if (!font_.load(device_, ttf_path))
                    GEN_LOG_WARN("[Render] SDF font '%s' unavailable - text rendering disabled", ttf_path.c_str());
            }

            initialized_ = true;
            GEN_LOG_INFO("[Render] initialised (%ux%u, backend=%s, shaders=%zu, depth fmt %u, %u frame(s) in flight, text=%d)",
                         width, height, RHI::backendTypeName(device_->backend()), Shaders::shaderCount(),
                         (unsigned)device_->info().depth_format, frames_.slotCount(), (int)font_.ready());
            return true;
        }

        void RenderSystem::shutdown()
        {
            if (!device_) return;
            device_->waitIdle();

            clearSceneBackground();
            setEditorViewCommands({});
            clearCommandBuffers();
            for (auto &cb : immediate_) cb.clear();
            world_2d_.clear();
            ui_canvas_.clear();
            screen_media_.clear();
            world_sprites_.clear();
            clearDebugLines();

            // Render textures still referenced by scripts / materials lose
            // their GPU objects now; the handles stay valid but empty.
            for (auto &weak : render_textures_)
                if (RenderTexturePtr rt = weak.lock()) rt->releaseGpu();
            render_textures_.clear();
            hdr_target_.reset();
            capture_target_.reset();
            game_view_target_.reset();
            graph_scene_targets_.clear();
            scratch_targets_.clear();
            pass_previews_.clear();
            pass_routes_.clear();
            inspect_routes_ = false;

            releaseIBL();
            for (auto &fb : face_framebuffers_)
                if (fb.second) device_->destroyFramebuffer(fb.second);
            face_framebuffers_.clear();

            font_.release();
            terrain_.shutdown(frames_);
            skinning_.shutdown(device_, frames_);
            gpu_particles_.shutdown(device_, frames_);
            gaussian_gpu_.shutdown();
            gaussian_sources_.clear();
            gaussian_gpu_checked_ = false;
            gaussian_submissions_.clear();
            meshlet_.shutdown();
            gpu_driven_.shutdown();
            if (scene_) scene_->releaseAll();
            scene_.reset();

            for (auto &kv : texture_sets_)
                if (kv.second.set) device_->destroyDescriptorSet(kv.second.set);
            texture_sets_.clear();
            for (auto &kv : fg_sets_)
                if (kv.second.set) device_->destroyDescriptorSet(kv.second.set);
            fg_sets_.clear();
            for (RHI::RHIDescriptorSet **s : {&scene_set_, &editor_scene_set_, &per_draw_set_, &particle_chunk_, &skybox_set_,
                                              &ibl_set_equirect_, &ibl_set_cube_})
            {
                if (*s) device_->destroyDescriptorSet(*s);
                *s = nullptr;
            }
            fg_.reset();

            frames_.flushReleases();
            pipelines_.shutdown();
            warmup_ = {};
            frame_start_ = {};
            if (quad_vb_) { device_->destroyBuffer(quad_vb_); quad_vb_ = nullptr; }
            if (white_) { device_->destroyTexture(white_); white_ = nullptr; }
            if (default_light_grid_) { device_->destroyTexture(default_light_grid_); default_light_grid_ = nullptr; }
            if (light_grid_tex_) { device_->destroyTexture(light_grid_tex_); light_grid_tex_ = nullptr; }
            if (editor_light_grid_tex_) { device_->destroyTexture(editor_light_grid_tex_); editor_light_grid_tex_ = nullptr; }
            light_grid_w_ = light_grid_h_ = 0;
            editor_light_grid_w_ = editor_light_grid_h_ = 0;
            light_grid_last_bytes_.clear();
            editor_light_grid_last_bytes_.clear();
            if (soft_particle_) { device_->destroyTexture(soft_particle_); soft_particle_ = nullptr; }
            if (spark_particle_) { device_->destroyTexture(spark_particle_); spark_particle_ = nullptr; }
            if (ring_particle_) { device_->destroyTexture(ring_particle_); ring_particle_ = nullptr; }
            if (smoke_particle_) { device_->destroyTexture(smoke_particle_); smoke_particle_ = nullptr; }
            if (star_particle_) { device_->destroyTexture(star_particle_); star_particle_ = nullptr; }
            if (ibl_sampler_) { device_->destroySampler(ibl_sampler_); ibl_sampler_ = nullptr; }
            if (linear_clamp_) { device_->destroySampler(linear_clamp_); linear_clamp_ = nullptr; }
            if (nearest_clamp_) { device_->destroySampler(nearest_clamp_); nearest_clamp_ = nullptr; }

            shadow_rt_.reset();
            editor_shadow_rt_.reset();
            atmosphere_target_.reset();
            transparent_half_rt_.reset();
            auto_half_res_latched_ = false;
            volume_.reset();
            taa_history_[0].reset();
            taa_history_[1].reset();
            taa_w_ = taa_h_ = 0;
            resetTaaHistory();
            destroyEffectChain();
            for (auto &variants : particle_layouts_)
                for (auto &layout : variants)
                {
                    if (layout) device_->destroyResourceLayout(layout);
                    layout = nullptr;
                }
            for (RHI::RHIResourceLayout **l : {&mesh_layout_, &physical_layout_, &surface_fx_layout_, &surface_layer_layout_,
                                               &shadow_layer_layout_, &transmission_layout_, &skybox_layout_, &post_layout_, &ibl_layout_, &line_layout_,
                                               &shadow_layout_, &batch_layout_, &ui_layout_, &fg_single_layout_,
                                               &fg_nearest_layout_, &fg_composite_layout_, &fg_color_depth_layout_, &atmosphere_layout_})
            {
                if (*l) device_->destroyResourceLayout(*l);
                *l = nullptr;
            }
            frames_.shutdown();
            initialized_ = false;
            device_ = nullptr;
        }

        //==================================================================
        // Layouts
        //==================================================================
        bool RenderSystem::createLayouts()
        {
            RHI::ResourceLayoutDesc mesh;
            mesh.name = "mesh";
            mesh.bindings = sceneBindings();
            for (const auto &b : {ubo(1, 0, "Material"), tex(1, 1, "u_base_color"), tex(1, 2, "u_metallic_roughness"),
                                  tex(1, 3, "u_normal"), tex(1, 4, "u_occlusion"), tex(1, 5, "u_emissive"), ubo(2, 0, "PerDraw")})
                mesh.bindings.push_back(b);
            mesh_layout_ = device_->createResourceLayout(mesh);
            mesh.name = "mesh.transmission";
            mesh.bindings.push_back(tex(1, 6, "u_background"));
            transmission_layout_ = device_->createResourceLayout(mesh);
            mesh.name = "mesh.physical";
            for (const auto &b : {tex(1, 7, "u_surface_map"), tex(1, 8, "u_sheen_map"),
                                  tex(1, 9, "u_coat_normal"), tex(1, 10, "u_anisotropy_map")})
                mesh.bindings.push_back(b);
            physical_layout_ = device_->createResourceLayout(mesh);

            RHI::ResourceLayoutDesc sky;
            sky.name = "skybox";
            sky.bindings = sceneBindings();
            sky.bindings.push_back(tex(1, 0, "u_sky_equirect"));
            sky.bindings.push_back(tex(1, 1, "u_sky_cube"));
            skybox_layout_ = device_->createResourceLayout(sky);

            RHI::ResourceLayoutDesc post;
            post.name = "post";
            post.bindings = {ubo(0, 0, "PostParams"), tex(0, 1, "u_scene_color")};
            post_layout_ = device_->createResourceLayout(post);

            RHI::ResourceLayoutDesc ibl;
            ibl.name = "ibl";
            ibl.bindings = {ubo(0, 0, "IBLParams"), tex(0, 1, "u_src_equirect"), tex(0, 2, "u_src_cube")};
            ibl_layout_ = device_->createResourceLayout(ibl);

            RHI::ResourceLayoutDesc line;
            line.name = "debug-line";
            line.push_constant_size = 80; // mat4 + vec4
            line_layout_ = device_->createResourceLayout(line);

            RHI::ResourceLayoutDesc shadow;
            shadow.name = "shadow-depth";
            shadow.push_constant_size = 128; // light VP + model
            shadow.push_constant_stages = (uint32_t)RHI::ShaderStageFlagBits::Vertex;
            shadow_layout_ = device_->createResourceLayout(shadow);

            RHI::ResourceLayoutDesc batch;
            batch.name = "batch";
            batch.bindings = {ubo(0, 0, "BatchParams"), tex(0, 1, "u_batch_texture")};
            batch_layout_ = device_->createResourceLayout(batch);

            RHI::ResourceLayoutDesc ui;
            ui.name = "imgui";
            ui.bindings = {tex(0, 0, "u_ui_texture")};
            ui.push_constant_size = 16;
            ui_layout_ = device_->createResourceLayout(ui);

            // FrameGraph screen-space effects: one shared dynamic parameter
            // block (FgParams, 224B) at binding 0 and 1..3 source textures.
            RHI::ResourceLayoutDesc fg1;
            fg1.name = "fg.single";
            fg1.bindings = {ubo(0, 0, "FgParams"), tex(0, 1, "u_fg_texture")};
            fg_single_layout_ = device_->createResourceLayout(fg1);

            RHI::ResourceLayoutDesc fgd;
            fgd.name = "fg.nearest";
            fgd.bindings = {ubo(0, 0, "FgParams"), tex(0, 1, "u_fg_texture")};
            fgd.bindings.back().unfilterable_float = true;
            fg_nearest_layout_ = device_->createResourceLayout(fgd);

            RHI::ResourceLayoutDesc fgc;
            fgc.name = "fg.composite";
            // Names must match the shader uniforms for the OpenGL backend
            // (it binds samplers by name to the deterministic texture unit).
            fgc.bindings = {ubo(0, 0, "FgParams"), tex(0, 1, "u_hdr_color"), tex(0, 2, "u_ao_texture"),
                            tex(0, 3, "u_bloom_texture")};
            fg_composite_layout_ = device_->createResourceLayout(fgc);

            RHI::ResourceLayoutDesc fgt;
            fgt.name = "fg.color_depth";
            fgt.bindings = {ubo(0, 0, "FgParams"), tex(0, 1, "u_hdr_color"), tex(0, 2, "u_taa_history"),
                            tex(0, 3, "u_scene_depth")};
            fgt.bindings.back().unfilterable_float = true;
            fg_color_depth_layout_ = device_->createResourceLayout(fgt);

            RHI::ResourceLayoutDesc atmosphere;
            atmosphere.name = "atmosphere";
            atmosphere.bindings = {ubo(0, 0, "Atmosphere"), tex(0, 1, "u_hdr_color"), tex(0, 2, "u_scene_depth")};
            atmosphere.bindings.back().unfilterable_float = true;
            atmosphere_layout_ = device_->createResourceLayout(atmosphere);

            if (!mesh_layout_ || !skybox_layout_ || !post_layout_ || !ibl_layout_ || !line_layout_ ||
                !shadow_layout_ || !batch_layout_ || !ui_layout_ || !fg_single_layout_ ||
                !fg_nearest_layout_ || !fg_composite_layout_ || !fg_color_depth_layout_)
            {
                GEN_LOG_ERROR("[Render] failed to create the resource layouts");
                return false;
            }
            return true;
        }

        void RenderSystem::writeSceneDescriptorSet()
        {
            // IBL changes affect both views, but their shadow bindings are independent.
            writeSceneDescriptorSet(scene_set_, shadowMapTexture(), light_grid_tex_);
            writeSceneDescriptorSet(editor_scene_set_, editor_shadow_rt_ ? editor_shadow_rt_->color() : nullptr,
                                    editor_light_grid_tex_);
        }

        void RenderSystem::writeSceneDescriptorSet(RHI::RHIDescriptorSet *set, RHI::RHITexture *shadow_tex,
                                                   RHI::RHITexture *light_grid_tex)
        {
            if (!set) return;
            TextureCache &tc = scene_->textures();
            RHI::RHIBuffer *ring = frames_.uniformBuffer();
            RHI::DescriptorBufferInfo buffers[3] = {
                {ring, 0, sizeof(PerFrameUBO)},
                {ring, 0, sizeof(LightsUBO)},
                {ring, 0, sizeof(EnvironmentUBO)},
            };
            const GpuTexture &cube = tc.blackCube();
            const GpuTexture &black = tc.black();
            // Binding 6: Forward+ tiled light index grid (8 RGBA8 texels per tile).
            // Binding 7: the dynamic CSM shadow colour-depth atlas.  Before a shadow
            // pass exists the engine's 1x1 white texture acts as "depth=1",
            // which yields no shadowing (the shader also gates on params.x).
            RHI::DescriptorImageInfo images[5] = {
                {ibl_ready_ ? irradiance_cubemap_ : cube.texture, ibl_ready_ ? ibl_sampler_ : cube.sampler,
                 RHI::TextureLayout::ShaderReadOnlyOptimal, 0, 0, 1},
                {ibl_ready_ ? prefiltered_cubemap_ : cube.texture, ibl_ready_ ? ibl_sampler_ : cube.sampler,
                 RHI::TextureLayout::ShaderReadOnlyOptimal, 0, 0, 1},
                {ibl_ready_ ? brdf_lut_ : black.texture, ibl_ready_ ? linear_clamp_ : black.sampler,
                 RHI::TextureLayout::ShaderReadOnlyOptimal, 0, 0, 1},
                {light_grid_tex ? light_grid_tex : default_light_grid_, nearest_clamp_,
                 RHI::TextureLayout::ShaderReadOnlyOptimal, 0, 0, 1},
                {shadow_tex ? shadow_tex : white_, linear_clamp_,
                 RHI::TextureLayout::ShaderReadOnlyOptimal, 0, 0, 1},
            };
            RHI::WriteDescriptorSet writes[8];
            for (uint32_t i = 0; i < 3; ++i)
                writes[i] = RHI::WriteDescriptorSet{i, 0, 1, RHI::ResourceType::UniformBufferDynamic, &buffers[i], nullptr};
            for (uint32_t i = 0; i < 5; ++i)
                writes[3 + i] = RHI::WriteDescriptorSet{3u + i, 0, 1,
                                                        RHI::ResourceType::CombinedImageSampler, nullptr, &images[i]};
            set->write(writes, 8);
        }

        void RenderSystem::writeSkyboxDescriptorSet()
        {
            if (!skybox_set_) return;
            TextureCache &tc = scene_->textures();
            RHI::DescriptorImageInfo equirect{env_equirect_ ? env_equirect_ : tc.black().texture,
                                              env_equirect_ ? ibl_sampler_ : tc.black().sampler,
                                              RHI::TextureLayout::ShaderReadOnlyOptimal, 0, 0, 1};
            RHI::DescriptorImageInfo cube{env_cubemap_ ? env_cubemap_ : tc.blackCube().texture,
                                          env_cubemap_ ? ibl_sampler_ : tc.blackCube().sampler,
                                          RHI::TextureLayout::ShaderReadOnlyOptimal, 0, 0, 6};
            RHI::WriteDescriptorSet writes[2];
            writes[0] = RHI::WriteDescriptorSet{0, 0, 1, RHI::ResourceType::CombinedImageSampler, nullptr, &equirect};
            writes[1] = RHI::WriteDescriptorSet{1, 0, 1, RHI::ResourceType::CombinedImageSampler, nullptr, &cube};
            skybox_set_->write(writes, 2);
        }

        //==================================================================
        // Texture descriptor sets (batch / post / UI)
        //==================================================================
        RHI::RHIDescriptorSet *RenderSystem::textureSet(RHI::RHIResourceLayout *layout, RHI::RHITexture *texture,
                                                        RHI::RHISampler *sampler, bool dynamic_ubo_at_binding0)
        {
            if (!layout || !texture) return nullptr;
            if (!sampler) sampler = linear_clamp_;
            uint64_t key = 1469598103934665603ull;
            for (uint64_t v : {(uint64_t)(uintptr_t)layout, (uint64_t)(uintptr_t)texture, (uint64_t)(uintptr_t)sampler})
            {
                key ^= v;
                key *= 1099511628211ull;
            }
            auto it = texture_sets_.find(key);
            if (it != texture_sets_.end()) return it->second.set;

            RHI::RHIDescriptorSet *set = device_->createDescriptorSet(layout, 0);
            if (!set) return nullptr;
            const uint64_t ubo_size = layout == batch_layout_ ? sizeof(BatchParamsUBO) : sizeof(PostParamsUBO);
            RHI::DescriptorBufferInfo ubo_info{frames_.uniformBuffer(), 0, ubo_size};
            RHI::DescriptorImageInfo img{texture, sampler, RHI::TextureLayout::ShaderReadOnlyOptimal, 0, 0, 1};
            RHI::WriteDescriptorSet writes[2];
            uint32_t count = 0;
            if (dynamic_ubo_at_binding0)
                writes[count++] = RHI::WriteDescriptorSet{0, 0, 1, RHI::ResourceType::UniformBufferDynamic, &ubo_info, nullptr};
            writes[count++] = RHI::WriteDescriptorSet{dynamic_ubo_at_binding0 ? 1u : 0u, 0, 1,
                                                      RHI::ResourceType::CombinedImageSampler, nullptr, &img};
            set->write(writes, count);
            texture_sets_[key] = TextureSetEntry{set, texture};
            return set;
        }

        // Keep scene and material descriptor sets compatible with the physical
        // mesh path. Only the per-draw set adds the layer and detached depth.
        RHI::RHIResourceLayout *RenderSystem::surfaceLayerLayout(bool shadow)
        {
            auto &layout = shadow ? shadow_layer_layout_ : surface_layer_layout_;
            auto *base = shadow ? shadow_layout_ : physical_layout_;
            if (layout || !base) return layout;
            auto desc = base->desc();
            desc.name = shadow ? "shadow.layer" : "mesh.layer";
            desc.bindings.push_back(ubo(shadow ? 0 : 2, shadow ? 0 : 1, "SurfaceFx"));
            if (!shadow)
            {
                auto depth = tex(2, 2, "u_scene_depth");
                depth.unfilterable_float = true;
                desc.bindings.push_back(depth);
            }
            layout = device_->createResourceLayout(desc);
            return layout;
        }

        RHI::RHIDescriptorSet *RenderSystem::surfaceLayerSet(bool shadow, RHI::RHITexture *depth)
        {
            auto *layout = surfaceLayerLayout(shadow);
            if (!layout) return nullptr;
            if (!depth) depth = white_;
            uint64_t key = 1469598103934665603ull;
            for (uintptr_t p : {(uintptr_t)layout, (uintptr_t)depth})
                key = (key ^ p) * 1099511628211ull;
            auto it = fg_sets_.find(key);
            if (it != fg_sets_.end()) return it->second.set;
            auto *set = device_->createDescriptorSet(layout, shadow ? 0 : 2);
            if (!set) return nullptr;
            RHI::DescriptorBufferInfo draw{frames_.uniformBuffer(), 0, sizeof(PerDrawUBO)};
            RHI::DescriptorBufferInfo fx{frames_.uniformBuffer(), 0, sizeof(SurfaceFxUBO)};
            RHI::DescriptorImageInfo z{depth, nearest_clamp_, RHI::TextureLayout::ShaderReadOnlyOptimal, 0, 0, 1};
            RHI::WriteDescriptorSet writes[] = {
                {0, 0, 1, RHI::ResourceType::UniformBufferDynamic, shadow ? &fx : &draw, nullptr},
                {1, 0, 1, RHI::ResourceType::UniformBufferDynamic, &fx, nullptr},
                {2, 0, 1, RHI::ResourceType::CombinedImageSampler, nullptr, &z}
            };
            set->write(writes, shadow ? 1 : 3);
            fg_sets_[key] = FgSetEntry{set, {depth, nullptr, nullptr}};
            return set;
        }

        // Standalone effects share mesh material and per-draw sets. Set 0
        // carries the view-dependent scene color and detached depth.
        RHI::RHIResourceLayout *RenderSystem::surfaceFxLayout()
        {
            if (surface_fx_layout_) return surface_fx_layout_;
            RHI::ResourceLayoutDesc desc;
            desc.name = "mesh.surface_fx";
            auto z = tex(0, 5, "u_scene_depth");
            z.unfilterable_float = true;
            desc.bindings = {ubo(0, 0, "PerFrame"), ubo(0, 3, "SurfaceFx"), tex(0, 4, "u_background"), z};
            for (const auto &b : mesh_layout_->desc().bindings)
                if (b.set != 0) desc.bindings.push_back(b);
            surface_fx_layout_ = device_->createResourceLayout(desc);
            return surface_fx_layout_;
        }

        RHI::RHIDescriptorSet *RenderSystem::surfaceFxSet(RHI::RHITexture *background, RHI::RHITexture *depth)
        {
            auto *layout = surfaceFxLayout();
            if (!layout) return nullptr;
            if (!background) background = white_;
            if (!depth) depth = white_;
            uint64_t key = 1469598103934665603ull;
            for (uintptr_t p : {(uintptr_t)layout, (uintptr_t)background, (uintptr_t)depth})
                key = (key ^ p) * 1099511628211ull;
            auto it = fg_sets_.find(key);
            if (it != fg_sets_.end()) return it->second.set;
            auto *set = device_->createDescriptorSet(layout, 0);
            if (!set) return nullptr;
            RHI::DescriptorBufferInfo frame{frames_.uniformBuffer(), 0, sizeof(PerFrameUBO)};
            RHI::DescriptorBufferInfo fx{frames_.uniformBuffer(), 0, sizeof(SurfaceFxUBO)};
            RHI::DescriptorImageInfo image{background, linear_clamp_, RHI::TextureLayout::ShaderReadOnlyOptimal, 0, 0, 1};
            RHI::DescriptorImageInfo z{depth, nearest_clamp_, RHI::TextureLayout::ShaderReadOnlyOptimal, 0, 0, 1};
            RHI::WriteDescriptorSet writes[] = {
                {0, 0, 1, RHI::ResourceType::UniformBufferDynamic, &frame, nullptr},
                {3, 0, 1, RHI::ResourceType::UniformBufferDynamic, &fx, nullptr},
                {4, 0, 1, RHI::ResourceType::CombinedImageSampler, nullptr, &image},
                {5, 0, 1, RHI::ResourceType::CombinedImageSampler, nullptr, &z}
            };
            set->write(writes, 4);
            fg_sets_[key] = FgSetEntry{set, {background, depth, nullptr}};
            return set;
        }

        // Set 0 is shared by all particle primitives. Only meshes need a
        // second set, with a dynamic CPU chunk or the live compute stream.
        void RenderSystem::submitGaussianCloud(const Gaussian::GaussianSplatCloud *cloud,
                                               const Gaussian::SplatSettings &settings)
        {
            if (cloud && cloud->loaded()) gaussian_submissions_.push_back({cloud, settings});
        }

        void RenderSystem::setGaussianAssetRoot(const std::string &root)
        {
            gaussian_root_ = ResourceIO::canonicalPathIdentity(root);
        }

        std::string RenderSystem::gaussianPath(const std::string &path) const
        {
            if (path.empty()) return {};
            auto file = std::filesystem::u8path(path.rfind("res://", 0) == 0 ? path.substr(6) : path);
            if (file.is_relative()) file = std::filesystem::u8path(gaussian_root_) / file;
            return file.lexically_normal().generic_string();
        }

        const Gaussian::GaussianSplatCloud *RenderSystem::getOrLoadGaussianCloud(const std::string &path,
                                                                                 std::string *error)
        {
            const std::string key = gaussianPath(path);
            if (key.empty())
            {
                if (error) *error = "Choose a PLY, SPLAT or SPZ point cloud";
                return nullptr;
            }
            auto &src = gaussian_sources_[key];
            src.last_used = stats_.frame_index;
            // Watch loose or external files too, including failed first imports.
            if (src.dirty || src.last_used >= src.next_check)
            {
                std::error_code ec;
                const auto stamp = std::filesystem::last_write_time(key, ec).time_since_epoch().count();
                src.next_check = src.last_used + 30;
                if (src.dirty || stamp != src.modified)
                {
                    src.dirty = false;
                    src.modified = stamp;
                    Gaussian::GaussianSplatCloud candidate;
                    src.error.clear();
                    if (candidate.load(key, &src.error))
                    {
                        gaussian_gpu_.invalidateCloud(&src.cloud);
                        src.cloud = std::move(candidate);
                    }
                    else
                    {
                        if (src.error.empty()) src.error = "Invalid point cloud";
                        GEN_LOG_WARN("[3DGS] %s: %s", key.c_str(), src.error.c_str());
                    }
                }
            }
            if (error) *error = src.error;
            return src.cloud.loaded() ? &src.cloud : nullptr;
        }

        void RenderSystem::invalidateGaussianCloud(const std::string &path)
        {
            const auto key = gaussianPath(path);
            for (auto &entry : gaussian_sources_)
                if (ResourceIO::samePhysicalFile(entry.first, key)) entry.second.dirty = true;
        }

        bool RenderSystem::reloadGaussianCloud(const std::string &path, std::string *error)
        {
            invalidateGaussianCloud(path);
            std::string message;
            const auto *cloud = getOrLoadGaussianCloud(path, &message);
            if (error) *error = message;
            return cloud && message.empty();
        }

        bool RenderSystem::supportsGaussianGpuCompute()
        {
            if (!initialized_) return false;
            if (!gaussian_gpu_checked_)
            {
                gaussian_gpu_checked_ = true;
                gaussian_gpu_.initialize(device_, &frames_);
            }
            return gaussian_gpu_.available();
        }

        RHI::RHIResourceLayout *RenderSystem::particleLayout(ParticleVariant variant)
        {
            const auto [soft, mesh, gpu] = variant;
            if (!soft && !mesh) return batch_layout_;
            auto &layout = particle_layouts_[soft][mesh ? (gpu ? 2 : 1) : 0];
            if (layout) return layout;
            auto desc = batch_layout_->desc();
            desc.name = "particles.draw";
            if (soft)
            {
                auto depth = tex(0, 2, "u_scene_depth");
                depth.unfilterable_float = true;
                desc.bindings.push_back(depth);
                desc.bindings.push_back(ubo(0, 3, "ParticleDepth"));
            }
            if (mesh)
            {
                auto instances = ubo(1, 0, gpu ? "ParticleInstances" : "ParticleChunk");
                instances.stages = uint32_t(RHI::ShaderStageFlagBits::Vertex);
                if (gpu)
                {
                    instances.type = RHI::ResourceType::StorageBuffer;
                    instances.read_only = true;
                }
                desc.bindings.push_back(instances);
            }
            layout = device_->createResourceLayout(desc);
            if (layout && mesh && !gpu && !particle_chunk_)
            {
                particle_chunk_ = device_->createDescriptorSet(layout, 1);
                if (!particle_chunk_)
                {
                    device_->destroyResourceLayout(layout);
                    layout = nullptr;
                    return nullptr;
                }
                RHI::DescriptorBufferInfo info{frames_.uniformBuffer(), 0, kParticleChunkSize * sizeof(ParticleInstance)};
                RHI::WriteDescriptorSet write{0, 0, 1, RHI::ResourceType::UniformBufferDynamic, &info, nullptr};
                particle_chunk_->write(&write, 1);
            }
            return layout;
        }

        RHI::RHIDescriptorSet *RenderSystem::particleDepthSet(RHI::RHITexture *color, RHI::RHISampler *sampler,
                                                             RHI::RHITexture *depth)
        {
            if (!depth) return textureSet(batch_layout_, color, sampler, true);
            auto *layout = particleLayout({true, false, false});
            if (!layout || !color) return nullptr;
            if (!sampler) sampler = linear_clamp_;
            uint64_t key = 1469598103934665603ull;
            for (uintptr_t p : {(uintptr_t)layout, (uintptr_t)color, (uintptr_t)sampler, (uintptr_t)depth})
                key = (key ^ p) * 1099511628211ull;
            auto it = fg_sets_.find(key);
            if (it != fg_sets_.end()) return it->second.set;
            auto *set = device_->createDescriptorSet(layout, 0);
            if (!set) return nullptr;
            RHI::DescriptorBufferInfo matrix{frames_.uniformBuffer(), 0, sizeof(BatchParamsUBO)};
            RHI::DescriptorBufferInfo fade{frames_.uniformBuffer(), 0, sizeof(ParticleDepthUBO)};
            RHI::DescriptorImageInfo image{color, sampler, RHI::TextureLayout::ShaderReadOnlyOptimal, 0, 0, 1};
            RHI::DescriptorImageInfo z{depth, nearest_clamp_, RHI::TextureLayout::ShaderReadOnlyOptimal, 0, 0, 1};
            RHI::WriteDescriptorSet writes[] = {
                {0, 0, 1, RHI::ResourceType::UniformBufferDynamic, &matrix, nullptr},
                {1, 0, 1, RHI::ResourceType::CombinedImageSampler, nullptr, &image},
                {2, 0, 1, RHI::ResourceType::CombinedImageSampler, nullptr, &z},
                {3, 0, 1, RHI::ResourceType::UniformBufferDynamic, &fade, nullptr}
            };
            set->write(writes, 4);
            fg_sets_[key] = FgSetEntry{set, {color, depth, nullptr}};
            return set;
        }

        void RenderSystem::forgetTexture(RHI::RHITexture *texture)
        {
            if (!texture) return;
            for (auto it = texture_sets_.begin(); it != texture_sets_.end();)
            {
                if (it->second.texture == texture)
                {
                    frames_.release(it->second.set);
                    it = texture_sets_.erase(it);
                }
                else ++it;
            }
            for (auto it = fg_sets_.begin(); it != fg_sets_.end();)
            {
                if (it->second.textures[0] == texture ||
                    it->second.textures[1] == texture ||
                    it->second.textures[2] == texture)
                {
                    frames_.release(it->second.set);
                    it = fg_sets_.erase(it);
                }
                else ++it;
            }
            if (fg_) fg_->invalidateTexture(texture);
        }

        size_t RenderSystem::reloadImportedTexture(const std::string &path)
        {
            if (!scene_ || path.empty()) return 0;
            size_t slots = scene_->reloadImportedTexture(path, [this](RHI::RHITexture *tex) { forgetTexture(tex); });
            if (!env_source_path_.empty() && ResourceIO::samePhysicalFile(env_source_path_, path))
            {
                bakeIBL(env_source_path_, IblBakeSettings{});
            }
            return slots;
        }

        bool RenderSystem::reloadFont(const std::string &ttf_path, uint32_t atlas_size, float glyph_pixels)
        {
            if (!device_ || ttf_path.empty() || !ResourceIO::fileExists(ttf_path)) return false;
            device_->waitIdle();
            for (uint32_t page = 0; page < font_.pageCount(); ++page) forgetTexture(font_.atlas(page));
            return font_.load(device_, ttf_path, std::clamp(atlas_size, 256u, 4096u),
                              std::clamp(glyph_pixels, 12.0f, 160.0f));
        }

        namespace
        {
            uint64_t rtBytes(const RenderTexturePtr &rt)
            {
                if (!rt || !rt->valid()) return 0;
                uint64_t b = 0;
                if (rt->color())
                    b += (uint64_t)rt->width() * rt->height() * RHI::pixelFormatBytesPerPixel(rt->colorFormat());
                if (rt->depth())
                    b += (uint64_t)rt->width() * rt->height() * RHI::pixelFormatBytesPerPixel(rt->depth()->format());
                return b;
            }
        } // namespace

        void RenderSystem::collectGpuMemoryStats(Assets::MemoryCategoryStats &out_textures,
                                                 Assets::MemoryCategoryStats &out_meshes,
                                                 Assets::MemoryCategoryStats &out_render_targets,
                                                 Assets::MemoryCategoryStats &out_transient_rings,
                                                 std::vector<Assets::ResidentResourceInfo> *out_items) const
        {
            if (scene_)
            {
                const auto pinned = scene_->pinnedTextures(exec_serial_);
                scene_->textures().collectMemoryStats(out_textures, &pinned, out_items);
                scene_->collectMeshMemoryStats(out_meshes, out_items);
            }
            else
            {
                out_textures.name = "GPU Textures";
                out_meshes.name = "GPU Meshes";
            }

            auto addTex = [&](RHI::RHITexture *t, const char *label, uint32_t layers, bool mips) {
                if (!t) return;
                uint64_t b = (uint64_t)t->width() * t->height() * RHI::pixelFormatBytesPerPixel(t->format()) * layers;
                if (mips) b += b / 3ull;
                out_textures.used_bytes += b;
                out_textures.item_count += 1;
                if (out_items)
                    out_items->push_back({label, "GPU Texture", b, exec_serial_, true});
            };
            if (ibl_ready_)
            {
                addTex(env_cubemap_, "ibl.env_cubemap", 6, true);
                addTex(irradiance_cubemap_, "ibl.irradiance", 6, false);
                addTex(prefiltered_cubemap_, "ibl.prefiltered", 6, true);
                addTex(brdf_lut_, "ibl.brdf_lut", 1, false);
            }
            if (font_.ready())
            {
                for (uint32_t p = 0; p < font_.pageCount(); ++p)
                    addTex(font_.atlas(p), "font.sdf_atlas", 1, false);
            }
            if (light_grid_tex_) addTex(light_grid_tex_, "fp.light_grid", 1, false);
            if (editor_light_grid_tex_) addTex(editor_light_grid_tex_, "editor.fp_light_grid", 1, false);
            if (out_textures.used_bytes > out_textures.peak_bytes) out_textures.peak_bytes = out_textures.used_bytes;

            out_render_targets.name = "GPU Render Targets";
            out_render_targets.used_bytes = 0;
            out_render_targets.item_count = 0;
            auto addRt = [&](const RenderTexturePtr &rt, const char *label) {
                const uint64_t b = rtBytes(rt);
                if (!b) return;
                out_render_targets.used_bytes += b;
                out_render_targets.item_count += 1;
                if (out_items)
                    out_items->push_back({label, "Render Target", b, exec_serial_, true});
            };
            addRt(hdr_target_, "rt.camera_hdr");
            addRt(capture_target_, "rt.capture");
            addRt(game_view_target_, "rt.game_view");
            addRt(shadow_rt_, "rt.csm_shadow");
            addRt(editor_shadow_rt_, "rt.editor_shadow");
            addRt(atmosphere_target_, "rt.atmosphere");
            addRt(taa_history_[0], "rt.taa_history_0");
            addRt(taa_history_[1], "rt.taa_history_1");
            addRt(fg_temp_a_, "rt.fg_temp_a");
            addRt(fg_ao_final_, "rt.fg_ao_final");
            addRt(fg_bloom_final_, "rt.fg_bloom_final");
            for (const auto &rt : graph_rt_pool_) addRt(rt, "rt.graph_pool");
            for (const auto &rt : graph_scene_targets_) addRt(rt, "rt.graph_scene");
            for (const auto &rt : scratch_targets_) addRt(rt.texture, "rt.blit_scratch");
            for (const auto &pv : pass_previews_) addRt(pv.thumbnail, "rt.pass_preview");
            out_render_targets.peak_bytes = out_render_targets.used_bytes;

            out_transient_rings.name = "GPU Transient Rings";
            const uint64_t gpu_driven_bytes = gpu_driven_.gpuMemoryBytes() + meshlet_.gpuMemoryBytes() +
                                              gaussian_gpu_.gpuMemoryBytes();
            const uint64_t ring_bytes = (kUniformRingPerFrame + kVertexRingPerFrame) * std::max(1u, frames_.slotCount()) +
                                        gpu_driven_bytes;
            out_transient_rings.used_bytes = ring_bytes;
            out_transient_rings.peak_bytes = ring_bytes;
            out_transient_rings.item_count = std::max(1u, frames_.slotCount()) * 2u + (gpu_driven_bytes > 0 ? 1u : 0u);
        }

        Assets::EvictionResult RenderSystem::enforceGpuTextureBudget(uint64_t max_bytes, uint64_t min_age_frames)
        {
            if (!scene_) return {};
            return scene_->evictUnusedTextures(max_bytes, exec_serial_, min_age_frames,
                                               [this](RHI::RHITexture *tex) { forgetTexture(tex); });
        }

        //==================================================================
        // FrameGraph effect resources (shadow map + half-res chain)
        //==================================================================
        RHI::RHITexture *RenderSystem::shadowMapTexture() const
        {
            return shadow_rt_ ? shadow_rt_->color() : nullptr;
        }

        RHI::RHITexture *RenderSystem::pipelineNodeTexture(uint32_t node_id) const
        {
            auto it = graph_node_textures_.find(node_id);
            return it != graph_node_textures_.end() ? it->second : nullptr;
        }

        RenderTexturePtr RenderSystem::acquireGraphTarget(size_t slot_index, uint32_t w, uint32_t h, RHI::RHICommandBuffer *cmd)
        {
            w = std::max(1u, w);
            h = std::max(1u, h);
            if (graph_rt_pool_.size() <= slot_index)
                graph_rt_pool_.resize(slot_index + 1);
            RenderTexturePtr &rt = graph_rt_pool_[slot_index];
            if (!rt)
            {
                rt = createRenderTexture("pg.slot" + std::to_string(slot_index), w, h, true, false);
            }
            else if (rt->width() != w || rt->height() != h)
            {
                if (!rt->resizeDeferred(w, h, cmd)) return {};
            }
            return rt;
        }

        void RenderSystem::ensureShadowMap()
        {
            const uint32_t size = stats_.quality.atlasSize(settings_.shadow_map_size);
            if (shadow_rt_ && shadow_rt_size_ == size && shadow_rt_->valid()) return;
            // Like the editor view, swap the atlas and its immutable binding
            // together. In-flight frames keep their old set and texture until
            // their slot retires. A failed upgrade leaves the last atlas usable.
            auto atlas = createRenderTexture("fg.shadow_map", size, size, true, true);
            if (!atlas) return;
            auto *set = device_->createDescriptorSet(mesh_layout_, 0);
            if (!set) return;
            writeSceneDescriptorSet(set, atlas->color(), light_grid_tex_);
            frames_.release(scene_set_);
            scene_set_ = set;
            shadow_rt_ = std::move(atlas);
            shadow_rt_size_ = size;
        }

        bool RenderSystem::ensureEditorSceneSet(bool needs_shadow, uint32_t grid_w, uint32_t grid_h)
        {
            const uint32_t size = stats_.quality.atlasSize(settings_.shadow_map_size);
            const bool resize = needs_shadow && (!editor_shadow_rt_ || !editor_shadow_rt_->valid() ||
                                                 editor_shadow_rt_->width() != size);
            const bool resize_grid = (grid_w > 0 && grid_h > 0) &&
                                     (!editor_light_grid_tex_ || editor_light_grid_w_ != grid_w || editor_light_grid_h_ != grid_h);
            if (!resize && !resize_grid && editor_scene_set_) return true;

            // Never rewrite a set referenced by an in-flight or already recorded pass.
            auto rt = resize ? createRenderTexture("editor.shadow", size, size, true, true) : editor_shadow_rt_;
            if (needs_shadow && !rt) return false;
            RHI::RHITexture *new_grid = editor_light_grid_tex_;
            if (resize_grid)
            {
                RHI::TextureDesc td;
                td.format = RHI::PixelFormat::RGBA8_UNORM;
                td.width = grid_w;
                td.height = grid_h;
                td.usage = (uint32_t)RHI::TextureUsageFlagBits::Sampled | (uint32_t)RHI::TextureUsageFlagBits::TransferDst;
                td.name = "editor.fp_light_grid";
                new_grid = device_->createTexture(td);
                if (!new_grid) return false;
                editor_light_grid_last_bytes_.clear();
            }
            auto *set = device_->createDescriptorSet(mesh_layout_, 0);
            if (!set)
            {
                if (resize_grid && new_grid) device_->destroyTexture(new_grid);
                return false;
            }
            writeSceneDescriptorSet(set, rt ? rt->color() : nullptr, new_grid);
            frames_.release(editor_scene_set_);
            editor_scene_set_ = set;
            editor_shadow_rt_ = std::move(rt);
            if (resize_grid)
            {
                if (editor_light_grid_tex_) frames_.release(editor_light_grid_tex_);
                editor_light_grid_tex_ = new_grid;
                editor_light_grid_w_ = grid_w;
                editor_light_grid_h_ = grid_h;
            }
            return true;
        }

        bool RenderSystem::uploadLightGrid(bool editor, uint32_t grid_w, uint32_t grid_h,
                                           const std::vector<uint8_t> &rgba)
        {
            if (!device_ || grid_w == 0 || grid_h == 0 || rgba.empty()) return false;
            if (editor)
            {
                if (!ensureEditorSceneSet(false, grid_w, grid_h) || !editor_light_grid_tex_) return false;
                if (editor_light_grid_last_bytes_ == rgba) return true;
                device_->writeTexture(editor_light_grid_tex_, rgba.data(), rgba.size(), grid_w, grid_h, 0, 0, 1);
                editor_light_grid_last_bytes_ = rgba;
                return true;
            }
            if (!light_grid_tex_ || light_grid_w_ != grid_w || light_grid_h_ != grid_h)
            {
                RHI::TextureDesc td;
                td.format = RHI::PixelFormat::RGBA8_UNORM;
                td.width = grid_w;
                td.height = grid_h;
                td.usage = (uint32_t)RHI::TextureUsageFlagBits::Sampled | (uint32_t)RHI::TextureUsageFlagBits::TransferDst;
                td.name = "fp.light_grid";
                auto *grid = device_->createTexture(td);
                if (!grid) return false;
                auto *set = device_->createDescriptorSet(mesh_layout_, 0);
                if (!set)
                {
                    device_->destroyTexture(grid);
                    return false;
                }
                writeSceneDescriptorSet(set, shadowMapTexture(), grid);
                frames_.release(scene_set_);
                if (light_grid_tex_) frames_.release(light_grid_tex_);
                scene_set_ = set;
                light_grid_tex_ = grid;
                light_grid_w_ = grid_w;
                light_grid_h_ = grid_h;
                light_grid_last_bytes_.clear();
            }
            if (light_grid_last_bytes_ == rgba) return true;
            device_->writeTexture(light_grid_tex_, rgba.data(), rgba.size(), grid_w, grid_h, 0, 0, 1);
            light_grid_last_bytes_ = rgba;
            return true;
        }

        bool RenderSystem::updateSceneBackground(const std::vector<uint8_t> &rgba, uint32_t width,
                                                  uint32_t height, bool mirror)
        {
            if (!initialized_ || !width || !height || width > device_->info().max_texture_size ||
                height > device_->info().max_texture_size || rgba.size() != uint64_t(width) * height * 4)
                return false;

            auto &bg = background_;
            if (!bg.texture || bg.texture->width() != width || bg.texture->height() != height)
            {
                RHI::TextureDesc desc;
                desc.name = "scene.background";
                desc.width = width;
                desc.height = height;
                desc.format = RHI::PixelFormat::RGBA8_SRGB; // sample in linear space before HDR composition
                desc.usage = uint32_t(RHI::TextureUsageFlagBits::Sampled) | uint32_t(RHI::TextureUsageFlagBits::TransferDst);
                auto *texture = device_->createTexture(desc);
                if (!texture) return false; // keep displaying the last complete frame
                forgetTexture(bg.texture);
                frames_.release(bg.texture);
                bg.texture = texture;
                resetTaaHistory();
            }
            if (bg.mirror != mirror) resetTaaHistory();
            bg.mirror = mirror;
            bg.pending = nullptr;

            // As for video playback, avoid synchronous writeTexture on Metal/Vulkan.
            // The device has acquired this slot, but FrameAllocator still points at
            // the previous frame during simulation. Only record the copy at render
            // time so a second update or stop in this tick can safely supersede it.
            if (device_->currentCommandBuffer() && (device_->backend() == RHI::BackendType::Metal ||
                                                     device_->backend() == RHI::BackendType::Vulkan))
            {
                const auto slot = device_->currentFrameIndex();
                if (slot >= bg.uploads.size()) bg.uploads.resize(slot + 1);
                auto *&buffer = bg.uploads[slot];
                if (!buffer || buffer->size() < rgba.size())
                {
                    RHI::BufferDesc desc;
                    desc.name = "scene.background.upload";
                    desc.size = rgba.size();
                    desc.memory_usage = RHI::MemoryUsage::CpuToGpu;
                    desc.usage = uint32_t(RHI::BufferUsageFlagBits::TransferSrc);
                    frames_.release(buffer);
                    buffer = device_->createBuffer(desc);
                }
                if (buffer)
                {
                    device_->writeBuffer(buffer, rgba.data(), rgba.size());
                    bg.pending = buffer;
                    return true;
                }
            }
            // GL/WebGPU queue writes, or offscreen capture outside beginFrame.
            device_->writeTexture(bg.texture, rgba.data(), rgba.size(), width, height);
            return true;
        }

        void RenderSystem::uploadSceneBackground(RHI::RHICommandBuffer *cmd)
        {
            auto &bg = background_;
            if (!bg.pending) return;
            RHI::TextureBarrier barrier;
            barrier.texture = bg.texture;
            barrier.old_layout = bg.texture->currentLayout();
            barrier.new_layout = RHI::TextureLayout::TransferDstOptimal;
            cmd->pipelineBarrier(&barrier, 1);
            RHI::BufferImageCopy copy;
            copy.width = bg.texture->width();
            copy.height = bg.texture->height();
            cmd->copyBufferToImage(bg.pending, bg.texture, copy);
            barrier.old_layout = barrier.new_layout;
            barrier.new_layout = RHI::TextureLayout::ShaderReadOnlyOptimal;
            cmd->pipelineBarrier(&barrier, 1);
            bg.pending = nullptr;
        }

        void RenderSystem::clearSceneBackground()
        {
            if (!background_.texture) return;
            forgetTexture(background_.texture);
            frames_.release(background_.texture);
            for (auto *buffer : background_.uploads) frames_.release(buffer);
            background_ = {};
            resetTaaHistory();
        }

        void RenderSystem::resetTaaHistory()
        {
            taa_history_valid_ = false;
            taa_history_frames_ = 0;
            taa_sample_index_ = 0;
            taa_prev_jitter_uv_ = Math::Vec2(0.0f);
        }

        bool RenderSystem::ensureTaaTargets(uint32_t w, uint32_t h, RHI::RHICommandBuffer *cmd)
        {
            w = std::max(1u, w);
            h = std::max(1u, h);
            if (taa_w_ == w && taa_h_ == h && taa_history_[0] && taa_history_[1] &&
                taa_history_[0]->valid() && taa_history_[1]->valid())
                return true;
            for (int i = 0; i < 2; ++i)
            {
                if (!taa_history_[i])
                    taa_history_[i] = createRenderTexture(i == 0 ? "taa.history0" : "taa.history1", w, h, true, false);
                else if (!taa_history_[i]->resizeDeferred(w, h, cmd))
                    return false;
            }
            taa_w_ = w;
            taa_h_ = h;
            resetTaaHistory();
            return taa_history_[0] && taa_history_[0]->valid() && taa_history_[1] && taa_history_[1]->valid();
        }

        void RenderSystem::destroyEffectChain()
        {
            for (auto &kv : fg_sets_)
                if (kv.second.set) frames_.release(kv.second.set);
            fg_sets_.clear();
            fg_temp_a_.reset();
            fg_ao_final_.reset();
            fg_bloom_final_.reset();
            graph_rt_pool_.clear();
            graph_node_textures_.clear();
            fg_chain_w_ = fg_chain_h_ = 0;
        }

        void RenderSystem::ensureEffectChain(uint32_t full_w, uint32_t full_h, bool ao, bool bloom,
                                             RHI::RHICommandBuffer *cmd)
        {
            const auto w = std::max(1u, full_w / 2), h = std::max(1u, full_h / 2);
            if (fg_chain_w_ == w && fg_chain_h_ == h && bool(fg_temp_a_) == (ao || bloom) &&
                bool(fg_ao_final_) == ao && bool(fg_bloom_final_) == bloom) return;
            fg_chain_w_ = w;
            fg_chain_h_ = h;
            auto prepare = [&](RenderTexturePtr &rt, bool active, const char *name)
            {
                if (!active) rt.reset();
                else if (!rt) rt = createRenderTexture(name, fg_chain_w_, fg_chain_h_, true, false);
                else if (!rt->resizeDeferred(fg_chain_w_, fg_chain_h_, cmd)) rt.reset();
            };
            // The release hook invalidates affected descriptors. Old GPU objects
            // retire with their frame slot, including on allocation failure.
            prepare(fg_temp_a_, ao || bloom, "fg.temp_a");
            prepare(fg_ao_final_, ao && fg_temp_a_, "fg.ao_final");
            prepare(fg_bloom_final_, bloom && fg_temp_a_, "fg.bloom_final");
        }

        void RenderSystem::collectPostStats()
        {
            auto &post = stats_.post;
            auto add = [&](const RenderTexturePtr &rt)
            {
                if (!rt) return;
                post.target_bytes += rtBytes(rt);
                ++post.targets;
            };
            add(fg_temp_a_);
            add(fg_ao_final_);
            add(fg_bloom_final_);
            for (const auto &rt : graph_rt_pool_) add(rt);
            post.capture_bytes = rtBytes(capture_target_);
        }

        RHI::RHIDescriptorSet *RenderSystem::fgSingleSet(RHI::RHIResourceLayout *layout,
                                                         RHI::RHITexture *texture, bool nearest)
        {
            if (!layout || !texture) return nullptr;
            const bool is_depth = RHI::pixelFormatIsDepth(texture->format());
            RHI::RHISampler *sampler = ((is_depth || nearest) && nearest_clamp_) ? nearest_clamp_ : linear_clamp_;
            uint64_t key = 1469598103934665603ull;
            for (uint64_t v : {(uint64_t)(uintptr_t)layout, (uint64_t)(uintptr_t)texture, (uint64_t)(uintptr_t)sampler})
            {
                key ^= v;
                key *= 1099511628211ull;
            }
            auto it = fg_sets_.find(key);
            if (it != fg_sets_.end()) return it->second.set;

            RHI::RHIDescriptorSet *set = device_->createDescriptorSet(layout, 0);
            if (!set) return nullptr;
            RHI::DescriptorBufferInfo ubo_info{frames_.uniformBuffer(), 0, sizeof(FgParamsUBO)};
            RHI::DescriptorImageInfo img{texture, sampler,
                                         RHI::TextureLayout::ShaderReadOnlyOptimal, 0, 0, 1};
            RHI::WriteDescriptorSet writes[2];
            writes[0] = RHI::WriteDescriptorSet{0, 0, 1, RHI::ResourceType::UniformBufferDynamic, &ubo_info, nullptr};
            writes[1] = RHI::WriteDescriptorSet{1, 0, 1, RHI::ResourceType::CombinedImageSampler, nullptr, &img};
            set->write(writes, 2);
            fg_sets_[key] = FgSetEntry{set, {texture, nullptr, nullptr}};
            return set;
        }

        RHI::RHIDescriptorSet *RenderSystem::fgCompositeSet(RHI::RHITexture *hdr, RHI::RHITexture *ao,
                                                            RHI::RHITexture *bloom)
        {
            if (!fg_composite_layout_ || !hdr) return nullptr;
            RHI::RHITexture *t1 = ao ? ao : white_;
            RHI::RHITexture *t2 = bloom ? bloom : white_;
            uint64_t key = 1469598103934665603ull;
            for (uintptr_t p : {(uintptr_t)fg_composite_layout_, (uintptr_t)hdr, (uintptr_t)t1, (uintptr_t)t2})
            {
                key ^= (uint64_t)p;
                key *= 1099511628211ull;
            }
            auto it = fg_sets_.find(key);
            if (it != fg_sets_.end()) return it->second.set;

            RHI::RHIDescriptorSet *set = device_->createDescriptorSet(fg_composite_layout_, 0);
            if (!set) return nullptr;
            RHI::DescriptorBufferInfo ubo_info{frames_.uniformBuffer(), 0, sizeof(FgParamsUBO)};
            RHI::DescriptorImageInfo imgs[3] = {
                {hdr, linear_clamp_, RHI::TextureLayout::ShaderReadOnlyOptimal, 0, 0, 1},
                {t1, linear_clamp_, RHI::TextureLayout::ShaderReadOnlyOptimal, 0, 0, 1},
                {t2, linear_clamp_, RHI::TextureLayout::ShaderReadOnlyOptimal, 0, 0, 1},
            };
            RHI::WriteDescriptorSet writes[4];
            writes[0] = RHI::WriteDescriptorSet{0, 0, 1, RHI::ResourceType::UniformBufferDynamic, &ubo_info, nullptr};
            for (uint32_t i = 0; i < 3; ++i)
                writes[i + 1] = RHI::WriteDescriptorSet{i + 1, 0, 1, RHI::ResourceType::CombinedImageSampler,
                                                        nullptr, &imgs[i]};
            set->write(writes, 4);
            fg_sets_[key] = FgSetEntry{set, {hdr, t1, t2}};
            return set;
        }

        RHI::RHIDescriptorSet *RenderSystem::atmosphereSet(RHI::RHITexture *hdr, RHI::RHITexture *depth)
        {
            if (!atmosphere_layout_ || !hdr || !depth) return nullptr;
            uint64_t key = 1469598103934665603ull;
            for (uintptr_t p : {(uintptr_t)atmosphere_layout_, (uintptr_t)hdr, (uintptr_t)depth})
                key = (key ^ p) * 1099511628211ull;
            auto it = fg_sets_.find(key);
            if (it != fg_sets_.end()) return it->second.set;
            auto *set = device_->createDescriptorSet(atmosphere_layout_, 0);
            if (!set) return nullptr;
            RHI::DescriptorBufferInfo params{frames_.uniformBuffer(), 0, sizeof(AtmosphereUBO)};
            RHI::DescriptorImageInfo color{hdr,linear_clamp_,RHI::TextureLayout::ShaderReadOnlyOptimal,0,0,1};
            RHI::DescriptorImageInfo z{depth,nearest_clamp_,RHI::TextureLayout::ShaderReadOnlyOptimal,0,0,1};
            RHI::WriteDescriptorSet writes[] = {
                {0,0,1,RHI::ResourceType::UniformBufferDynamic,&params,nullptr},
                {1,0,1,RHI::ResourceType::CombinedImageSampler,nullptr,&color},
                {2,0,1,RHI::ResourceType::CombinedImageSampler,nullptr,&z}
            };
            set->write(writes,3);
            fg_sets_[key] = FgSetEntry{set,{hdr,depth,nullptr}};
            return set;
        }

        RHI::RHIDescriptorSet *RenderSystem::fgColorDepthSet(RHI::RHITexture *hdr, RHI::RHITexture *history,
                                                             RHI::RHITexture *depth)
        {
            if (!fg_color_depth_layout_ || !hdr || !depth) return nullptr;
            RHI::RHITexture *hist = history ? history : hdr;
            uint64_t key = 1469598103934665603ull;
            for (uintptr_t p : {(uintptr_t)fg_color_depth_layout_, (uintptr_t)hdr, (uintptr_t)hist, (uintptr_t)depth})
            {
                key ^= (uint64_t)p;
                key *= 1099511628211ull;
            }
            auto it = fg_sets_.find(key);
            if (it != fg_sets_.end()) return it->second.set;

            RHI::RHIDescriptorSet *set = device_->createDescriptorSet(fg_color_depth_layout_, 0);
            if (!set) return nullptr;
            RHI::DescriptorBufferInfo ubo_info{frames_.uniformBuffer(), 0, sizeof(FgParamsUBO)};
            RHI::DescriptorImageInfo imgs[3] = {
                {hdr, linear_clamp_, RHI::TextureLayout::ShaderReadOnlyOptimal, 0, 0, 1},
                {hist, linear_clamp_, RHI::TextureLayout::ShaderReadOnlyOptimal, 0, 0, 1},
                {depth, nearest_clamp_, RHI::TextureLayout::ShaderReadOnlyOptimal, 0, 0, 1},
            };
            RHI::WriteDescriptorSet writes[4];
            writes[0] = RHI::WriteDescriptorSet{0, 0, 1, RHI::ResourceType::UniformBufferDynamic, &ubo_info, nullptr};
            for (uint32_t i = 0; i < 3; ++i)
                writes[i + 1] = RHI::WriteDescriptorSet{i + 1, 0, 1, RHI::ResourceType::CombinedImageSampler,
                                                        nullptr, &imgs[i]};
            set->write(writes, 4);
            fg_sets_[key] = FgSetEntry{set, {hdr, hist, depth}};
            return set;
        }

        //==================================================================
        // Render targets
        //==================================================================
        RenderTexturePtr RenderSystem::createRenderTexture(const std::string &name, uint32_t width, uint32_t height,
                                                           bool hdr, bool depth)
        {
            FrameAllocator *frames = &frames_;
            auto rt = std::make_shared<RenderTexture>(
                device_, name, width, height, hdr ? RHI::PixelFormat::RGBA16_SFLOAT : RHI::PixelFormat::RGBA8_UNORM, depth,
                [frames](std::function<void()> fn) { frames->release(std::move(fn)); });
            if (!rt->valid() && hdr)
            {
                GEN_LOG_WARN("[Render] '%s': RGBA16F not renderable, falling back to RGBA8", name.c_str());
                rt = std::make_shared<RenderTexture>(device_, name, width, height, RHI::PixelFormat::RGBA8_UNORM, depth,
                                                     [frames](std::function<void()> fn) { frames->release(std::move(fn)); });
            }
            if (!rt->valid()) return nullptr;
            rt->setReleaseHook([](RenderTexture *self, void *user)
                               {
                                   RenderSystem *rs = static_cast<RenderSystem *>(user);
                                   rs->forgetTexture(self->color());
                                   rs->forgetTexture(self->depth());
                               },
                               this);
            render_textures_.erase(std::remove_if(render_textures_.begin(), render_textures_.end(),
                                                  [](const std::weak_ptr<RenderTexture> &w) { return w.expired(); }),
                                   render_textures_.end());
            render_textures_.push_back(rt);
            return rt;
        }

        bool RenderSystem::createTargets(uint32_t width, uint32_t height)
        {
            destroyTargets();
            hdr_target_ = createRenderTexture("camera.hdr", width, height, true, true);
            if (!hdr_target_)
            {
                GEN_LOG_ERROR("[Render] failed to create the camera target");
                return false;
            }
            settings_.hdr_width = hdr_target_->width();
            settings_.hdr_height = hdr_target_->height();
            GEN_LOG_INFO("[Render] targets: hdr %ux%u (fmt %u, depth fmt %u)", hdr_target_->width(),
                         hdr_target_->height(), (unsigned)hdr_target_->colorFormat(),
                         (unsigned)device_->info().depth_format);
            return true;
        }

        bool RenderSystem::ensureCaptureTarget()
        {
            if (capture_target_ && capture_target_->valid()) return true;
            capture_target_ = createRenderTexture("capture", width(), height(), false, false);
            if (!capture_target_) return false;
            capture_target_->setRow0Top(true);
            return true;
        }

        void RenderSystem::destroyTargets()
        {
            hdr_target_.reset();
            capture_target_.reset();
        }

        void RenderSystem::resize(uint32_t width, uint32_t height)
        {
            if (!device_ || width == 0 || height == 0) return;
            if (this->width() == width && this->height() == height) return;
            device_->waitIdle();
            resolution_pending_.clear();
            resolution_.resetSamples();
            calibration_.interrupt();
            resolution_ms_ = 0;
            missing_timings_ = 0;
            if (hdr_target_) hdr_target_->resize(width, height);
            capture_target_.reset();
            scratch_targets_.clear();
            graph_rt_pool_.clear();
            graph_node_textures_.clear();
            fg_chain_w_ = fg_chain_h_ = 0;
            taa_history_[0].reset();
            taa_history_[1].reset();
            taa_w_ = taa_h_ = 0;
            resetTaaHistory();
            if (fg_) fg_->flushRetired();
            frames_.flushReleases();
            settings_.hdr_width = width;
            settings_.hdr_height = height;
        }

        RHI::RHIFramebuffer *RenderSystem::faceFramebuffer(RHI::RHITexture *texture, uint32_t mip, uint32_t layer,
                                                           RHI::PixelFormat format, const std::string &name)
        {
            uint64_t key = (uint64_t)(uintptr_t)texture;
            key = key * 1000003u ^ (uint64_t)mip;
            key = key * 1000003u ^ (uint64_t)layer;
            key = key * 1000003u ^ (uint64_t)format;
            auto it = face_framebuffers_.find(key);
            if (it != face_framebuffers_.end()) return it->second;

            RHI::RenderPassDesc rpd;
            rpd.name = name + ".pass";
            rpd.attachment_count = 1;
            rpd.attachments[0].format = format;
            rpd.attachments[0].load_op = RHI::LoadOp::Clear;
            rpd.attachments[0].store_op = RHI::StoreOp::Store;
            rpd.attachments[0].initial_layout = RHI::TextureLayout::Undefined;
            rpd.attachments[0].final_layout = RHI::TextureLayout::ColorAttachmentOptimal;

            RHI::FramebufferDesc fbd;
            fbd.render_pass = rpd;
            fbd.width = std::max(1u, texture->width() >> mip);
            fbd.height = std::max(1u, texture->height() >> mip);
            fbd.name = name;
            fbd.attachments.push_back(RHI::FramebufferDesc::Attachment{texture, mip, layer});
            RHI::RHIFramebuffer *fb = device_->createFramebuffer(fbd);
            if (fb) face_framebuffers_[key] = fb;
            return fb;
        }

        //==================================================================
        // Registration
        //==================================================================
        uint32_t RenderSystem::registerModel(const ModelData &model, const std::string &name_hint)
        {
            if (!scene_) return 0xFFFFFFFFu;
            std::vector<uint32_t> indices = scene_->uploadModel(model, name_hint);
            return indices.empty() ? 0xFFFFFFFFu : indices.front();
        }

        void RenderSystem::bindEntityMeshes(const EntityMeshBinding &b)
        {
            if (!b.entity.valid()) return;
            bindings_[b.entity.id] = b;
        }

        const RenderSystem::EntityMeshBinding *RenderSystem::binding(ECS::Entity e) const
        {
            auto it = bindings_.find(e.id);
            return (it != bindings_.end() && it->second.entity.generation == e.generation) ? &it->second : nullptr;
        }

        GpuMesh *RenderSystem::particleSourceMesh(const ECS::World &world, ECS::Entity source) const
        {
            const auto *b = binding(source);
            const auto *mc = world.getComponent<ECS::MeshComponent>(source);
            if (!b || !mc || !mc->model) return nullptr;
            for (size_t i = 0; i < b->mesh_indices.size() && i < mc->model->meshes.size(); ++i)
            {
                if (mc->model->meshes[i].has_skin || (!mc->mesh_indices.empty() &&
                    std::find(mc->mesh_indices.begin(), mc->mesh_indices.end(), int(i)) == mc->mesh_indices.end()))
                    continue;
                auto *mesh = scene_->mesh(b->mesh_indices[i]);
                if (mesh && mesh->index_count && mesh->bounds.valid && mesh->vertex_buffer && mesh->index_buffer)
                    return mesh;
            }
            return nullptr;
        }

        RenderSystem::ScriptCommandScope::ScriptCommandScope(RenderSystem *render, const void *owner)
            : render_(render), previous_(render ? render->script_owner_ : nullptr)
        {
            if (render_) render_->script_owner_ = owner;
        }

        RenderSystem::ScriptCommandScope::~ScriptCommandScope()
        {
            if (render_) render_->script_owner_ = previous_;
        }

        void RenderSystem::CommandList::add(const CommandBufferPtr &cb, const void *owner, bool once)
        {
            if (!cb || (!once && std::find(begin(), end(), cb) != end())) return;
            buffers.push_back(cb);
            owners.push_back(owner);
        }

        void RenderSystem::CommandList::remove(const CommandBufferPtr &cb)
        {
            const auto it = std::find(begin(), end(), cb);
            if (it == end()) return;
            owners.erase(owners.begin() + (it - begin()));
            buffers.erase(it);
        }

        void RenderSystem::CommandList::clearScripts(const void *owner)
        {
            size_t keep = 0;
            for (size_t i = 0; i < buffers.size(); ++i)
            {
                if (owners[i] && (!owner || owners[i] == owner)) continue;
                if (keep != i)
                {
                    buffers[keep] = std::move(buffers[i]);
                    owners[keep] = owners[i];
                }
                ++keep;
            }
            buffers.resize(keep);
            owners.resize(keep);
        }

        void RenderSystem::clearScriptCommandBuffers(const void *owner)
        {
            for (auto &list : injected_) list.clearScripts(owner);
            once_.clearScripts(owner);
            custom_.clearScripts(owner);
        }

        void RenderSystem::addCommandBuffer(CameraEvent event, const CommandBufferPtr &cb)
        {
            if ((uint32_t)event >= (uint32_t)CameraEvent::Count) return;
            injected_[(size_t)event].add(cb, script_owner_);
        }

        void RenderSystem::removeCommandBuffer(CameraEvent event, const CommandBufferPtr &cb)
        {
            if ((uint32_t)event >= (uint32_t)CameraEvent::Count) return;
            injected_[(size_t)event].remove(cb);
        }

        void RenderSystem::clearCommandBuffers()
        {
            for (auto &list : injected_) list.clear();
            once_.clear();
            gaussian_submissions_.clear();
            custom_.clear();
        }

        void RenderSystem::executeCommandBuffer(const CommandBufferPtr &cb)
        {
            once_.add(cb, script_owner_, true);
        }

        void RenderSystem::addCustomCommandBuffer(const CommandBufferPtr &cb)
        {
            custom_.add(cb, script_owner_);
        }

        void RenderSystem::removeCustomCommandBuffer(const CommandBufferPtr &cb)
        {
            custom_.remove(cb);
        }

        //==================================================================
        // Debug lines
        //==================================================================
        void RenderSystem::clearDebugLines() { debug_vertices_.clear(); }

        void RenderSystem::drawLine(const Math::Vec3 &a, const Math::Vec3 &b, const Math::Color &color)
        {
            debug_vertices_.push_back(DebugVertex{{a.x, a.y, a.z}, {color.r, color.g, color.b, color.a}});
            debug_vertices_.push_back(DebugVertex{{b.x, b.y, b.z}, {color.r, color.g, color.b, color.a}});
        }

        void RenderSystem::drawBox(const Math::AABB &box, const Math::Color &color)
        {
            if (!box.valid) return;
            Math::Vec3 mn = box.minPoint, mx = box.maxPoint;
            Math::Vec3 c[8] = {
                {mn.x, mn.y, mn.z}, {mx.x, mn.y, mn.z}, {mx.x, mx.y, mn.z}, {mn.x, mx.y, mn.z},
                {mn.x, mn.y, mx.z}, {mx.x, mn.y, mx.z}, {mx.x, mx.y, mx.z}, {mn.x, mx.y, mx.z},
            };
            static const int edges[12][2] = {{0, 1}, {1, 2}, {2, 3}, {3, 0}, {4, 5}, {5, 6},
                                             {6, 7}, {7, 4}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
            for (auto &e : edges) drawLine(c[e[0]], c[e[1]], color);
        }

        void RenderSystem::drawSphere(const Math::Vec3 &center, float radius, const Math::Color &color, int segments)
        {
            segments = std::max(6, segments);
            for (int axis = 0; axis < 3; ++axis)
            {
                for (int i = 0; i < segments; ++i)
                {
                    float a0 = Math::TWO_PI * (float)i / (float)segments;
                    float a1 = Math::TWO_PI * (float)(i + 1) / (float)segments;
                    Math::Vec3 p0, p1;
                    if (axis == 0)
                    {
                        p0 = center + Math::Vec3(0, std::cos(a0), std::sin(a0)) * radius;
                        p1 = center + Math::Vec3(0, std::cos(a1), std::sin(a1)) * radius;
                    }
                    else if (axis == 1)
                    {
                        p0 = center + Math::Vec3(std::cos(a0), 0, std::sin(a0)) * radius;
                        p1 = center + Math::Vec3(std::cos(a1), 0, std::sin(a1)) * radius;
                    }
                    else
                    {
                        p0 = center + Math::Vec3(std::cos(a0), std::sin(a0), 0) * radius;
                        p1 = center + Math::Vec3(std::cos(a1), std::sin(a1), 0) * radius;
                    }
                    drawLine(p0, p1, color);
                }
            }
        }

    } // namespace Render
} // namespace Genesis
