// Scene-load preflight for the existing graphics pipeline cache. No frame,
// resource uploads, scripts, simulation, or command buffer replay.
#include "renderer/render_system.hpp"
#include "particles/particle_system.hpp"
#include "game/ui_layout.hpp"
#include "game/world_2d.hpp"
#include "foundation_layer/genesis_log.hpp"

#include <algorithm>
#include <chrono>
#include <map>
#include <unordered_set>

namespace Genesis::Render
{
    void RenderSystem::onSceneLoaded(ECS::World &world, bool headless)
    {
        warmup_ = {};
        frame_start_ = pipelines_.counts();
        if (settings_.prewarm_pipelines) prewarmPipelines(world, headless);
    }

    void RenderSystem::prewarmPipelines(ECS::World &world, bool headless)
    {
        if (!initialized_ || !hdr_target_) return;
        const auto start = std::chrono::steady_clock::now();
        const auto before = pipelines_.counts();
        warmup_.requested = true;
        warmup_.limited = false;

        // Bound synchronous driver work even for a large user-authored graph.
        // Nothing outside this set is disabled. New keys follow the lazy path.
        constexpr size_t limit = 32;
        std::unordered_set<PipelineKey, PipelineKeyHasher> seen;
        auto add = [&](const PipelineKey &key)
        {
            const auto k = key.canonical();
            if (seen.size() >= limit)
            {
                if (!seen.count(k)) warmup_.limited = true;
                return;
            }
            if (seen.insert(k).second) pipelines_.prewarm(k);
        };

        using Format = RHI::PixelFormat;
        using K = GraphNodeKind;
        const auto camera = hdr_target_->target();
        const auto hdr = camera.color_format;
        const auto quality = effectQuality();
        const auto low = EffectQuality::resolve(EffectTier::Low, quality_device_);
        const bool may_downgrade = calibratingQuality();
        // Warm compact shaders only on mobile Auto or Low. The existing
        // key set deduplicates materials that share a single variant.
        auto variants = [&](auto prepare)
        {
            prepare(quality);
            if (may_downgrade) prepare(low);
        };
        TargetRef output;
        if (game_view_target_ && game_view_target_->valid()) output = game_view_target_->target();
        else if (!headless && !inspect_passes_ && device_->swapchainFormat() != Format::Undefined)
            output.color_format = device_->swapchainFormat();

        auto effect = [&](const char *name, RHI::RHIResourceLayout *layout, bool final = false)
        {
            if (!layout) return;
            add(PipelineKey::fullscreen(name, layout, final ? output.color_format : hdr,
                                        final ? output.depth_format : Format::Undefined));
        };
        bool sky = settings_.show_skybox;
        bool bake = false;
        world.each<ECS::EnvironmentComponent>([&](ECS::Entity, const auto &env)
        {
            sky = env.show_skybox;
            bake |= env.ibl_dirty && (sky || env.use_ibl);
        });
        if (bake && hdr == Format::RGBA16_SFLOAT)
        {
            // Match the baker's preferred formats. Device-specific fallback
            // formats are only known after allocating the bake targets.
            for (auto *name : {"ibl/equirect_to_cube.frag", "ibl/irradiance.frag", "ibl/prefilter.frag"})
                effect(name, ibl_layout_);
            add(PipelineKey::fullscreen("ibl/brdf_lut.frag", ibl_layout_, Format::RG16_SFLOAT));
        }

        bool overlay = false;
        world.each<ECS::UIWidgetComponent>([&](ECS::Entity, const auto &) { overlay = true; });
        world.each<ECS::TileMapComponent>([&](ECS::Entity, const auto &map) { overlay |= map.visible; });
        world.each<ECS::Body2DComponent>([&](ECS::Entity, const auto &body) { overlay |= body.visible; });
        auto media = [&](ECS::Entity, const auto &item)
        {
            if (!item.visible) return;
            if (item.screen_space) overlay = true;
            else add(batchKey(camera, item.depth_test, BlendPreset::Alpha));
        };
        world.each<ECS::SpriteAnimationComponent>(media);
        world.each<ECS::VideoComponent>(media);
        if (settings_.draw_text_components && font() && settings_.pipeline_mode != PipelineMode::Custom)
            world.each<ECS::TextComponent>([&](ECS::Entity e, const auto &text)
            {
                if (!text.text.empty()) media(e, text);
            });
        if (overlay) add(batchKey(output, false, BlendPreset::Alpha));

        auto halfChain = [&](bool ao)
        {
            if (ao) effect("post/ssao.frag", fg_nearest_layout_);
            else effect("post/bloom_bright.frag", fg_single_layout_);
            effect("post/fg_blur.frag", fg_single_layout_);
        };
        // Merge layers for repeated passes with the same shading model.
        std::vector<std::pair<ShadingMode, uint32_t>> modes;
        auto scenePass = [&](ShadingMode mode, uint32_t layers, bool show_sky)
        {
            if (sky && show_sky)
                add(PipelineKey::fullscreen("scene/skybox.frag", skybox_layout_, hdr, camera.depth_format, true));
            for (auto &entry : modes)
                if (entry.first == mode) { entry.second |= layers; return; }
            modes.emplace_back(mode, layers);
        };

        auto &pg = pipeline_graph_;
        const bool custom = settings_.pipeline_mode == PipelineMode::Custom;
        const bool graph = !custom && settings_.use_pipeline_graph && (!pg.isDirty() || pg.compile()) &&
                           !pg.compiledOrder().empty();
        bool shadow = false;
        if (graph)
        {
            // Only follow live links. The executor still decides whether to
            // bypass a filter, fuse the output, or fall back on allocation failure.
            uint32_t terminal = 0;
            const auto *sink = pg.findNode(pg.compiledOrder().back());
            if (sink && sink->kind == K::ViewportOutput && settings_.fuse_output &&
                !pg.soloNode() && !inspect_passes_ && !settings_.pipeline_graph_keep_node_textures &&
                settings_.resolutionCeiling(adaptive_cap_) == 1.f)
                if (const auto *link = pg.executionInput(sink->id, 0)) terminal = link->from_node;
            bool fused = false;
            for (uint32_t id : pg.compiledOrder())
            {
                const auto *n = pg.findNode(id);
                if (!n || !n->live || !n->enabled) continue;
                const auto &p = n->params;
                switch (n->kind)
                {
                case K::ScenePass: scenePass(n->sceneShading(), n->scene_layers, p.x >= .5f); break;
                case K::DirectionalShadow: shadow = true; break;
                case K::SSAO: case K::Bloom: halfChain(n->kind == K::SSAO); break;
                case K::HdrComposite:
                    effect("post/fg_composite.frag", fg_composite_layout_, id == terminal);
                    fused |= id == terminal;
                    break;
                case K::FXAA:
                    if (p.x > 0)
                    {
                        effect("post/fxaa.frag", fg_single_layout_, id == terminal);
                        fused |= id == terminal;
                    }
                    break;
                case K::ColorLut:
                    if (p.x > 0 && !n->asset.empty()) effect("post/color_lut.frag", fg_composite_layout_);
                    break;
                case K::ScreenReflection:
                    if (p.x > 0) effect("post/screen_reflection.frag", fg_color_depth_layout_);
                    break;
                case K::DepthOfField:
                    if (p.z > 0 && p.w > 0) variants([&](const EffectQuality &q) {
                        effect(q.depthOfFieldShader(), fg_color_depth_layout_);
                    });
                    break;
                case K::TAA: effect("post/taa.frag", fg_color_depth_layout_); break;
                case K::TwoWayBlend: effect("post/fg_composite.frag", fg_composite_layout_); break;
                case K::ViewportOutput: break;
                default: effect("post/effects.frag", post_layout_); break;
                }
            }
            if (!fused) effect("post/effects.frag", post_layout_, true);
        }
        else if (!custom)
        {
            scenePass(settings_.shading_mode, AllSceneLayers, true);
            const bool fg = settings_.framegraph && !settings_.use_pipeline_graph;
            shadow = settings_.shadows_enabled && (!fg || settings_.fg_shadows);
            if (settings_.taa_enabled) effect("post/taa.frag", fg_color_depth_layout_);
            if (fg)
            {
                if (settings_.fg_ssao && settings_.ssao_intensity > 0) halfChain(true);
                if (settings_.fg_bloom && settings_.bloom_intensity > 0) halfChain(false);
                effect("post/fg_composite.frag", fg_composite_layout_, true);
            }
            else effect("post/effects.frag", post_layout_, true);
        }
        if (shadow) add(shadowKey(camera));
        if (!modes.empty() && (settings_.volume_fog || settings_.volume_clouds || settings_.ddgi))
        {
            variants([&](const EffectQuality &q) { effect(q.atmosphereShader(), atmosphere_layout_); });
        }

        // Count shared mesh/material pairs without constructing transforms,
        // instance buffers or the per-view culling plan during scene loading.
        const bool indirect = settings_.gpu_driven_enabled && gpu_driven_.ready() &&
                              !modes.empty() && (modes.front().second & SceneOpaque);
        std::map<std::pair<GpuMesh *, Material *>, uint32_t> instances;
        std::unordered_set<const Material *> materials;
        bool particles_share_fx_depth = false;
        if (!modes.empty()) world.each<ECS::MeshComponent>([&](ECS::Entity e, const auto &mc)
        {
            if (!mc.visible || !mc.model || warmup_.limited) return;
            const auto *b = binding(e);
            if (!b) return;
            for (const auto &placed : mc.model->flattenedNodes())
            {
                const size_t slot = size_t(placed.mesh_index);
                if (slot >= b->mesh_indices.size()) continue;
                if (!mc.mesh_indices.empty() && std::find(mc.mesh_indices.begin(), mc.mesh_indices.end(),
                                                          placed.mesh_index) == mc.mesh_indices.end()) continue;
                auto *mesh = scene_->mesh(b->mesh_indices[slot]);
                if (!mesh) continue;
                auto *m = meshMaterial(mc, *b, slot, *mesh);
                if (!m) continue;
                if (indirect && !m->isTransparent(modes.front().first) &&
                    (slot >= b->animated_vertex_buffers.size() || !b->animated_vertex_buffers[slot]))
                {
                    RenderItem item;
                    item.mesh = mesh;
                    item.material = m;
                    if (GpuDrivenPlan::eligible(item) &&
                        ++instances[{mesh, m}] == std::max(1u, settings_.gpu_driven_min_batch))
                    {
                        if (!settings_.mesh_shader_enabled || !meshlet_.ready())
                            variants([&](const EffectQuality &q) {
                                add(gpu_driven_.opaqueKey(*m, settings_.wireframe, hdr, camera.depth_format, q.compact));
                            });
                        if (shadow) add(gpu_driven_.shadowKey(hdr, camera.depth_format));
                    }
                }
                if (!materials.insert(m).second) continue;
                for (auto [mode, layers] : modes)
                {
                    if (!(layers & (m->isTransparent(mode) ? SceneTransparent : SceneOpaque))) continue;
                    if (m->usesSurfaceFx())
                    {
                        const bool layer = m->usesSurfaceLayer();
                        if (!(layer ? surfaceLayerLayout(false) : surfaceFxLayout())) continue;
                        if (shadow && layer && !m->isTransparent(mode) && m->fx.dissolve > 0.f && surfaceLayerLayout(true))
                            add(shadowKey(camera, true));
                        if (m->fx.distortion > 0.f || m->transmits(mode)) effect("post/effects.frag", post_layout_);
                        auto target = camera;
                        if (m->depth_test && m->fx.depth_fade > 0.f)
                        {
                            target.depth_format = Format::Undefined;
                            particles_share_fx_depth |= (layers & SceneParticles) != 0;
                        }
                        add(meshKey(*m, mode, false, target, false));
                        continue;
                    }
                    const bool glass = m->transmits(mode) && transmission_layout_;
                    if (glass) effect("post/effects.frag", post_layout_);
                    if (!m->usesPhysicalLayout() || physical_layout_) variants([&](const EffectQuality &q) {
                        add(meshKey(*m, mode, glass, camera, q.compact));
                    });
                }
            }
        });

        if (std::any_of(modes.begin(), modes.end(), [](const auto &m) { return m.second & SceneParticles; }))
        {
            bool has_soft = particles_share_fx_depth;
            bool has_billboards = false;
            const bool want_half = settings_.transparent_particle_resolution != TransparentResolution::Full &&
                                   fg_color_depth_layout_ != nullptr;
            world.each<ECS::ParticleEmitterComponent>([&](ECS::Entity, const auto &e) {
                has_soft |= e.enabled && e.soft_distance > 0;
                has_billboards |= e.enabled && e.render_mode != ECS::ParticleRenderMode::Mesh;
            });
            if (want_half && has_billboards)
            {
                auto comp = PipelineKey::fullscreen("post/transparent_composite.frag", fg_color_depth_layout_,
                                                    camera.color_format, Format::Undefined, false);
                comp.blend = BlendPreset::HalfResComposite;
                add(comp);
            }
            TargetRef half_target = camera;
            half_target.color_format = hdr;
            half_target.depth_format = Format::Undefined;
            world.each<ECS::ParticleEmitterComponent>([&](ECS::Entity, const auto &e) {
                if (!e.enabled || warmup_.limited) return;
                const auto blend = e.additive || e.blend_mode == ECS::BlendMode::Additive ?
                    BlendPreset::Additive : BlendPreset::Alpha;
                const bool gpu = e.gpu_simulation &&
                    !Particles::ParticleSystem::gpuFallbackReason(e, device_->info().supports_compute);
                const bool mesh = e.render_mode == ECS::ParticleRenderMode::Mesh;
                auto prepare = [&](bool soft) {
                    auto key = particleKey(camera, true, blend, {soft, mesh, gpu});
                    if (key.layout) add(key);
                };
                if (e.soft_distance <= 0) prepare(false);
                // Hard particles can sort into a depth-reading particle or FX pass.
                if (has_soft) prepare(true);
                if (want_half && !mesh)
                {
                    const auto hb = blend == BlendPreset::Alpha ? BlendPreset::HalfResAlpha : BlendPreset::Additive;
                    auto hkey = particleKey(half_target, true, hb, {true, false, gpu});
                    if (hkey.layout) add(hkey);
                }
            });
            if (has_soft || (want_half && has_billboards))
            {
                world.each<ECS::TrailRendererComponent>([&](ECS::Entity, const auto &t) {
                    if (!t.enabled || warmup_.limited) return;
                    const auto blend = t.blend_mode == ECS::BlendMode::Additive ? BlendPreset::Additive : BlendPreset::Alpha;
                    auto key = particleKey(camera, true, blend, {true, false, false});
                    if (key.layout) add(key);
                });
            }
        }
        if (settings_.transparent_overdraw_view && fg_single_layout_)
        {
            add(PipelineKey::fullscreen("post/overdraw_heatmap.frag", fg_single_layout_,
                                        camera.color_format, camera.depth_format, false));
        }
        warmup_.warm = pipelines_.counts() - before;
        // Manual requests may happen during the Editor UI phase. Exclude
        // just that work, preserving prior lookups in the current frame.
        const auto pending = before - frame_start_;
        frame_start_ = pipelines_.counts() - pending;
        warmup_.elapsed_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        GEN_LOG_INFO("[Pipeline] warmup created=%u cached=%u failed=%u limited=%d elapsed_ms=%.3f",
                     unsigned(warmup_.warm.created), unsigned(warmup_.warm.hits), unsigned(warmup_.warm.failed),
                     warmup_.limited, warmup_.elapsed_ms);
    }
}
