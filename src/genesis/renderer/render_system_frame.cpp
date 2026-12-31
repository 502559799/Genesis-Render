/*
 * Genesis Render - frame execution: scene sync, the built-in forward pipeline
 * and the CommandBuffer executor.
 *
 * The FrameExecutor is the single piece of code that turns rendering intent
 * into RHI calls.  The built-in forward pipeline is itself expressed with the
 * executor's primitives (bind target, draw items, blit), and user
 * CommandBuffers run through exactly the same code, so a custom pipeline has
 * the same capabilities as the built-in one:
 *
 *   targets  : lazily opened render passes; switching target closes the
 *              current pass, a later draw re-opens it with LoadOp::Load, a
 *              ClearRenderTarget re-opens it with LoadOp::Clear
 *   views    : any camera / view-projection, pushed as a PerFrame slice of
 *              the uniform ring (dynamic offset)
 *   geometry : RenderScene meshes with any Material, whole entities or the
 *              culled scene, skybox, debug lines
 *   post     : fullscreen blits with the post/effects.frag effect set
 *   batch    : 2D / 3D quads, lines, images and SDF text, merged into as
 *              few draws as the texture / space / depth state allows
 */
#include "debug/frame_profile.hpp"
#include "renderer/render_system.hpp"
#include "renderer/material_graph.hpp"
#include "particles/particle_system.hpp"
#include "renderer/render_internal.hpp"
#include "animation/skeleton.hpp"
#include "debug/profiler.hpp"
#include "foundation_layer/genesis_log.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cstdlib>

namespace Genesis
{
    namespace Render
    {
        namespace
        {
            // Pixel (top-left origin, y down) -> clip matrix for a viewport
            // rectangle given in the same pixel space.
            Math::Mat4 pixelToClip(float vx, float vy, float vw, float vh, bool row0_top)
            {
                Math::Mat4 m = Math::Mat4::identity();
                const float sy = row0_top ? 2.0f / vh : -2.0f / vh;
                m.m[0] = 2.0f / vw;
                m.m[5] = sy;
                m.m[10] = 1.0f;
                m.m[12] = -1.0f - vx * (2.0f / vw);
                m.m[13] = (row0_top ? -1.0f : 1.0f) - vy * sy;
                return m;
            }

            void fillPerFrame(PerFrameUBO &ubo, const CameraState &cam, uint32_t w, uint32_t h, double time, float dt,
                              uint64_t frame, float exposure)
            {
                ubo.view = GpuMat4::from(cam.view);
                ubo.projection = GpuMat4::from(cam.projection);
                ubo.view_projection = GpuMat4::from(cam.view_projection);
                ubo.inv_view_projection = GpuMat4::from(cam.inv_view_projection);
                ubo.inv_view = GpuMat4::from(cam.inv_view);
                ubo.camera_position = GpuVec4(cam.position.x, cam.position.y, cam.position.z, Math::toRadians(cam.fov_degrees));
                ubo.frame_params = GpuVec4((float)time, dt, (float)frame, exposure);
                ubo.viewport_params = GpuVec4((float)w, (float)h, 1.0f / (float)std::max(1u, w), 1.0f / (float)std::max(1u, h));
                ubo.backend_params = GpuVec4(0.0f, cam.depth_zero_to_one ? 1.0f : 0.0f, 0.0f, 0.0f);
            }
        } // namespace

        //==================================================================
        // Executor
        //==================================================================
        Material *RenderSystem::meshMaterial(const ECS::MeshComponent &mc, const EntityMeshBinding &binding,
                                             size_t slot, const GpuMesh &mesh) const
        {
            int32_t mi = mesh.material_index;
            if (slot < mc.material_overrides.size() && mc.material_overrides[slot] >= 0) mi = mc.material_overrides[slot];
            else if (slot < binding.material_overrides.size() && binding.material_overrides[slot] >= 0)
                mi = binding.material_overrides[slot];
            Material *material = scene_->material(mi);
            return material ? material : scene_->defaultMaterial();
        }

        PipelineKey RenderSystem::meshKey(const Material &m, ShadingMode mode, bool background, const TargetRef &target,
                                          bool compact, bool overdraw) const
        {
            PipelineKey key;
            if (m.shading == MaterialShading::SurfaceFx)
            {
                key.vertex_shader = "scene/surface_fx.vert";
                key.fragment_shader = overdraw ? "scene/overdraw_fx.frag" : "scene/surface_fx.frag";
                key.layout = &surface_fx_layout_->desc();
                key.vertex_layout = VertexLayoutKind::Mesh;
                key.cull = m.rhiCull();
                key.polygon = settings_.wireframe ? RHI::PolygonMode::Line : RHI::PolygonMode::Fill;
                key.blend = overdraw ? BlendPreset::Additive :
                    m.blend == MaterialBlend::Additive && m.fx.distortion <= 0.f ?
                    BlendPreset::Additive : BlendPreset::Alpha;
                key.depth_test = m.depth_test;
                key.depth_write = false;
                key.color_format = target.color_format;
                key.depth_format = target.depth_format;
                return key;
            }
            const bool physical = m.usesPhysicalLayout();
            if (m.usesSurfaceLayer())
            {
                key.vertex_shader = m.usesGraph() ? "scene/pbr_layer_graph.vert" : "scene/pbr_layer.vert";
                key.fragment_shader = overdraw
                    ? (m.usesGraph() ? "scene/overdraw_layer_graph.frag" : "scene/overdraw_layer.frag")
                    : (m.usesGraph() ? "scene/pbr_layer_graph.frag" : "scene/pbr_layer.frag");
                key.layout = &surface_layer_layout_->desc();
            }
            else
            {
                key.vertex_shader = m.usesGraph() ? "scene/pbr_graph.vert" : physical ? "scene/pbr_physical.vert" : "scene/pbr_mesh.vert";
                key.fragment_shader = overdraw
                    ? (m.usesGraph() ? "scene/overdraw_graph.frag" : physical ? "scene/overdraw_physical.frag" : "scene/overdraw_mesh.frag")
                    : (m.usesGraph() ? "scene/pbr_graph.frag" : physical ? "scene/pbr_physical.frag" : background ? "scene/pbr_transmission.frag" : m.opaqueFragment(mode, compact));
                key.layout = &(physical ? physical_layout_ : background ? transmission_layout_ : mesh_layout_)->desc();
            }
            key.vertex_layout = VertexLayoutKind::Mesh;
            key.cull = m.rhiCull();
            key.polygon = settings_.wireframe ? RHI::PolygonMode::Line : RHI::PolygonMode::Fill;
            key.depth_test = m.depth_test;
            key.depth_write = !overdraw && m.depth_write && !m.isTransparent(mode);
            const bool screen = m.usesSurfaceLayer() && (m.fx.distortion > 0.f || m.fx.depth_fade > 0.f);
            key.blend = overdraw ? BlendPreset::Additive
                        : !background && m.transmits(mode) ? BlendPreset::Premultiplied
                        : screen && (m.fx.distortion > 0.f || m.blend != MaterialBlend::Additive) ? BlendPreset::Alpha
                        : m.blend == MaterialBlend::Transparent ? BlendPreset::Alpha
                        : m.blend == MaterialBlend::Additive  ? BlendPreset::Additive
                                                              : BlendPreset::Opaque;
            key.color_format = target.color_format;
            key.depth_format = target.depth_format;
            return key;
        }

        PipelineKey RenderSystem::batchKey(const TargetRef &target, bool test, BlendPreset blend, bool overdraw) const
        {
            PipelineKey key;
            key.vertex_shader = "ui/batch.vert";
            key.fragment_shader = overdraw ? "scene/overdraw_batch.frag" : "ui/batch.frag";
            key.layout = &batch_layout_->desc();
            key.vertex_layout = VertexLayoutKind::Batch;
            key.cull = RHI::CullMode::None;
            key.depth_test = test;
            key.depth_write = false;
            key.blend = overdraw ? BlendPreset::Additive : blend;
            key.color_format = target.color_format;
            key.depth_format = target.depth_format;
            return key;
        }

        PipelineKey RenderSystem::particleKey(const TargetRef &target, bool test, BlendPreset blend, ParticleVariant v,
                                              bool overdraw)
        {
            auto key = batchKey(target, test && !v.soft, blend, overdraw);
            auto *layout = particleLayout(v);
            key.layout = layout ? &layout->desc() : nullptr;
            if (v.soft)
            {
                key.depth_format = RHI::PixelFormat::Undefined;
                key.fragment_shader = overdraw ? "scene/overdraw_soft.frag" : "scene/particle_soft.frag";
            }
            if (v.mesh)
            {
                key.vertex_shader = v.gpu ? "scene/particle_mesh_gpu.vert" : "scene/particle_mesh.vert";
                key.vertex_layout = VertexLayoutKind::Mesh;
            }
            else if (v.gpu)
            {
                key.vertex_shader = "scene/particle_billboard.vert";
                key.vertex_layout = VertexLayoutKind::Particle;
            }
            return key;
        }

        PipelineKey RenderSystem::shadowKey(const TargetRef &target, bool layer) const
        {
            PipelineKey key;
            key.vertex_shader = layer ? "scene/shadow_layer.vert" : "scene/shadow_depth.vert";
            key.fragment_shader = layer ? "scene/shadow_layer.frag" : "scene/shadow_depth.frag";
            key.layout = &(layer ? shadow_layer_layout_ : shadow_layout_)->desc();
            key.vertex_layout = VertexLayoutKind::MeshPositionOnly;
            key.cull = RHI::CullMode::Back;
            key.depth_test = true;
            key.depth_write = true;
            key.color_format = target.color_format;
            key.depth_format = target.depth_format;
            return key;
        }

        bool RenderSystem::previewMaterialNode(const MaterialPtr &material, int node, std::string &error)
        {
            auto &preview = node_preview_;
            preview.target.reset();
            if (!material || !material->usesGraph() || node <= 0)
            {
                error = "Enable the graph and connect a Surface output to preview a node.";
                return false;
            }
            if (preview.node != node || preview.source.lock() != material->graph())
            {
                auto graph = material->graph()->graph;
                graph.outputs = {0, node, 0, 0};
                auto program = compileMaterialGraph(graph, error);
                if (!program) return false;
                preview.source = material->graph();
                preview.node = node;
                preview.code = program->code;
                preview.code.outputs.x = -1.f; // black base after evaluating the original inputs
            }
            preview.target = material;
            error.clear();
            return true;
        }

        class FrameExecutor
        {
        public:
            using Segment = RenderSystem::ExecutorScratch::Segment;
            using PinState = RenderSystem::ExecutorScratch::GraphPinState;
            using Encoding = PinState::Encoding;
            static constexpr uint32_t kMaxPinsPerNode = 4;
            using TransparentEntry = RenderSystem::ExecutorScratch::TransparentEntry;

            FrameExecutor(RenderSystem &rs, RHI::RHICommandBuffer *cmd, ECS::World *world, float dt, const TargetRef &present,
                          uint64_t serial)
                : rs_(rs), cmd_(cmd), world_(world), dt_(dt), present_(present), serial_(serial)
            {
                preview_ = rs_.node_preview_.target.lock();
                rs_.node_preview_.target.reset();
                if (preview_ && preview_->graph() != rs_.node_preview_.source.lock()) preview_.reset();
                view_opaque_.clear();
                view_transparent_.clear();
                vertices_.clear();
                indices_.clear();
                segments_.clear();
                transparent_entries_.clear();
            }

            //--------------------------------------------------------------
            // Targets
            //--------------------------------------------------------------
            TargetRef resolve(const RenderTargetId &id) const
            {
                switch (id.kind)
                {
                case RenderTargetId::Kind::Camera: return rs_.hdr_target_ ? rs_.hdr_target_->target() : TargetRef();
                case RenderTargetId::Kind::Backbuffer: return graph_backbuffer_ ? *graph_backbuffer_ : present_;
                case RenderTargetId::Kind::Texture: return id.texture && id.texture->valid() ? id.texture->target() : TargetRef();
                }
                return TargetRef();
            }

            void setTarget(const TargetRef &t)
            {
                if (has_target_ && t == target_) return;
                flushBatch();
                endPass();
                target_ = t;
                has_target_ = t.valid();
                custom_viewport_ = false;
                custom_scissor_ = false;
                // swapchain contents are undefined until the first pass of the frame
                pending_clear_ = (t == present_ && !present_rendered_);
                if (following_main_) setMainView(); // keep the aspect right
            }

            void clearTarget(bool color, const Math::Color &c, bool depth, float d, RHI::ShadingRateResult *rate = nullptr)
            {
                if (!has_target_ || (!color && !depth)) return;
                flushBatch();
                endPass();
                pending_clear_ = true;
                clear_color_ = color ? c : Math::Color(0, 0, 0, 1);
                clear_depth_ = d;
                ensurePass(rate);
            }

            void resetBoundState()
            {
                bound_pipeline_ = nullptr;
                bound_vb_ = nullptr;
                bound_vb_offset_ = ~0ull;
                bound_ib_ = nullptr;
                bound_ib_offset_ = ~0ull;
            }

            void bindPipelineCached(RHI::RHIPipeline *p)
            {
                if (bound_pipeline_ != p)
                {
                    cmd_->bindPipeline(p);
                    bound_pipeline_ = p;
                }
            }

            void bindVertexBufferCached(RHI::RHIBuffer *vb, uint64_t offset)
            {
                if (bound_vb_ != vb || bound_vb_offset_ != offset)
                {
                    cmd_->bindVertexBuffer(vb, offset);
                    bound_vb_ = vb;
                    bound_vb_offset_ = offset;
                }
            }

            void bindIndexBufferCached(RHI::RHIBuffer *ib, RHI::IndexType type, uint64_t offset)
            {
                if (bound_ib_ != ib || bound_ib_type_ != type || bound_ib_offset_ != offset)
                {
                    cmd_->bindIndexBuffer(ib, type, offset);
                    bound_ib_ = ib;
                    bound_ib_type_ = type;
                    bound_ib_offset_ = offset;
                }
            }

            void ensurePass(RHI::ShadingRateResult *rate = nullptr)
            {
                if (pass_open_ || !has_target_) return;
                RHI::RenderPassBeginInfo bi;
                bi.variable_rate = rate;
                bi.clear_count = 2;
                bi.clears[0].color[0] = clear_color_.r;
                bi.clears[0].color[1] = clear_color_.g;
                bi.clears[0].color[2] = clear_color_.b;
                bi.clears[0].color[3] = clear_color_.a;
                bi.clears[1].depth = clear_depth_;
                bi.clears[1].stencil = 0;
                if (inspecting_ || Profile::current)
                {
                    const auto *graph = rs_.fg_.get();
                    const auto *graph_name = graph ? graph->executingName() : nullptr;
                    pass_name_ = buffer_name_ ? *buffer_name_ : graph_name ? *graph_name :
                        target_ == present_ ? "Present" : target_.color ? target_.color->name() : "Scene";
                    pass_node_ = graph ? graph->executingNode() : 0;
                    if (Profile::current) Profile::current->beginPass(pass_name_, pass_node_);
                }
                cmd_->beginRenderPass(pending_clear_ ? target_.pass_clear : target_.pass_load, target_.framebuffer, bi);
                pass_open_ = true;
                pending_clear_ = false;
                if (target_ == present_) present_rendered_ = true;
                ++rs_.stats_.passes;
                resetBoundState();
                applyViewport();
            }

            void endPass()
            {
                if (!pass_open_) return;
                flushBatch();
                cmd_->endRenderPass();
                if (Profile::current) Profile::current->endPass();
                pass_open_ = false;
                if (inspecting_)
                {
                    const bool shadow = rs_.shadow_rt_ && target_ == rs_.shadow_rt_->target();
                    const bool ao = pass_name_.compare(0, 5, "ssao_") == 0 || pass_name_ == "ssao";
                    auto display = shadow || ao ? PassDisplay::Red : target_.hdr ? PassDisplay::Hdr : PassDisplay::Color;
                    if (pass_node_ && rs_.settings_.use_pipeline_graph)
                    {
                        const auto &pins = rs_.exec_scratch_.pg_pins;
                        const int32_t index = rs_.pipeline_graph_.compiledIndex(pass_node_);
                        const size_t slot = size_t(index) * kMaxPinsPerNode;
                        if (index >= 0 && slot < pins.size() && pins[slot].tex == target_.color)
                        {
                            if (pins[slot].encoding == Encoding::Linear) display = PassDisplay::Linear;
                            if (pins[slot].encoding == Encoding::Display) display = PassDisplay::Color;
                        }
                    }
                    captureAttachment(target_.color, display, target_.row0_top);
                    if (target_.depth && (!rs_.shadow_rt_ || target_ != rs_.shadow_rt_->target()))
                        captureAttachment(target_.depth, PassDisplay::Depth, target_.row0_top);
                }
                resetBoundState();
            }

            // Copy before a pooled target can be reused. Record directly to avoid
            // changing the executing camera, viewport, command stream or graph lifetime.
            void captureAttachment(RHI::RHITexture *src, PassDisplay display, bool row0_top)
            {
                if (!src) return;
                const uint32_t limit = int(preview_count_) == rs_.expanded_preview_ ? 768u : 224u;
                const float scale = std::min(1.f, float(limit) / std::max(src->width(), src->height()));
                const uint32_t w = std::max(1u, uint32_t(scale * src->width()));
                const uint32_t h = std::max(1u, uint32_t(scale * src->height()));
                if (preview_count_ == rs_.pass_previews_.size()) rs_.pass_previews_.emplace_back();
                PassPreview &item = rs_.pass_previews_[preview_count_++];
                item.pass = pass_name_;
                item.attachment = src->name();
                item.width = src->width();
                item.height = src->height();
                item.node = pass_node_;
                item.depth = display == PassDisplay::Depth;
                if (!item.thumbnail || item.thumbnail->width() != w || item.thumbnail->height() != h)
                    item.thumbnail = rs_.createRenderTexture("pass.preview", w, h, false, false);
                if (!item.thumbnail || !item.thumbnail->valid()) return;

                auto *layout = rs_.fg_nearest_layout_; // Every inspector read uses nearest-only sampling.
                auto *set = rs_.fgSingleSet(layout, src, true);
                PipelineKey key;
                key.vertex_shader = "common/fullscreen.vert";
                key.fragment_shader = "post/pass_preview.frag";
                key.layout = &layout->desc();
                key.vertex_layout = VertexLayoutKind::Fullscreen;
                key.cull = RHI::CullMode::None;
                key.depth_test = key.depth_write = false;
                const TargetRef &dst = item.thumbnail->target();
                key.color_format = dst.color_format;
                key.depth_format = dst.depth_format;
                auto *pipe = rs_.pipelines_.get(key, "pass.preview");
                if (!set || !pipe) return;
                Profile::Scope timing(GS_PROFILE_SITE(Preview), uint64_t(w) * h);
                FgParamsUBO u{};
                u.inv_projection = GpuMat4::from(view_.projection.inversed());
                u.p0.z = view_.near_plane;
                u.p0.w = view_.far_plane;
                u.p1.x = float(display);
                u.p2.z = rs_.settings_.exposure;
                u.p2.w = graph_gamma_;
                u.p3.x = graph_srgb_ ? 1.f : 0.f;
                u.p3.y = row0_top ? 1 : 0;
                u.p3.w = rs_.device_->info().clip_depth_zero_to_one ? 1 : 0;
                const uint32_t offset = rs_.frames_.pushUniform(u);
                const auto previous = src->currentLayout();
                RHI::TextureBarrier barrier;
                barrier.texture = src;
                barrier.old_layout = previous;
                barrier.new_layout = RHI::TextureLayout::ShaderReadOnlyOptimal;
                const bool transition = previous != barrier.new_layout && previous != RHI::TextureLayout::Undefined;
                if (transition) cmd_->pipelineBarrier(&barrier, 1);
                RHI::RenderPassBeginInfo begin{};
                begin.clear_count = 1;
                if (Profile::current) Profile::current->beginPass("Preview / " + pass_name_, pass_node_, true);
                cmd_->beginRenderPass(dst.pass_clear, dst.framebuffer, begin);
                cmd_->setViewport({0, 0, float(w), float(h), 0, 1});
                cmd_->setScissor({0, 0, w, h});
                cmd_->bindPipeline(pipe);
                cmd_->bindVertexBuffer(rs_.quad_vb_, 0);
                cmd_->bindDescriptorSets(pipe, &set, 1, &offset, 1);
                cmd_->draw(6, 0, 1, 0);
                cmd_->endRenderPass();
                if (Profile::current) Profile::current->endPass();
                if (transition)
                {
                    std::swap(barrier.old_layout, barrier.new_layout);
                    cmd_->pipelineBarrier(&barrier, 1);
                }
            }

            // Screen space viewport rectangle (top-left origin).
            void viewportRect(float &x, float &y, float &w, float &h) const
            {
                if (custom_viewport_)
                {
                    x = vp_[0]; y = vp_[1]; w = vp_[2]; h = vp_[3];
                }
                else
                {
                    x = 0.0f; y = 0.0f; w = (float)target_.width; h = (float)target_.height;
                }
            }

            // Only the final drawable uses the mobile canvas. User render
            // textures and the 3D projection stay in attachment pixels.
            Math::Vec2 canvasScale() const
            {
#if defined(GENESIS_MOBILE)
                if (target_ == present_ && rs_.hasLogicalViewportOverride())
                    return {float(target_.width) / rs_.logicalWidth(), float(target_.height) / rs_.logicalHeight()};
#endif
                return {1.f, 1.f};
            }

            void applyViewport()
            {
                if (!pass_open_) return;
                float x, y, w, h;
                viewportRect(x, y, w, h);
                // Row space: y counts rows of the attachment.
                const float row_y = target_.row0_top ? y : (float)target_.height - y - h;
                cmd_->setViewport(RHI::Viewport{x, row_y, w, h, 0.0f, 1.0f});
                float cx0 = x, cy0 = y, cw = w, ch = h;
                if (custom_scissor_)
                {
                    cx0 = std::clamp(scissor_[0], 0.0f, (float)target_.width);
                    cy0 = std::clamp(scissor_[1], 0.0f, (float)target_.height);
                    const float cx1 = std::clamp(scissor_[0] + scissor_[2], cx0, (float)target_.width);
                    const float cy1 = std::clamp(scissor_[1] + scissor_[3], cy0, (float)target_.height);
                    cw = std::max(1.0f, cx1 - cx0);
                    ch = std::max(1.0f, cy1 - cy0);
                }
                const float sc_row_y = target_.row0_top ? cy0 : (float)target_.height - cy0 - ch;
                const int32_t sx = std::max(0, (int32_t)std::floor(cx0));
                const int32_t sy = std::max(0, (int32_t)std::floor(sc_row_y));
                cmd_->setScissor(RHI::Rect2D{sx, sy, (uint32_t)std::max(1.0f, std::ceil(cw)),
                                             (uint32_t)std::max(1.0f, std::ceil(ch))});
            }

            void setViewport(float x, float y, float w, float h)
            {
                flushBatch();
                custom_viewport_ = true;
                custom_scissor_ = false;
                vp_[0] = x; vp_[1] = y; vp_[2] = std::max(1.0f, w); vp_[3] = std::max(1.0f, h);
                applyViewport();
                if (following_main_) setMainView();
            }

            void resetViewport()
            {
                flushBatch();
                custom_viewport_ = false;
                custom_scissor_ = false;
                applyViewport();
                if (following_main_) setMainView();
            }

            void setScissor(float x, float y, float w, float h)
            {
                flushBatch();
                custom_scissor_ = true;
                scissor_[0] = x;
                scissor_[1] = y;
                scissor_[2] = std::max(0.0f, w);
                scissor_[3] = std::max(0.0f, h);
                applyViewport();
            }

            void resetScissor()
            {
                flushBatch();
                custom_scissor_ = false;
                applyViewport();
            }

            //--------------------------------------------------------------
            // Views
            //--------------------------------------------------------------
            float targetAspect() const
            {
                float x, y, w, h;
                viewportRect(x, y, w, h);
                return h > 0.0f ? w / h : 1.0f;
            }

            uint32_t pushView(const CameraState &c)
            {
                PerFrameUBO ubo;
                fillPerFrame(ubo, c, target_.width, target_.height, rs_.time_, dt_, rs_.stats_.frame_index, rs_.settings_.exposure);
                return rs_.frames_.pushUniform(ubo);
            }

            void setView(const CameraState &c, bool main)
            {
                flushBatch();
                view_ = c;
                view_offset_ = pushView(view_);
                following_main_ = main;
                items_valid_ = false;
            }

            void setMainView()
            {
                CameraState c = rs_.camera_;
                c.depth_zero_to_one = rs_.device_->info().clip_depth_zero_to_one;
                if (!c.orthographic || c.aspect <= 0.0f) c.aspect = targetAspect();
                if (main_aspect_override_ > 0.0f) c.aspect = main_aspect_override_;
                c.update();
                if (taa_active_ && target_.hdr && target_.depth)
                {
                    Math::Vec2 jit(0.0f);
                    c.projection = applyProjectionJitter(c.projection, rs_.taa_sample_index_,
                                                         target_.width, target_.height, jit);
                    c.view_projection = c.projection * c.view;
                    c.inv_view_projection = c.view_projection.inversed();
                }
                setView(c, true);
            }

            void setLookAt(const Math::Vec3 &eye, const Math::Vec3 &target, float fov, float near_plane, float far_plane)
            {
                CameraState c;
                c.depth_zero_to_one = rs_.device_->info().clip_depth_zero_to_one;
                c.lookAt(eye, target);
                c.fov_degrees = fov;
                c.near_plane = near_plane;
                c.far_plane = far_plane;
                c.aspect = targetAspect();
                c.update();
                setView(c, false);
            }

            CameraState viewFromMatrices(const Math::Mat4 &view, const Math::Mat4 &proj) const
            {
                CameraState c;
                c.depth_zero_to_one = rs_.device_->info().clip_depth_zero_to_one;
                c.view = view;
                c.projection = proj;
                c.orthographic = proj.m[15] != 0.f;
                c.view_projection = proj * view;
                c.inv_view_projection = c.view_projection.inversed();
                c.inv_view = view.inversed();
                c.position = c.inv_view.translation();
                c.forward = Math::normalize(-c.inv_view.zAxis());
                c.up = Math::normalize(c.inv_view.yAxis());
                c.right = Math::normalize(c.inv_view.xAxis());
                return c;
            }

            void setCameraEntity(ECS::Entity e)
            {
                if (!world_) return;
                ECS::CameraComponent *cam = world_->getComponent<ECS::CameraComponent>(e);
                ECS::TransformComponent *t = world_->getComponent<ECS::TransformComponent>(e);
                if (!cam || !t) return;
                CameraState c;
                c.depth_zero_to_one = rs_.device_->info().clip_depth_zero_to_one;
                c.updateFromTransform(t->world_matrix);
                c.fov_degrees = cam->fov_degrees;
                c.near_plane = cam->near_plane;
                c.far_plane = cam->far_plane;
                c.orthographic = cam->orthographic;
                c.ortho_size = cam->ortho_size;
                c.aspect = cam->aspect_override > 0.0f ? cam->aspect_override : targetAspect();
                c.update();
                setView(c, false);
            }

            //--------------------------------------------------------------
            // Frame shared uniforms
            //--------------------------------------------------------------
            bool uploadSharedUniforms(const GraphNode *scene_node = nullptr, const CameraState *editor = nullptr,
                                      uint32_t editor_w = 0, uint32_t editor_h = 0)
            {
                scene_set_ = rs_.scene_set_;
                LightsUBO lights;
                std::memset(&lights, 0, sizeof(lights));
                const RenderSettings &s = rs_.settings_;
                lights.ambient_color = GpuVec4(s.ambient_color.r, s.ambient_color.g, s.ambient_color.b, s.ambient_intensity);
                std::vector<GpuLight> dir_lights;
                std::vector<GpuLight> local_lights;
                Math::Vec3 sun_dir;
                bool has_sun = false;
                if (world_)
                {
                    world_->each<ECS::LightComponent>([&](ECS::Entity e, ECS::LightComponent &light)
                    {
                        if (!light.active) return;
                        ECS::TransformComponent *t = world_->getComponent<ECS::TransformComponent>(e);
                        Math::Mat4 wm = t ? t->world_matrix : Math::Mat4::identity();
                        GpuLight g{};
                        Math::Vec3 position = wm.translation();
                        Math::Vec3 direction = -wm.zAxis();
                        if (Math::lengthSquared(direction) < 1e-8f) direction = Math::Vec3(0, -1, 0);
                        direction = Math::normalize(direction);
                        g.position_range = GpuVec4(position.x, position.y, position.z, light.range);
                        g.direction_cone = GpuVec4(direction.x, direction.y, direction.z, 0.0f);
                        g.color_intensity = GpuVec4(light.color.r, light.color.g, light.color.b, light.intensity);
                        g.type_params = GpuVec4((float)light.type, std::cos(Math::toRadians(light.spot_inner_degrees)),
                                                std::cos(Math::toRadians(light.spot_outer_degrees)), 1.0f);
                        if ((int)light.type == 0)
                        {
                            if (!has_sun) { sun_dir = direction; has_sun = true; }
                            dir_lights.push_back(g);
                        }
                        else
                        {
                            local_lights.push_back(g);
                        }
                    });
                }
                uint32_t count = 0;
                uint32_t dir_count = 0;
                for (const GpuLight &g : dir_lights)
                {
                    if (count >= kMaxLights) break;
                    lights.lights[count++] = g;
                    ++dir_count;
                }
                uint32_t local_count = 0;
                for (const GpuLight &g : local_lights)
                {
                    if (count >= kMaxLights) break;
                    lights.lights[count++] = g;
                    ++local_count;
                }
                rs_.stats_.active_lights = count;
                rs_.stats_.fp_local_lights = local_count;

                const CameraState &active_cam = editor ? *editor : unjittered_main_view_;
                const uint32_t vp_w = editor ? std::max(1u, editor_w)
                                             : (rs_.hdr_target_ ? rs_.hdr_target_->width() : std::max(1u, s.hdr_width));
                const uint32_t vp_h = editor ? std::max(1u, editor_h)
                                             : (rs_.hdr_target_ ? rs_.hdr_target_->height() : std::max(1u, s.hdr_height));

                bool fp_ready = false;
                uint32_t fp_grid_w = 0, fp_grid_h = 0;
                if (s.forward_plus_enabled && local_count > 0)
                {
                    rs_.fp_culler_.cull(active_cam.view, active_cam.projection,
                                        active_cam.near_plane, active_cam.far_plane,
                                        vp_w, vp_h, s.forward_plus_tile_size,
                                        lights.lights, count);
                    const ForwardPlusStats &fpst = rs_.fp_culler_.stats();
                    fp_grid_w = rs_.fp_culler_.gridTextureWidth();
                    fp_grid_h = rs_.fp_culler_.gridTextureHeight();
                    lights.fp_grid_params = GpuVec4((float)fpst.tile_size, (float)fpst.tiles_x,
                                                    (float)fpst.tiles_y, (float)kForwardPlusMaxLightsPerTile);
                    rs_.stats_.fp_tiles_x = fpst.tiles_x;
                    rs_.stats_.fp_tiles_y = fpst.tiles_y;
                    rs_.stats_.fp_max_lights_per_tile = fpst.max_lights_per_tile;
                    rs_.stats_.fp_avg_lights_per_tile = fpst.avg_lights_per_tile;
                }
                else
                {
                    lights.fp_grid_params = GpuVec4((float)std::clamp(s.forward_plus_tile_size, 8u, 64u),
                                                    0.0f, 0.0f, (float)kForwardPlusMaxLightsPerTile);
                    rs_.stats_.fp_tiles_x = 0;
                    rs_.stats_.fp_tiles_y = 0;
                    rs_.stats_.fp_max_lights_per_tile = 0;
                    rs_.stats_.fp_avg_lights_per_tile = 0.0f;
                }

                // ---- dynamic directional shadow & ScenePass overrides ----
                bool want_shadow = s.shadows_enabled && (!s.framegraph || s.fg_shadows);
                float sh_bias = s.shadow_bias;
                float sh_normal_bias = s.shadow_normal_bias;
                float sh_pcf = s.shadow_pcf_radius;
                float sh_strength = s.shadow_strength;
                uint32_t sh_cascades = std::clamp(s.shadow_cascades, 1u, kMaxShadowCascades);
                float eff_env_intensity = s.env_intensity;
                bool eff_use_ibl = s.use_ibl;
                if (s.use_pipeline_graph)
                {
                    if (rs_.pipeline_graph_.isDirty()) rs_.pipeline_graph_.compile();
                    want_shadow = false;
                    for (uint32_t nid : rs_.pipeline_graph_.compiledOrder())
                    {
                        const GraphNode *gn = rs_.pipeline_graph_.findNode(nid);
                        if (gn && (!scene_node || gn == scene_node) && gn->live && gn->kind == GraphNodeKind::ScenePass)
                        {
                            eff_env_intensity = s.env_intensity * std::max(0.0f, gn->params.y);
                            eff_use_ibl = s.use_ibl && (gn->params.z >= 0.5f);
                            const GraphLink *in0 = rs_.pipeline_graph_.findInputLink(gn->id, 0);
                            if (in0)
                            {
                                const GraphNode *shd = rs_.pipeline_graph_.findNode(in0->from_node);
                                if (shd && shd->live && shd->kind == GraphNodeKind::DirectionalShadow)
                                {
                                    want_shadow = true;
                                    sh_strength = shd->params.x;
                                    sh_pcf = shd->params.y;
                                    sh_bias = shd->params.z * 0.001f;
                                    sh_normal_bias = shd->params.w;
                                    if (shd->mode >= 1 && shd->mode <= 4) sh_cascades = (uint32_t)shd->mode;
                                }
                            }
                        }
                    }
                }
                // Graph nodes may override scene values. Apply device budgets last.
                sh_cascades = std::min(sh_cascades, rs_.stats_.quality.limits.cascades);
                bool shadow_ready = !editor || rs_.ensureEditorSceneSet(want_shadow && has_sun, fp_grid_w, fp_grid_h);
                if (editor && shadow_ready) scene_set_ = rs_.editor_scene_set_;
                if (fp_grid_w > 0 && fp_grid_h > 0)
                {
                    fp_ready = rs_.uploadLightGrid(editor != nullptr, fp_grid_w, fp_grid_h, rs_.fp_culler_.rgbaData());
                    if (!editor) scene_set_ = rs_.scene_set_;
                    else if (rs_.editor_scene_set_) scene_set_ = rs_.editor_scene_set_;
                }
                lights.light_count_params = GpuVec4((float)count, (float)dir_count,
                                                    fp_ready ? 1.0f : 0.0f,
                                                    s.forward_plus_debug_heatmap ? 1.0f : 0.0f);
                if (!editor) rs_.shadow_active_ = false;
                rs_.stats_.shadow_atlas = rs_.stats_.shadow_cascades = 0;
                if (want_shadow)
                {
                    if (!editor)
                    {
                        rs_.ensureShadowMap();
                        scene_set_ = rs_.scene_set_;
                    }
                    const auto &map = editor ? rs_.editor_shadow_rt_ : rs_.shadow_rt_;
                    if (has_sun && shadow_ready && map && map->valid())
                    {
                        const bool z01 = rs_.device_->info().clip_depth_zero_to_one;
                        const CascadeShadowData csm = computeCascadedShadows(
                            active_cam.position, active_cam.forward, active_cam.right, active_cam.up,
                            active_cam.fov_degrees, active_cam.aspect, active_cam.near_plane, active_cam.far_plane,
                            active_cam.orthographic, active_cam.ortho_size, sun_dir,
                            map->width(), sh_cascades, s.shadow_max_distance, s.shadow_cascade_lambda, z01);
                        if (editor)
                        {
                            prepareGpuDriven(view_opaque_, *editor, &csm, true);
                            shadow_ready = drawShadowMap(map->target(), csm, view_opaque_);
                        }
                        else
                        {
                            rs_.shadow_csm_ = csm;
                            rs_.shadow_active_ = true;
                        }
                        for (uint32_t c = 0; c < kMaxShadowCascades; ++c)
                            lights.shadow_matrices[c] = GpuMat4::from(csm.matrices[c]);
                        lights.shadow_splits = GpuVec4(csm.splits[0], csm.splits[1], csm.splits[2], csm.splits[3]);
                        lights.shadow_cascade_scales = GpuVec4(csm.texel_scales[0], csm.texel_scales[1],
                                                               csm.texel_scales[2], csm.texel_scales[3]);
                        const float texel = 1.0f / (float)map->width();
                        lights.shadow_params =
                            GpuVec4(shadow_ready ? 1.0f : 0.0f, texel, sh_bias, sh_normal_bias);
                        lights.shadow_options =
                            GpuVec4(sh_pcf, sh_strength, (float)csm.cascade_count,
                                    s.shadow_debug_cascades ? 1.0f : 0.0f);
                        rs_.stats_.shadow_atlas = shadow_ready ? map->width() : 0u;
                        rs_.stats_.shadow_cascades = shadow_ready ? csm.cascade_count : 0u;
                    }
                }
                if (main_lights_)
                {
                    main_lights_ = false;
                    if (dir_count)
                    {
                        sun_color_ = lights.lights[0].color_intensity;
                        sun_ = GpuVec4::from(-sun_dir,sun_color_.w);
                    }
                    if (rs_.volume_)
                    {
                        GS_ZONE_N("Atmosphere/probe tracing");
                        const auto budget = std::min(s.probe_budget, rs_.stats_.quality.limits.probes_per_frame);
                        rs_.volume_->update(lights.lights, count, budget, rs_.stats_.atmosphere);
                    }
                }
                lights_offset_ = rs_.frames_.pushUniform(lights);
                if (editor && !gpu_prepared_for_editor_)
                    prepareGpuDriven(view_opaque_, *editor, nullptr, true);

                EnvironmentUBO env;
                const float rotation = Math::toRadians(s.env_rotation_degrees);
                env.env_params = GpuVec4(eff_env_intensity, std::cos(rotation), std::sin(rotation), s.show_skybox ? 1.0f : 0.0f);
                // ibl_params.z selects the sky / IBL source for skybox.frag
                // and pbr_mesh.frag: 0 procedural, 1 equirect, 2 baked cube.
                const float source_mode = rs_.ibl_ready_ ? 2.0f : (float)s.sky_mode;
                env.ibl_params = GpuVec4((eff_use_ibl && rs_.ibl_ready_) ? 1.0f : 0.0f,
                                         (float)rs_.prefilter_mip_levels_, source_mode, 0.0f);
                env.sky_tint = GpuVec4::from(s.sky_tint);
                env.ground_tint = GpuVec4::from(s.ground_tint);
                env_offset_ = rs_.frames_.pushUniform(env);
                return shadow_ready;
            }

            //--------------------------------------------------------------
            // Scene items
            //--------------------------------------------------------------
            void gather(const CameraState &cam, std::vector<RenderItem> &opaque, std::vector<RenderItem> &transparent,
                        bool count_stats)
            {
                opaque.clear();
                transparent.clear();
                if (!world_ || !rs_.scene_) return;
                const bool cull = rs_.settings_.frustum_culling;
                const bool defer_opaque_cull =
                    (rs_.settings_.mesh_shader_enabled && rs_.meshlet_.ready()) ||
                    (rs_.settings_.gpu_driven_enabled && rs_.gpu_driven_.ready());
                Math::Frustum frustum = Math::Frustum::fromViewProjection(cam.view_projection);
                uint32_t culled = 0;
                world_->each<ECS::MeshComponent>([&](ECS::Entity e, ECS::MeshComponent &mc)
                {
                    if (!mc.visible || !mc.model) return;
                    auto bit = rs_.bindings_.find(e.id);
                    if (bit == rs_.bindings_.end() || bit->second.entity.generation != e.generation) return;
                    appendEntityItems(e, mc, bit->second, cam, cull ? &frustum : nullptr, defer_opaque_cull,
                                      opaque, transparent, culled);
                });
                rs_.terrain_.gather(cam, cull ? &frustum : nullptr, opaque, culled);
                if (count_stats)
                {
                    rs_.stats_.vegetation_instances = rs_.terrain_.trees;
                    rs_.stats_.vegetation_far = rs_.terrain_.far_trees;
                }
                sortQueues(opaque, transparent);
                if (count_stats)
                {
                    rs_.stats_.culled_items = culled;
                    rs_.stats_.opaque_items = (uint32_t)opaque.size();
                    rs_.stats_.transparent_items = (uint32_t)transparent.size();
                }
            }

            static void sortQueues(std::vector<RenderItem> &opaque, std::vector<RenderItem> &transparent)
            {
                std::sort(opaque.begin(), opaque.end(), [](const RenderItem &a, const RenderItem &b)
                {
                    if (a.depth != b.depth) return a.depth < b.depth;
                    if (a.material != b.material) return a.material < b.material;
                    return a.mesh < b.mesh;
                });
                std::sort(transparent.begin(), transparent.end(), [](const RenderItem &a, const RenderItem &b)
                {
                    if (a.depth != b.depth) return a.depth > b.depth;
                    return a.pick_id < b.pick_id;
                });
            }

            // Most passes share one gather and GPU culling plan. Only inherited
            // transmission can cross queues between lit and unlit passes. Reuse
            // skinned vertex slices and the common opaque GPU batches.
            void setPassShading(ShadingMode mode)
            {
                if (shading_ != mode)
                {
                    shading_ = mode;
                    serial_ = ++rs_.exec_serial_;
                    items_valid_ = false;
                }
                alternate_ = has_switchable_items_ && ((mode == ShadingMode::Unlit) != (gather_shading_ == ShadingMode::Unlit));
            }
            void prepareAlternate()
            {
                if (alternate_ready_) return;
                auto &opaque = rs_.exec_scratch_.alternate_opaque;
                auto &transparent = rs_.exec_scratch_.alternate_transparent;
                opaque.clear();
                transparent.clear();
                // Both GPU paths exclude potentially transmissive materials
                // from batching. Only repartition their ordinary draw fallback.
                const auto &base = useMeshletPath() && !meshlet_prepared_.empty() ? meshlet_fallback_ :
                    gpu_main_view_.valid && gpu_plan_.hasBatches() ? gpu_plan_.fallback_items : rs_.opaque_items_;
                auto partition = [&](const std::vector<RenderItem> &items) {
                    for (const auto &item : items)
                        (item.material && item.material->isTransparent(shading_) ? transparent : opaque).push_back(item);
                };
                partition(base);
                partition(rs_.transparent_items_);
                sortQueues(opaque, transparent);
                alternate_ready_ = true;
            }
            const std::vector<RenderItem> &mainOpaque()
            {
                if (alternate_) prepareAlternate();
                return alternate_ ? rs_.exec_scratch_.alternate_opaque : rs_.opaque_items_;
            }
            const std::vector<RenderItem> &mainTransparent()
            {
                if (alternate_) prepareAlternate();
                return alternate_ ? rs_.exec_scratch_.alternate_transparent : rs_.transparent_items_;
            }

            void appendEntityItems(ECS::Entity e, const ECS::MeshComponent &mc, const RenderSystem::EntityMeshBinding &binding,
                                   const CameraState &cam, const Math::Frustum *frustum, bool defer_opaque_cull,
                                   std::vector<RenderItem> &opaque, std::vector<RenderItem> &transparent, uint32_t &culled)
            {
                ECS::TransformComponent *t = world_->getComponent<ECS::TransformComponent>(e);
                const Math::Mat4 model = t ? t->world_matrix : Math::Mat4::identity();
                const std::vector<ModelData::PlacedMesh> &placed = mc.model->flattenedNodes();
                for (const ModelData::PlacedMesh &pm : placed)
                {
                    if (!mc.mesh_indices.empty() &&
                        std::find(mc.mesh_indices.begin(), mc.mesh_indices.end(), pm.mesh_index) == mc.mesh_indices.end())
                        continue;
                    if (pm.mesh_index < 0 || (size_t)pm.mesh_index >= binding.mesh_indices.size()) continue;
                    GpuMesh *gpu = rs_.scene_->mesh(binding.mesh_indices[pm.mesh_index]);
                    if (!gpu) continue;
                    const size_t slot = (size_t)pm.mesh_index;
                    Material *material = rs_.meshMaterial(mc, binding, slot, *gpu);

                    RenderItem item;
                    item.mesh = gpu;
                    item.material = material;
                    item.model = model * pm.transform;
                    item.world_bounds = gpu->bounds.transformed(item.model);
                    if (mc.model && pm.mesh_index >= 0 && (size_t)pm.mesh_index < mc.model->meshes.size())
                        item.cpu_mesh = &mc.model->meshes[(size_t)pm.mesh_index];

                    const ECS::SkeletonComponent *skeleton = world_->getComponent<ECS::SkeletonComponent>(e);
                    if (skeleton && skeleton->initialized && skeleton->model == mc.model && pm.node_index >= 0 &&
                        (size_t)pm.node_index < skeleton->global_poses.size())
                    {
                        const ECS::SkinnedMeshData *skinned = skeleton->findMesh(pm.node_index, pm.mesh_index);
                        if (skinned)
                        {
                            // glTF skinning already includes every joint's node
                            // transform.  Applying the mesh node again would
                            // translate/rotate the character twice.
                            // A morph-only stream remains local to its mesh node.
                            item.model = skinned->skinned ? model : model * skeleton->global_poses[pm.node_index];
                            item.vertex_buffer_override = rs_.skinning_.output(*skinned);
                            if (!item.vertex_buffer_override)
                            {
                                item.cpu_vertices = skinned->vertices.data();
                                item.cpu_vertex_count = skinned->vertices.size();
                            }
                            item.world_bounds = skinned->bounds.transformed(item.model);
                        }
                        else
                        {
                            item.model = model * skeleton->global_poses[(size_t)pm.node_index];
                            item.world_bounds = gpu->bounds.transformed(item.model);
                        }
                    }
                    if (!item.vertex_buffer_override && slot < binding.animated_vertex_buffers.size() && binding.animated_vertex_buffers[slot])
                        item.vertex_buffer_override = binding.animated_vertex_buffers[slot];

                    item.normal_matrix = item.model.normalMatrix();
                    item.pick_id = mc.pick_id;
                    item.entity = e;
                    item.depth = Math::length(cam.position - item.world_bounds.center());
                    const bool is_transparent = material->isTransparent(shading_);
                    const bool switchable = material->transmission > 0.f && material->shading == MaterialShading::Default &&
                        material->blend != MaterialBlend::Transparent && material->transmits();
                    if (switchable && &opaque == &rs_.opaque_items_) has_switchable_items_ = true;
                    // Include off-camera bounce sources before raster frustum culling.
                    if (collect_probes_ && !is_transparent && item.cpu_mesh)
                    {
                        if (item.cpu_vertices || item.vertex_buffer_override) ++rs_.stats_.atmosphere.skipped;
                        else
                        {
                            const auto &c = material->base_color, &em = material->emissive;
                            rs_.volume_->add(std::shared_ptr<const MeshData>(mc.model,item.cpu_mesh),item.model,
                                Math::Vec3(c.r,c.g,c.b)*(1.f-material->metallic),
                                Math::Vec3(em.r,em.g,em.b)*material->emissive_strength);
                        }
                    }
                    if (frustum && item.world_bounds.valid && (is_transparent || switchable || !defer_opaque_cull) &&
                        !frustum->intersectsAABB(item.world_bounds))
                    {
                        ++culled;
                        continue;
                    }
                    // Upload visible CPU-skinned vertices once per gather so
                    // shadow and main scene passes share one transient buffer slice.
                    if (item.cpu_vertices && item.cpu_vertex_count)
                    {
                        TransientAllocation dynamic = rs_.frames_.uploadVertices(
                            item.cpu_vertices, item.cpu_vertex_count * sizeof(Vertex));
                        if (dynamic.valid())
                        {
                            item.vertex_buffer_override = dynamic.buffer;
                            item.vertex_buffer_offset = dynamic.offset;
                            item.cpu_vertices = nullptr;
                            item.cpu_vertex_count = 0;
                        }
                    }
                    if (is_transparent) transparent.push_back(item);
                    else opaque.push_back(item);
                }
            }

            //--------------------------------------------------------------
            // P1-5: GPU Driven indirect batching & compute frustum culling
            //--------------------------------------------------------------
            bool useGpuDriven() const
            {
                return rs_.settings_.gpu_driven_enabled && rs_.gpu_driven_.ready();
            }

            bool useMeshletPath() const
            {
                return rs_.settings_.mesh_shader_enabled && rs_.meshlet_.ready();
            }

            void prepareGpuDriven(const std::vector<RenderItem> &opaque_items, const CameraState &cam,
                                  const CascadeShadowData *csm, bool update_stats)
            {
                endPass();
                meshlet_prepared_.clear();
                meshlet_fallback_.clear();
                gpu_main_view_ = GpuCullViewResult{};
                for (uint32_t c = 0; c < kMaxShadowCascades; ++c) gpu_shadow_views_[c] = GpuCullViewResult{};
                if (!rs_.settings_.gpu_cull_freeze_camera) rs_.gpu_cull_frozen_valid_ = false;
                if (!rs_.settings_.meshlet_freeze_cull) rs_.meshlet_frozen_valid_ = false;

                if (useMeshletPath())
                {
                    Math::Frustum cull_frustum = Math::Frustum::fromViewProjection(cam.view_projection);
                    Math::Vec3 cull_pos = cam.position;
                    if (rs_.settings_.meshlet_freeze_cull)
                    {
                        if (!rs_.meshlet_frozen_valid_)
                        {
                            rs_.meshlet_frozen_vp_ = cam.view_projection;
                            rs_.meshlet_frozen_inv_vp_ = cam.inv_view_projection;
                            rs_.meshlet_frozen_pos_ = cam.position;
                            rs_.meshlet_frozen_z01_ = cam.depth_zero_to_one;
                            rs_.meshlet_frozen_valid_ = true;
                        }
                        cull_frustum = Math::Frustum::fromViewProjection(rs_.meshlet_frozen_vp_);
                        cull_pos = rs_.meshlet_frozen_pos_;
                    }
                    meshlet_cull_frustum_ = cull_frustum;
                    meshlet_cull_pos_ = cull_pos;

                    std::vector<const RenderItem *> eligible;
                    eligible.reserve(opaque_items.size());
                    for (const RenderItem &it : opaque_items)
                    {
                        if (MeshletRenderer::isEligible(it) && !samplesTarget(*it.material))
                            eligible.push_back(&it);
                        else
                            meshlet_fallback_.push_back(it);
                    }
                    MeshletFrameStats mst{};
                    const bool f_cull = rs_.settings_.meshlet_frustum_cull && rs_.settings_.frustum_culling;
                    const bool c_cull = rs_.settings_.meshlet_cone_cull;
                    meshlet_prepared_ = rs_.meshlet_.prepareItems(cmd_, eligible, cull_frustum, cull_pos,
                                                                  f_cull, c_cull, rs_.settings_.meshlet_debug_mode, mst);
                    gpu_prepared_for_editor_ = true;
                    if (update_stats)
                    {
                        rs_.stats_.meshlet_path = rs_.meshlet_.pathName();
                        rs_.stats_.meshlet_total = mst.total_meshlets;
                        rs_.stats_.meshlet_visible = mst.visible_meshlets;
                        rs_.stats_.meshlet_frustum_culled = mst.frustum_culled;
                        rs_.stats_.meshlet_cone_culled = mst.cone_culled;
                    }
                    // Also allow GPU Driven shadow culling if shadows are active alongside Meshlets.
                    if (csm && useGpuDriven())
                    {
                        if (!gpu_plan_uploaded_)
                        {
                            gpu_plan_ = GpuDrivenPlan::build(opaque_items, rs_.settings_.gpu_driven_min_batch,
                                                             [&](const Material &m) { return samplesTarget(m); });
                            if (gpu_plan_.hasBatches() && rs_.gpu_driven_.uploadPlan(gpu_plan_))
                                gpu_plan_uploaded_ = true;
                            else
                                gpu_plan_.clear();
                        }
                        if (gpu_plan_.hasBatches())
                        {
                            const uint32_t cascade_count = std::clamp(csm->cascade_count, 1u, kMaxShadowCascades);
                            for (uint32_t c = 0; c < cascade_count; ++c)
                            {
                                const Math::Frustum cf = Math::Frustum::fromViewProjection(csm->matrices[c]);
                                gpu_shadow_views_[c] = rs_.gpu_driven_.cullView(cmd_, gpu_plan_, cf, cull_pos,
                                                                                rs_.settings_.gpu_cull_enabled, 0.0f);
                            }
                            rs_.gpu_driven_.insertPostCullBarriers(cmd_);
                        }
                    }
                    return;
                }

                if (!useGpuDriven())
                {
                    gpu_plan_.clear();
                    if (update_stats) rs_.stats_.gpu_driven_path = "off";
                    return;
                }

                if (!gpu_plan_uploaded_)
                {
                    gpu_plan_ = GpuDrivenPlan::build(opaque_items, rs_.settings_.gpu_driven_min_batch,
                                                     [&](const Material &m) { return samplesTarget(m); });
                    if (!gpu_plan_.hasBatches())
                    {
                        if (update_stats) rs_.stats_.gpu_driven_path = rs_.gpu_driven_.pathName();
                        return;
                    }
                    if (!rs_.gpu_driven_.uploadPlan(gpu_plan_))
                    {
                        gpu_plan_.clear();
                        return;
                    }
                    gpu_plan_uploaded_ = true;
                }
                else if (!gpu_plan_.hasBatches())
                {
                    if (update_stats) rs_.stats_.gpu_driven_path = rs_.gpu_driven_.pathName();
                    return;
                }

                Math::Frustum cull_frustum = Math::Frustum::fromViewProjection(cam.view_projection);
                Math::Vec3 cull_pos = cam.position;
                if (rs_.settings_.gpu_cull_freeze_camera)
                {
                    if (!rs_.gpu_cull_frozen_valid_)
                    {
                        rs_.gpu_cull_frozen_vp_ = cam.view_projection;
                        rs_.gpu_cull_frozen_inv_vp_ = cam.inv_view_projection;
                        rs_.gpu_cull_frozen_pos_ = cam.position;
                        rs_.gpu_cull_frozen_z01_ = cam.depth_zero_to_one;
                        rs_.gpu_cull_frozen_valid_ = true;
                    }
                    cull_frustum = Math::Frustum::fromViewProjection(rs_.gpu_cull_frozen_vp_);
                    cull_pos = rs_.gpu_cull_frozen_pos_;
                }

                const bool do_cull = rs_.settings_.gpu_cull_enabled && rs_.settings_.frustum_culling;
                gpu_main_view_ = rs_.gpu_driven_.cullView(cmd_, gpu_plan_, cull_frustum, cull_pos,
                                                          do_cull, rs_.settings_.gpu_cull_max_distance);
                if (csm)
                {
                    const uint32_t cascade_count = std::clamp(csm->cascade_count, 1u, kMaxShadowCascades);
                    for (uint32_t c = 0; c < cascade_count; ++c)
                    {
                        const Math::Frustum cf = Math::Frustum::fromViewProjection(csm->matrices[c]);
                        gpu_shadow_views_[c] = rs_.gpu_driven_.cullView(cmd_, gpu_plan_, cf, cull_pos,
                                                                        rs_.settings_.gpu_cull_enabled, 0.0f);
                    }
                }
                rs_.gpu_driven_.insertPostCullBarriers(cmd_);
                gpu_prepared_for_editor_ = true;

                if (update_stats && gpu_main_view_.valid)
                {
                    rs_.stats_.gpu_driven_path = rs_.gpu_driven_.pathName();
                    rs_.stats_.gpu_driven_batches = (uint32_t)gpu_plan_.batches.size();
                    rs_.stats_.gpu_driven_submitted_instances = gpu_main_view_.submitted_instances;
                    rs_.stats_.gpu_driven_visible_instances = gpu_main_view_.visible_instances;
                    rs_.stats_.gpu_driven_culled_instances = gpu_main_view_.culled_instances;
                    rs_.stats_.culled_items += gpu_main_view_.culled_instances;
                    rs_.stats_.opaque_items = (rs_.stats_.opaque_items > gpu_main_view_.culled_instances)
                        ? (rs_.stats_.opaque_items - gpu_main_view_.culled_instances) : 0u;
                }
            }

            void drawFrozenFrustumWireframe()
            {
                const bool use_meshlet_freeze = useMeshletPath() && rs_.settings_.meshlet_freeze_cull && rs_.meshlet_frozen_valid_;
                const bool use_gpu_freeze = !use_meshlet_freeze && rs_.settings_.gpu_cull_freeze_camera && rs_.gpu_cull_frozen_valid_;
                if (!use_meshlet_freeze && !use_gpu_freeze) return;
                const Math::Mat4 &inv_vp = use_meshlet_freeze ? rs_.meshlet_frozen_inv_vp_ : rs_.gpu_cull_frozen_inv_vp_;
                const bool z01 = use_meshlet_freeze ? rs_.meshlet_frozen_z01_ : rs_.gpu_cull_frozen_z01_;
                Math::Vec3 c[8];
                computeFrustumCorners(inv_vp, z01, c);
                // Push near plane slightly forward (so viewing from the exact frozen camera
                // never fills screen edges) and clamp far length so huge far planes stay legible.
                for (int i = 0; i < 4; ++i)
                {
                    const Math::Vec3 ray = c[i + 4] - c[i];
                    const float len = Math::length(ray);
                    if (len > 1e-3f)
                    {
                        const Math::Vec3 dir = ray / len;
                        const float near_push = std::min(1.5f, len * 0.1f);
                        const float far_len = std::min(len, 80.0f);
                        c[i + 4] = c[i] + dir * far_len;
                        c[i] = c[i] + dir * near_push;
                    }
                }
                const Math::Color col(0.12f, 1.0f, 0.48f, 0.95f);
                const int edges[12][2] = {
                    {0, 1}, {1, 2}, {2, 3}, {3, 0},
                    {4, 5}, {5, 6}, {6, 7}, {7, 4},
                    {0, 4}, {1, 5}, {2, 6}, {3, 7},
                };
                for (int i = 0; i < 12; ++i) line3D(c[edges[i][0]], c[edges[i][1]], col, 0.14f);
                flushBatch();
            }

            void drawOpaqueList(const std::vector<RenderItem> &items, bool allow_gpu_driven)
            {
                const bool alternate = &items == &rs_.exec_scratch_.alternate_opaque;
                if (allow_gpu_driven && useMeshletPath() && !meshlet_prepared_.empty())
                {
                    flushBatch();
                    ensurePass();
                    uint32_t m_tris = 0;
                    const bool f_cull = rs_.settings_.meshlet_frustum_cull && rs_.settings_.frustum_culling;
                    const bool c_cull = rs_.settings_.meshlet_cone_cull;
                    const uint32_t m_draws = rs_.meshlet_.drawItems(
                        cmd_, meshlet_prepared_, *rs_.scene_, scene_set_,
                        view_offset_, lights_offset_, env_offset_,
                        [&](Material &m) { return materialOffset(m); },
                        meshlet_cull_frustum_, meshlet_cull_pos_,
                        f_cull, c_cull, rs_.settings_.meshlet_debug_mode,
                        target_.color_format, target_.depth_format, rs_.settings_.wireframe, m_tris);
                    resetBoundState();
                    rs_.stats_.draw_calls += m_draws;
                    rs_.stats_.triangles += m_tris;
                    rs_.stats_.meshlet_draws += m_draws;

                    const bool do_cull = rs_.settings_.frustum_culling;
                    for (const RenderItem &item : alternate ? items : meshlet_fallback_)
                    {
                        if (do_cull && item.world_bounds.valid && !meshlet_cull_frustum_.intersectsAABB(item.world_bounds))
                        {
                            ++rs_.stats_.culled_items;
                            if (rs_.stats_.opaque_items > 0) --rs_.stats_.opaque_items;
                            continue;
                        }
                        drawMeshItem(item.mesh, item.material, item.model, item.normal_matrix, item.pick_id,
                                     item.vertex_buffer_override, item.vertex_buffer_offset,
                                     item.cpu_vertices, item.cpu_vertex_count);
                    }
                    drawFrozenFrustumWireframe();
                    return;
                }
                if (allow_gpu_driven && gpu_main_view_.valid && gpu_plan_.hasBatches())
                {
                    flushBatch();
                    ensurePass();
                    uint32_t ind_tris = 0;
                    const uint32_t ind_draws = rs_.gpu_driven_.drawOpaqueBatches(
                        cmd_, gpu_plan_, gpu_main_view_, *rs_.scene_, scene_set_,
                        view_offset_, lights_offset_, env_offset_,
                        [&](Material &m) { return materialOffset(m); },
                        target_.color_format, target_.depth_format, rs_.settings_.wireframe, ind_tris, rs_.stats_.quality.compact);
                    resetBoundState();
                    rs_.stats_.draw_calls += ind_draws;
                    rs_.stats_.triangles += ind_tris;
                    rs_.stats_.gpu_driven_indirect_draws += ind_draws;

                    const bool do_cull = rs_.settings_.frustum_culling;
                    const Math::Frustum f = Math::Frustum::fromViewProjection(
                        (rs_.settings_.gpu_cull_freeze_camera && rs_.gpu_cull_frozen_valid_)
                            ? rs_.gpu_cull_frozen_vp_ : view_.view_projection);
                    for (const RenderItem &item : alternate ? items : gpu_plan_.fallback_items)
                    {
                        if (do_cull && item.world_bounds.valid && !f.intersectsAABB(item.world_bounds))
                        {
                            ++rs_.stats_.culled_items;
                            if (rs_.stats_.opaque_items > 0) --rs_.stats_.opaque_items;
                            continue;
                        }
                        drawMeshItem(item.mesh, item.material, item.model, item.normal_matrix, item.pick_id,
                                     item.vertex_buffer_override, item.vertex_buffer_offset,
                                     item.cpu_vertices, item.cpu_vertex_count);
                    }
                    drawFrozenFrustumWireframe();
                    return;
                }
                if (useGpuDriven() && rs_.settings_.frustum_culling)
                {
                    const Math::Frustum f = Math::Frustum::fromViewProjection(view_.view_projection);
                    for (const RenderItem &item : items)
                    {
                        if (item.world_bounds.valid && !f.intersectsAABB(item.world_bounds))
                        {
                            ++rs_.stats_.culled_items;
                            if (rs_.stats_.opaque_items > 0) --rs_.stats_.opaque_items;
                            continue;
                        }
                        drawMeshItem(item.mesh, item.material, item.model, item.normal_matrix, item.pick_id,
                                     item.vertex_buffer_override, item.vertex_buffer_offset,
                                     item.cpu_vertices, item.cpu_vertex_count);
                    }
                    return;
                }
                drawItems(items);
            }

            //--------------------------------------------------------------
            // Mesh drawing
            //--------------------------------------------------------------
            uint32_t materialOffset(Material &m)
            {
                if (m.ubo_frame != serial_)
                {
                    const auto base = m.buildUBO(shading_);
                    if (m.usesPhysicalLayout())
                    {
                        const auto &c = m.sheen_color;
                        const auto &a = m.attenuation_color;
                        unsigned mask = 0;
                        for (unsigned i = 0; i < 4; ++i)
                            if (m.hasTexture(TextureSlot(unsigned(TextureSlot::Surface) + i))) mask |= 1u << i;
                        PhysicalMaterialUBO u{base, {c.r * m.sheen, c.g * m.sheen, c.b * m.sheen, m.sheen_roughness},
                            {a.r, a.g, a.b, m.attenuation_distance},
                            {float(mask), float(m.extension_uv1), m.coat_normal_scale, m.has_background_binding ? 1.f : 0.f}};
                        if (m.usesGraph())
                        {
                            const bool preview = preview_.get() == &m;
                            if (preview) u.base.params1.w = float(ShadingMode::Unlit);
                            const auto &code = preview ? rs_.node_preview_.code : m.graph()->code;
                            m.ubo_offset = rs_.frames_.pushUniform(GraphMaterialUBO{u, code});
                        }
                        else m.ubo_offset = rs_.frames_.pushUniform(u);
                    }
                    else m.ubo_offset = rs_.frames_.pushUniform(base);
                    m.ubo_frame = serial_;
                }
                return m.ubo_offset;
            }

            // Reading the texture that is being rendered to is undefined on every backend.
            bool samplesTarget(const Material &m) const
            {
                if (!target_.color) return false;
                for (const Material::Slot &s : m.slots)
                    if (s.enabled && s.render_texture && s.render_texture->color() == target_.color) return true;
                return false;
            }

            // Snapshot the resolved scene once per transparent list, at the first
            // glass or distortion draw. Never sample a live colour attachment.
            RenderTexturePtr captureBackground(bool count_stat = true)
            {
                if (!target_.color) return {};
                const TargetRef source = target_;
                const bool viewport = custom_viewport_, scissor = custom_scissor_;
                if (pending_clear_) ensurePass();
                endPass();
                auto copy = scratchFor(source);
                if (!copy || !copy->valid() || copy->color() == source.color) return {};
                // Both targets have identical dimensions. Preserve the active
                // camera, its jitter and view UBO across the fullscreen draw.
                const bool main = following_main_;
                following_main_ = false;
                setTarget(copy->target());
                pending_clear_ = true;
                const bool ok = fullscreenEx(source.color, source.width, source.height, PostEffect::None,
                                             Math::Vec4(1, 1, 0, 0), Math::Color::white(), false, 1.f, 1.f,
                                             TonemapMode::None, 0.f, 1.f, false);
                setTarget(source);
                custom_viewport_ = viewport;
                custom_scissor_ = scissor;
                following_main_ = main;
                if (ok && count_stat) ++rs_.stats_.background_captures;
                return ok ? copy : nullptr;
            }

            SurfaceFxUBO surfaceParams(const SurfaceFx &f, bool background, bool depth) const
            {
                const float t = rs_.surfaceTime(), strength = f.sample(t);
                SurfaceFxUBO u{};
                u.effect = {background ? f.distortion * strength : 0.f, f.dissolve * strength,
                            f.fresnel * strength, depth ? f.depth_fade : 0.f};
                u.shape = {f.noise_scale, f.flow_speed, f.edge_width, f.fresnel_power};
                u.edge = GpuVec4::from(f.edge_color);
                u.coefficients = sampled_depth_.coefficients;
                u.target = {1.f / target_.width, 1.f / target_.height, float(target_.height) / target_.width, t};
                return u;
            }

            bool dissolved(const Material &m) const
            {
                return m.fx.dissolve >= 1.f && m.fx.sample(rs_.surfaceTime()) * m.fx.dissolve >= 1.f;
            }

            void drawMeshItem(GpuMesh *mesh, Material *material, const Math::Mat4 &model, const Math::Mat4 &normal_matrix,
                              uint32_t pick_id, RHI::RHIBuffer *vertex_override = nullptr, uint64_t vertex_offset = 0,
                              const Vertex *cpu_vertices = nullptr, size_t cpu_vertex_count = 0,
                              RenderTexturePtr *shared_background = nullptr)
            {
                if (!mesh || !material || !has_target_) return;
                const bool fx = material->usesSurfaceFx() && preview_.get() != material;
                // A fully dissolved effect contributes no colour or depth. In
                // particular it must not trigger scene copies or pass breaks.
                if (fx && dissolved(*material)) return;
                if (samplesTarget(*material))
                {
                    ++rs_.stats_.feedback_skips;
                    return;
                }
                flushBatch();
                RenderTexturePtr background;
                if (!overdraw_mode_ &&
                    ((rs_.transmission_layout_ && material->transmits(shading_) && preview_.get() != material) ||
                     (fx && material->fx.distortion > 0.f && material->fx.sample(rs_.surfaceTime()) > 0.f)))
                {
                    if (shared_background && *shared_background) background = *shared_background;
                    else
                    {
                        background = captureBackground();
                        if (shared_background) *shared_background = background;
                    }
                }
                // Sorted lists share the detached depth until the next unrelated
                // surface. Standalone command-buffer draws restore it immediately.
                const bool fade = fx && material->fx.depth_fade > 0.f && material->depth_test;
                if (fade && !depth_source_.depth && beginDepthSampling())
                    ++rs_.stats_.surface_fx_depth_passes;
                drawMeshGeometry(mesh, material, model, normal_matrix, pick_id, vertex_override, vertex_offset,
                                 cpu_vertices, cpu_vertex_count, background);
                if (fade && !shared_background) endDepthSampling();
            }

            void drawMeshGeometry(GpuMesh *mesh, Material *material, const Math::Mat4 &model,
                                  const Math::Mat4 &normal_matrix, uint32_t pick_id, RHI::RHIBuffer *vertex_override,
                                  uint64_t vertex_offset, const Vertex *cpu_vertices, size_t cpu_vertex_count,
                                  const RenderTexturePtr &background)
            {
                const bool fx = material->shading == MaterialShading::SurfaceFx;
                const bool layer = material->usesSurfaceLayer();
                auto *draw_set = layer ? rs_.surfaceLayerSet(false, depth_source_.depth) : rs_.per_draw_set_;
                if (!draw_set) return;
                auto *view_set = fx ? rs_.surfaceFxSet(background ? background->color() : nullptr, depth_source_.depth)
                                    : scene_set_;
                if (!view_set) return;
                ensurePass();
                if (!rs_.scene_->prepareMaterial(*material, fx ? nullptr : background,
                        material->usesPhysicalLayout() ? rs_.physical_layout_ : rs_.transmission_layout_)) return;
                auto key = rs_.meshKey(*material, shading_, bool(background), target_, rs_.stats_.quality.compact,
                                       overdraw_mode_);
                RHI::RHIPipeline *pipeline = rs_.pipelines_.get(key, "pbr");
                if (!pipeline) return;

                PerDrawUBO pd;
                pd.model = GpuMat4::from(model);
                pd.normal_matrix = GpuMat4::from(normal_matrix);
                pd.object_params = GpuVec4((float)pick_id, rs_.settings_.wireframe ? 1.0f : 0.0f, 0.0f, 0.0f);
                const uint32_t draw_offset = rs_.frames_.pushUniform(pd);
                const uint32_t mat_offset = materialOffset(*material);

                bindPipelineCached(pipeline);
                RHI::RHIBuffer *vertex_buffer = vertex_override;
                uint64_t vertex_bind_offset = vertex_offset;
                if (cpu_vertices && cpu_vertex_count)
                {
                    TransientAllocation dynamic = rs_.frames_.uploadVertices(cpu_vertices, cpu_vertex_count * sizeof(Vertex));
                    if (!dynamic.valid()) return;
                    vertex_buffer = dynamic.buffer;
                    vertex_bind_offset = dynamic.offset;
                }
                if (!vertex_buffer)
                    vertex_buffer = (mesh->use_animated_vertex_buffer && mesh->animated_vertex_buffer)
                        ? mesh->animated_vertex_buffer : mesh->vertex_buffer;
                bindVertexBufferCached(vertex_buffer, vertex_bind_offset);
                bindIndexBufferCached(mesh->index_buffer, mesh->index_type, 0);
                RHI::RHIDescriptorSet *sets[3] = {view_set, material->descriptor_set, draw_set};
                if (fx || layer)
                {
                    // Graph node preview shows the selected output before the FX layer.
                    const bool preview = preview_.get() == material;
                    const auto &f = material->fx;
                    if (!preview && ((f.depth_fade > 0.f && !depth_source_.depth) ||
                        (f.distortion > 0.f && !background && f.sample(rs_.surfaceTime()) > 0.f)))
                        ++rs_.stats_.surface_fx_fallbacks;
                    const auto offset = rs_.frames_.pushUniform(preview ? SurfaceFxUBO{} :
                        surfaceParams(f, bool(background), depth_source_.depth != nullptr));
                    if (layer)
                    {
                        const uint32_t offsets[] = {view_offset_, lights_offset_, env_offset_, mat_offset, draw_offset, offset};
                        cmd_->bindDescriptorSets(pipeline, sets, 3, offsets, 6);
                        ++rs_.stats_.surface_layer_draws;
                    }
                    else
                    {
                        const uint32_t offsets[] = {view_offset_, offset, mat_offset, draw_offset};
                        cmd_->bindDescriptorSets(pipeline, sets, 3, offsets, 4);
                    }
                    ++rs_.stats_.surface_fx_draws;
                }
                else
                {
                    const uint32_t offsets[] = {view_offset_, lights_offset_, env_offset_, mat_offset, draw_offset};
                    cmd_->bindDescriptorSets(pipeline, sets, 3, offsets, 5);
                }
                cmd_->drawIndexed(mesh->index_count, 0, 0, 1, 0);
                ++rs_.stats_.draw_calls;
                rs_.stats_.triangles += mesh->index_count / 3;
            }

            void drawItems(const std::vector<RenderItem> &items)
            {
                for (const RenderItem &item : items)
                    drawMeshItem(item.mesh, item.material, item.model, item.normal_matrix, item.pick_id,
                                 item.vertex_buffer_override, item.vertex_buffer_offset,
                                 item.cpu_vertices, item.cpu_vertex_count);
            }

            void resolveVfxTexture(const std::string &path,
                                   RHI::RHITexture *&tex_out,
                                   RHI::RHISampler *&sampler_out,
                                   TextureAlphaHull *hull_out = nullptr)
            {
                tex_out = nullptr;
                sampler_out = rs_.linear_clamp_;
                if (hull_out) *hull_out = {};
                if (!path.empty())
                {
                    if (path == "builtin:soft" || path == "builtin:soft_circle")
                    {
                        tex_out = rs_.soft_particle_;
                        if (hull_out) *hull_out = rs_.soft_hull_;
                    }
                    else if (path == "builtin:spark")
                    {
                        tex_out = rs_.spark_particle_ ? rs_.spark_particle_ : rs_.soft_particle_;
                        if (hull_out) *hull_out = rs_.spark_particle_ ? rs_.spark_hull_ : rs_.soft_hull_;
                    }
                    else if (path == "builtin:ring")
                    {
                        tex_out = rs_.ring_particle_ ? rs_.ring_particle_ : rs_.soft_particle_;
                        if (hull_out) *hull_out = rs_.ring_particle_ ? rs_.ring_hull_ : rs_.soft_hull_;
                    }
                    else if (path == "builtin:smoke")
                    {
                        tex_out = rs_.smoke_particle_ ? rs_.smoke_particle_ : rs_.soft_particle_;
                        if (hull_out) *hull_out = rs_.smoke_particle_ ? rs_.smoke_hull_ : rs_.soft_hull_;
                    }
                    else if (path == "builtin:star")
                    {
                        tex_out = rs_.star_particle_ ? rs_.star_particle_ : rs_.soft_particle_;
                        if (hull_out) *hull_out = rs_.star_particle_ ? rs_.star_hull_ : rs_.soft_hull_;
                    }
                    else
                    {
                        Render::GpuTexture texture = rs_.scene_->textures().acquirePath(path, true);
                        if (texture.valid() && texture.key == path)
                        {
                            tex_out = texture.texture;
                            sampler_out = texture.sampler;
                            if (hull_out) *hull_out = texture.alpha_hull;
                        }
                        else if (rs_.soft_particle_)
                        {
                            tex_out = rs_.soft_particle_;
                            if (hull_out) *hull_out = rs_.soft_hull_;
                        }
                    }
                }
            }

            void resolveEmitterState(const ECS::ParticleEmitterComponent &emitter,
                                     RHI::RHITexture *&tex_out,
                                     RHI::RHISampler *&sampler_out,
                                     BlendPreset &blend_out,
                                     TextureAlphaHull *hull_out = nullptr)
            {
                resolveVfxTexture(emitter.texture, tex_out, sampler_out, hull_out);
                blend_out = (emitter.additive || emitter.blend_mode == ECS::BlendMode::Additive)
                    ? BlendPreset::Additive : BlendPreset::Alpha;
            }

            void drawParticleTrailRibbon(const ECS::ParticleEmitterComponent &emitter, uint32_t particle_index,
                                         const ECS::Particle &particle,
                                         float alpha_cutoff = 0.0f, float overdraw_weight = 1.0f)
            {
                if (!emitter.trail_enabled || emitter.trail_stride == 0 ||
                    particle_index >= emitter.trail_counts.size()) return;
                const uint32_t recorded = emitter.trail_counts[particle_index];
                if (recorded == 0) return;
                const ECS::ParticleTrailSample *ring =
                    emitter.trail_samples.data() + (size_t)particle_index * emitter.trail_stride;
                ECS::ParticleTrailSample pts[33];
                uint32_t n = 0;
                pts[n++] = {particle.position, 0.0f, particle.size, particle.color};
                for (uint32_t k = 0; k < recorded && n < 33u; ++k)
                {
                    if (k == 0 && Math::lengthSquared(ring[0].position - particle.position) < 1e-8f) continue;
                    pts[n++] = ring[k];
                }
                if (n < 2u) return;
                const float max_age = std::max(0.01f, emitter.trail_lifetime);
                const float width_scale = std::max(0.01f, emitter.trail_width_scale);
                Math::Vec3 left_v[33], right_v[33];
                Math::Color colors[33];
                float v_coords[33];
                for (uint32_t k = 0; k < n; ++k)
                {
                    Math::Vec3 tangent = (k == 0) ? (pts[0].position - pts[1].position)
                                                  : (k + 1 == n ? (pts[n - 2].position - pts[n - 1].position)
                                                                : (pts[k - 1].position - pts[k + 1].position));
                    const float tlen = Math::length(tangent);
                    tangent = tlen > 1e-5f ? (tangent / tlen) : view_.up;
                    Math::Vec3 side = Math::cross(view_.position - pts[k].position, tangent);
                    const float slen = Math::length(side);
                    side = slen > 1e-5f ? (side / slen) : view_.right;
                    const float fade = Math::saturate(1.0f - std::max(pts[k].age / max_age, (float)k / (float)(n - 1)));
                    const float hw = std::max(0.0f, pts[k].size * width_scale * 0.5f * fade);
                    left_v[k] = pts[k].position - side * hw;
                    right_v[k] = pts[k].position + side * hw;
                    colors[k] = Math::Color(pts[k].color.r, pts[k].color.g, pts[k].color.b, pts[k].color.a * fade * 0.85f);
                    v_coords[k] = (float)k / (float)(n - 1);
                }
                for (uint32_t k = 0; k + 1 < n; ++k)
                {
                    const Math::Vec3 quad[4] = {left_v[k], right_v[k], right_v[k + 1], left_v[k + 1]};
                    const float uv[4][2] = {{0.0f, v_coords[k]}, {1.0f, v_coords[k]},
                                            {1.0f, v_coords[k + 1]}, {0.0f, v_coords[k + 1]}};
                    const Math::Color cols[4] = {colors[k], colors[k], colors[k + 1], colors[k + 1]};
                    pushQuadColored(quad, uv, cols, alpha_cutoff, overdraw_weight);
                    ++rs_.stats_.trail_segments;
                }
            }

            // Detach the scene depth before sampling it. Adjacent soft particles and effects
            // share a single load pass, including hard particles interleaved
            // by the transparent sort. No fullscreen depth copy or readback.
            bool beginDepthSampling()
            {
                if (!depth3d_ || !target_.owner || !target_.depth) return false;
                // Allocate the alternate framebuffer only outside a pass.
                // Creating an FBO changes GL bindings on first use and resize.
                flushBatch();
                if (pending_clear_) ensurePass();
                endPass();
                const auto color_only = target_.owner->colorOnlyTarget();
                if (!color_only.valid() || color_only.color != target_.color) return false;
                depth_source_ = target_;
                auto *depth = target_.depth;
                saved_depth_layout_ = depth->currentLayout();
                transitionSampledDepth(saved_depth_layout_, RHI::TextureLayout::ShaderReadOnlyOptimal);
                target_ = color_only;
                const auto inv = view_.projection.inversed();
                const float scale = view_.depth_zero_to_one ? 1.f : 2.f;
                const float bias = view_.depth_zero_to_one ? 0.f : -1.f;
                sampled_depth_.coefficients = GpuVec4(inv.m[10] * scale, inv.m[14] + inv.m[10] * bias,
                                                       inv.m[11] * scale, inv.m[15] + inv.m[11] * bias);
                sampled_depth_.params = GpuVec4(1.f / target_.width, 1.f / target_.height, -1.f, 0);
                ++rs_.stats_.overdraw.depth_pass_splits;
                return true;
            }

            void transitionSampledDepth(RHI::TextureLayout from, RHI::TextureLayout to)
            {
                if (from == to || to == RHI::TextureLayout::Undefined) return;
                RHI::TextureBarrier barrier;
                barrier.texture = depth_source_.depth;
                barrier.old_layout = from;
                barrier.new_layout = to;
                cmd_->pipelineBarrier(&barrier, 1);
            }

            void endDepthSampling()
            {
                if (in_half_res_) endHalfResParticles();
                if (!depth_source_.depth) return;
                flushBatch();
                endPass();
                transitionSampledDepth(RHI::TextureLayout::ShaderReadOnlyOptimal, saved_depth_layout_);
                target_ = depth_source_;
                depth_source_ = {};
            }

            bool beginHalfResParticles()
            {
                if (in_half_res_) return true;
                const TargetRef full = depth_source_.depth ? depth_source_ : target_;
                if (!depth3d_ || !full.owner || !full.depth || full.width < 4 || full.height < 4) return false;
                if (!rs_.fg_color_depth_layout_) return false;
                const uint32_t hw = std::max(1u, full.width / 2u);
                const uint32_t hh = std::max(1u, full.height / 2u);
                flushBatch();
                if (pending_clear_) ensurePass();
                endPass();
                if (!rs_.transparent_half_rt_ || !rs_.transparent_half_rt_->valid())
                {
                    rs_.transparent_half_rt_ = rs_.createRenderTexture("transparent.half", hw, hh, true, false);
                }
                else if (rs_.transparent_half_rt_->width() != hw || rs_.transparent_half_rt_->height() != hh)
                {
                    if (!rs_.transparent_half_rt_->resizeDeferred(hw, hh, cmd_))
                        rs_.transparent_half_rt_ = rs_.createRenderTexture("transparent.half", hw, hh, true, false);
                }
                if (!rs_.transparent_half_rt_ || !rs_.transparent_half_rt_->valid()) return false;
                if (!depth_source_.depth)
                {
                    if (!beginDepthSampling()) return false;
                }
                target_ = rs_.transparent_half_rt_->target();
                sampled_depth_.params = GpuVec4(1.f / target_.width, 1.f / target_.height, -1.f, 0.f);
                clearTarget(true, overdraw_mode_ ? Math::Color(0, 0, 0, 0) : Math::Color(0, 0, 0, 1), false, 1.f);
                in_half_res_ = true;
                ++rs_.stats_.overdraw.half_res_passes;
                return true;
            }

            void endHalfResParticles()
            {
                if (!in_half_res_) return;
                flushBatch();
                endPass();
                in_half_res_ = false;
                if (!depth_source_.owner || !depth_source_.depth || !rs_.transparent_half_rt_ || !rs_.transparent_half_rt_->valid())
                    return;
                const auto color_only = depth_source_.owner->colorOnlyTarget();
                if (!color_only.valid()) return;
                const bool prev_vp = custom_viewport_, prev_sc = custom_scissor_;
                setTarget(color_only);
                custom_viewport_ = prev_vp;
                custom_scissor_ = prev_sc;
                ensurePass();
                FgParamsUBO u{};
                const float hw = float(rs_.transparent_half_rt_->width());
                const float hh = float(rs_.transparent_half_rt_->height());
                u.p0 = GpuVec4(1.f / hw, 1.f / hh, hw, hh);
                u.p1 = sampled_depth_.coefficients;
                u.p2 = GpuVec4(32.f, overdraw_mode_ ? 1.f : 0.f, 0.f, 0.f);
                const uint32_t off = rs_.frames_.pushUniform(u);
                auto *set = rs_.fgColorDepthSet(rs_.transparent_half_rt_->color(), nullptr, depth_source_.depth);
                auto key = PipelineKey::fullscreen("post/transparent_composite.frag", rs_.fg_color_depth_layout_,
                                                   target_.color_format, target_.depth_format, false);
                key.blend = overdraw_mode_ ? BlendPreset::Additive : BlendPreset::HalfResComposite;
                auto *pipe = set ? rs_.pipelines_.get(key, "transparent.composite") : nullptr;
                if (pipe && set)
                {
                    bindPipelineCached(pipe);
                    bindVertexBufferCached(rs_.quad_vb_, 0);
                    cmd_->bindDescriptorSets(pipe, &set, 1, &off, 1);
                    cmd_->draw(6, 0, 1, 0);
                    ++rs_.stats_.draw_calls;
                }
                sampled_depth_.params = GpuVec4(1.f / target_.width, 1.f / target_.height, -1.f, 0.f);
            }

            bool beginOverdrawHeatmap()
            {
                if (!has_target_ || !rs_.fg_single_layout_) return false;
                flushBatch();
                auto copy = captureBackground(false);
                auto *src = (copy && copy->valid()) ? copy->color() : rs_.white_;
                ensurePass();
                FgParamsUBO u{};
                u.p1 = GpuVec4(0.f, 0.f, 0.f, 0.f); // mode 0: prepare
                const uint32_t off = rs_.frames_.pushUniform(u);
                auto *set = rs_.fgSingleSet(rs_.fg_single_layout_, src);
                auto key = PipelineKey::fullscreen("post/overdraw_heatmap.frag", rs_.fg_single_layout_,
                                                   target_.color_format, target_.depth_format, false);
                key.blend = BlendPreset::Opaque;
                auto *pipe = set ? rs_.pipelines_.get(key, "overdraw.prepare") : nullptr;
                if (!pipe || !set) return false;
                bindPipelineCached(pipe);
                bindVertexBufferCached(rs_.quad_vb_, 0);
                cmd_->bindDescriptorSets(pipe, &set, 1, &off, 1);
                cmd_->draw(6, 0, 1, 0);
                overdraw_mode_ = true;
                return true;
            }

            void endOverdrawHeatmap()
            {
                if (!overdraw_mode_) return;
                overdraw_mode_ = false;
                flushBatch();
                auto copy = captureBackground(false);
                if (!copy || !copy->valid()) return;
                ensurePass();
                FgParamsUBO u{};
                u.p1 = GpuVec4(1.f, 0.f, 0.f, 0.f); // mode 1: resolve heatmap
                const uint32_t off = rs_.frames_.pushUniform(u);
                auto *set = rs_.fgSingleSet(rs_.fg_single_layout_, copy->color());
                auto key = PipelineKey::fullscreen("post/overdraw_heatmap.frag", rs_.fg_single_layout_,
                                                   target_.color_format, target_.depth_format, false);
                key.blend = BlendPreset::Opaque;
                auto *pipe = set ? rs_.pipelines_.get(key, "overdraw.resolve") : nullptr;
                if (!pipe || !set) return;
                bindPipelineCached(pipe);
                bindVertexBufferCached(rs_.quad_vb_, 0);
                cmd_->bindDescriptorSets(pipe, &set, 1, &off, 1);
                cmd_->draw(6, 0, 1, 0);
            }

            uint32_t particleDepthOffset(float distance)
            {
                if (sampled_depth_.params.z != distance)
                {
                    sampled_depth_.params.z = distance;
                    particle_depth_offset_ = rs_.frames_.pushUniform(sampled_depth_);
                }
                return particle_depth_offset_;
            }

            GpuMesh *particleMesh(const ECS::ParticleEmitterComponent &emitter)
            {
                if (!emitter.mesh_source.empty())
                {
                    if (auto *mesh = rs_.particleSourceMesh(*world_, world_->findEntity(emitter.mesh_source))) return mesh;
                    ++rs_.stats_.particle_mesh_fallbacks;
                }
                return rs_.scene_->particleCube();
            }

            void drawParticleMesh(const TransparentEntry *entries, uint32_t count)
            {
                auto &e = *entries->particle_emitter;
                auto &mesh = *entries->particle_mesh;
                const bool gpu = e.gpu.id != 0;
                const bool soft = depth_source_.depth != nullptr;
                const RenderSystem::ParticleVariant variant{soft, true, gpu};
                auto key = rs_.particleKey(target_, depth3d_, entries->particle_blend, variant, overdraw_mode_);
                if (!key.layout) { if (gpu) e.gpu_failed = true; return; }
                flushBatch();
                ensurePass();
                auto *pipeline = rs_.pipelines_.get(key, "particles.mesh");
                auto *instances = gpu ? rs_.gpu_particles_.meshInstances(e.gpu.id, rs_.device_, rs_.particleLayout(variant))
                                      : rs_.particle_chunk_;
                auto *textures = rs_.particleDepthSet(rs_.white_, rs_.linear_clamp_, depth_source_.depth);
                if (!pipeline || !instances || !textures)
                {
                    if (gpu) e.gpu_failed = true;
                    return;
                }
                auto extent = mesh.bounds.size();
                BatchParamsUBO u;
                u.view_proj = GpuMat4::from(view_.view_projection);
                u.params = GpuVec4::from(mesh.bounds.center(), 1.f / std::max({extent.x, extent.y, extent.z, 1e-6f}));
                u.extra = GpuVec4(0.f, rs_.settings_.transparent_alpha_discard ? 0.002f : 0.f, 1.f, 0.f);
                uint32_t offsets[3] = {rs_.frames_.pushUniform(u)};
                uint32_t n = 1;
                if (soft) offsets[n++] = particleDepthOffset(e.soft_distance);
                RHI::RHIDescriptorSet *sets[] = {textures, instances};
                bindPipelineCached(pipeline);
                bindVertexBufferCached(mesh.vertex_buffer, 0);
                bindIndexBufferCached(mesh.index_buffer, mesh.index_type, 0);
                uint32_t submitted = 0;
                while (submitted < count)
                {
                    uint32_t batch = count - submitted;
                    if (!gpu)
                    {
                        batch = std::min(kParticleChunkSize, batch);
                        // Preserve sorted order on the CPU path, including GL 4.1.
                        thread_local ParticleInstance chunk[kParticleChunkSize];
                        for (uint32_t i = 0; i < batch; ++i)
                        {
                            const auto &p = *entries[submitted + i].particle;
                            chunk[i] = {GpuVec4::from(p.position, p.size), GpuVec4::from(p.color), {p.rotation, 0, 0, 0}};
                        }
                        const auto bytes = sizeof(ParticleInstance) * batch;
                        auto allocation = rs_.frames_.uploadUniform(chunk, bytes);
                        if (!allocation.valid() || allocation.offset + sizeof(chunk) > allocation.buffer->size()) break;
                        offsets[n] = uint32_t(allocation.offset);
                    }
                    cmd_->bindDescriptorSets(pipeline, sets, 2, offsets, n + (gpu ? 0 : 1));
                    cmd_->drawIndexed(mesh.index_count, 0, 0, batch, 0);
                    submitted += batch;
                    ++rs_.stats_.draw_calls;
                    ++rs_.stats_.particle_batches;
                    ++rs_.stats_.particle_mesh_draws;
                }
                rs_.stats_.mesh_particles += submitted;
                rs_.stats_.particles += submitted;
                rs_.stats_.triangles += submitted * (mesh.index_count / 3);
                if (gpu) rs_.stats_.gpu_particles += submitted;
                if (soft && e.soft_distance > 0.f) rs_.stats_.soft_particles += submitted;
            }

            void drawGpuEmitter(ECS::ParticleEmitterComponent &emitter, RHI::RHITexture *tex, RHI::RHISampler *sampler,
                                const TextureAlphaHull &hull)
            {
                auto *instances = rs_.gpu_particles_.output(emitter.gpu.id);
                if (!instances || !has_target_) return;
                flushBatch();
                ensurePass();
                const bool soft = depth_source_.depth != nullptr;
                auto key = rs_.particleKey(target_, depth3d_, BlendPreset::Additive, {soft, false, true}, overdraw_mode_);
                if (!key.layout) { emitter.gpu_failed = true; return; }
                auto *pipeline = rs_.pipelines_.get(key, "particles.billboard");
                auto *set = rs_.particleDepthSet(tex ? tex : rs_.white_, sampler, depth_source_.depth);
                if (!pipeline || !set)
                {
                    emitter.gpu_failed = true;
                    return;
                }
                const bool tight = rs_.settings_.transparent_tight_billboards &&
                                   emitter.sheet_columns <= 1u && emitter.sheet_rows <= 1u && hull.tight();
                BatchParamsUBO u;
                u.view_proj = GpuMat4::from(view_.view_projection);
                const auto right = view_.view_projection * Math::Vec4(view_.right, 0);
                const auto up = view_.view_projection * Math::Vec4(view_.up, 0);
                u.params = GpuVec4(right.x, right.y, up.x, up.y);
                u.cutout = tight ? GpuVec4(hull.u0, hull.v0, hull.u1, hull.v1) : GpuVec4(0.f, 0.f, 1.f, 1.f);
                u.extra = GpuVec4(tight ? hull.chamfer : 0.f,
                                  rs_.settings_.transparent_alpha_discard ? 0.002f : 0.f,
                                  in_half_res_ ? 0.25f : 1.f, 0.f);
                const uint32_t offset = rs_.frames_.pushUniform(u);
                bindPipelineCached(pipeline);
                bindVertexBufferCached(instances, 0);
                uint32_t offsets[] = {offset, soft ? particleDepthOffset(emitter.soft_distance) : 0};
                cmd_->bindDescriptorSets(pipeline, &set, 1, offsets, soft ? 2 : 1);
                if (tight && hull.chamfer > 0.01f) cmd_->draw(18, 6, emitter.alive_count, 0);
                else cmd_->draw(6, 0, emitter.alive_count, 0);
                if (tight) rs_.stats_.overdraw.tight_cutout_particles += emitter.alive_count;
                if (in_half_res_) rs_.stats_.overdraw.half_res_particles += emitter.alive_count;
                if (soft && emitter.soft_distance > 0.f) rs_.stats_.soft_particles += emitter.alive_count;
                ++rs_.stats_.draw_calls;
                ++rs_.stats_.particle_batches;
                rs_.stats_.gpu_particles += emitter.alive_count;
                rs_.stats_.particles += emitter.alive_count;
            }

            void drawParticleResolved(const ECS::ParticleEmitterComponent &emitter, uint32_t particle_index,
                                      const ECS::Particle &particle, RHI::RHITexture *tex,
                                      RHI::RHISampler *sampler, BlendPreset blend,
                                      const TextureAlphaHull &hull, float fade_scale)
            {
                const BlendPreset target_blend = (in_half_res_ && blend == BlendPreset::Alpha)
                    ? BlendPreset::HalfResAlpha : blend;
                const float alpha_cut = rs_.settings_.transparent_alpha_discard ? 0.002f : 0.f;
                const float od_weight = in_half_res_ ? 0.25f : 1.f;
                const size_t old_segments = segments_.size();
                beginSegment(tex, sampler, true, target_blend, emitter.soft_distance);
                if (depth_source_.depth && emitter.soft_distance > 0.f) ++rs_.stats_.soft_particles;
                if (segments_.size() != old_segments) ++rs_.stats_.particle_batches;
                if (emitter.trail_enabled)
                    drawParticleTrailRibbon(emitter, particle_index, particle, alpha_cut, od_weight);
                const float half = std::max(0.0f, particle.size) * 0.5f;
                const float cs = std::cos(particle.rotation), sn = std::sin(particle.rotation);
                Math::Vec3 right = view_.right * (cs * half) + view_.up * (sn * half);
                Math::Vec3 up = view_.up * (cs * half) - view_.right * (sn * half);
                switch (emitter.render_mode)
                {
                case ECS::ParticleRenderMode::Billboard:
                case ECS::ParticleRenderMode::Mesh: // handled by drawParticleMesh
                    break;
                case ECS::ParticleRenderMode::StretchedBillboard:
                {
                    const float speed = Math::length(particle.velocity);
                    if (speed > 1e-4f)
                    {
                        const Math::Vec3 axis = particle.velocity / speed;
                        Math::Vec3 side = Math::cross(view_.position - particle.position, axis);
                        const float slen = Math::length(side);
                        if (slen > 1e-5f)
                        {
                            const float half_len = std::max(
                                half,
                                half * std::max(0.1f, emitter.length_scale) +
                                    speed * std::max(0.0f, emitter.velocity_stretch) * 0.5f);
                            right = (side / slen) * half;
                            up = axis * half_len;
                        }
                    }
                    break;
                }
                case ECS::ParticleRenderMode::HorizontalBillboard:
                    right = Math::Vec3(cs * half, 0.0f, sn * half);
                    up = Math::Vec3(-sn * half, 0.0f, cs * half);
                    break;
                case ECS::ParticleRenderMode::VerticalBillboard:
                {
                    Math::Vec3 to_cam = view_.position - particle.position;
                    to_cam.y = 0.0f;
                    const Math::Vec3 side = Math::lengthSquared(to_cam) > 1e-6f
                                                ? Math::normalize(Math::cross(Math::Vec3(0.0f, 1.0f, 0.0f), to_cam))
                                                : view_.right;
                    right = side * half;
                    up = Math::Vec3(0.0f, half, 0.0f);
                    break;
                }
                }
                const Math::Vec3 &o = particle.position;
                Math::Color col = particle.color;
                col.a *= fade_scale;
                float u0 = 0.0f, v0 = 0.0f, u1 = 1.0f, v1 = 1.0f;
                const uint32_t cols = std::max(1u, emitter.sheet_columns);
                const uint32_t rows = std::max(1u, emitter.sheet_rows);
                const uint32_t total = cols * rows;
                if (total > 1u)
                {
                    uint32_t frame = 0;
                    if (emitter.sheet_fps > 0.0f)
                        frame = (uint32_t)std::floor(std::max(0.0f, particle.age) * emitter.sheet_fps);
                    else
                    {
                        const float na = Math::saturate(particle.age / std::max(0.001f, particle.lifetime));
                        frame = std::min(total - 1u, (uint32_t)std::floor(na * (float)total));
                    }
                    frame = (frame + particle.frame_offset) % total;
                    const uint32_t fc = frame % cols;
                    const uint32_t fr = frame / cols;
                    u0 = (float)fc / (float)cols;
                    u1 = (float)(fc + 1u) / (float)cols;
                    v0 = (float)fr / (float)rows;
                    v1 = (float)(fr + 1u) / (float)rows;
                }
                const bool tight = total == 1u && rs_.settings_.transparent_tight_billboards && hull.tight();
                if (tight && hull.chamfer > 0.01f)
                {
                    const float du = hull.u1 - hull.u0, dv = hull.v1 - hull.v0;
                    const float ch = hull.chamfer, hi = 1.0f - ch;
                    const float st[8][2] = {{ch, 0.f}, {hi, 0.f}, {1.f, ch}, {1.f, hi},
                                            {hi, 1.f}, {ch, 1.f}, {0.f, hi}, {0.f, ch}};
                    Math::Vec3 pts[8];
                    float uvs[8][2];
                    for (int k = 0; k < 8; ++k)
                    {
                        const float u = hull.u0 + st[k][0] * du;
                        const float v = hull.v0 + st[k][1] * dv;
                        uvs[k][0] = u; uvs[k][1] = v;
                        pts[k] = o + right * (2.0f * u - 1.0f) + up * (1.0f - 2.0f * v);
                    }
                    pushOctagon(pts, uvs, col, alpha_cut, od_weight);
                    ++rs_.stats_.overdraw.tight_cutout_particles;
                }
                else if (tight)
                {
                    const float uvs[4][2] = {{hull.u0, hull.v0}, {hull.u1, hull.v0},
                                             {hull.u1, hull.v1}, {hull.u0, hull.v1}};
                    Math::Vec3 p[4];
                    for (int k = 0; k < 4; ++k)
                        p[k] = o + right * (2.0f * uvs[k][0] - 1.0f) + up * (1.0f - 2.0f * uvs[k][1]);
                    pushQuad(p, uvs, col, 0.0f, 0.0f, Math::Color(0, 0, 0, 0), alpha_cut, od_weight);
                    ++rs_.stats_.overdraw.tight_cutout_particles;
                }
                else
                {
                    const Math::Vec3 p[4] = {o - right + up, o + right + up, o + right - up, o - right - up};
                    const float uv[4][2] = {{u0, v0}, {u1, v0}, {u1, v1}, {u0, v1}};
                    pushQuad(p, uv, col, 0.0f, 0.0f, Math::Color(0, 0, 0, 0), alpha_cut, od_weight);
                }
                if (in_half_res_) ++rs_.stats_.overdraw.half_res_particles;
                ++rs_.stats_.particles;
            }

            void drawTrailResolved(ECS::Entity entity, const ECS::TrailRendererComponent &trail,
                                   RHI::RHITexture *tex, RHI::RHISampler *sampler, BlendPreset blend)
            {
                std::vector<ECS::TrailPoint> pts;
                pts.reserve(trail.points.size() + 1u);
                if (trail.emitting && world_ && world_->isAlive(entity))
                {
                    if (const auto *tc = world_->getComponent<ECS::TransformComponent>(entity))
                    {
                        const Math::Vec3 head_pos = tc->world_matrix.translation();
                        const Math::Vec3 y = tc->world_matrix.yAxis();
                        const Math::Vec3 head_up = Math::lengthSquared(y) > 1e-6f ? Math::normalize(y) : Math::Vec3(0, 1, 0);
                        if (trail.points.empty())
                            pts.push_back({head_pos, head_up, 0.0f, trail.total_distance});
                        else
                        {
                            const float d = Math::length(head_pos - trail.points.front().position);
                            if (d > 1e-4f) pts.push_back({head_pos, head_up, 0.0f, trail.total_distance + d});
                        }
                    }
                }
                pts.insert(pts.end(), trail.points.begin(), trail.points.end());
                if (pts.size() < 2u) return;

                const size_t old_segments = segments_.size();
                beginSegment(tex, sampler, true, blend);
                if (segments_.size() != old_segments) ++rs_.stats_.particle_batches;

                const size_t n = pts.size();
                const float max_age = std::max(0.01f, trail.lifetime);
                const float head_dist = pts.front().distance;
                const float tile_len = std::max(0.01f, trail.tile_length);
                std::vector<Math::Vec3> left_v(n), right_v(n);
                std::vector<Math::Color> cols(n);
                std::vector<float> v_coord(n);
                for (size_t k = 0; k < n; ++k)
                {
                    Math::Vec3 tangent = (k == 0) ? (pts[0].position - pts[1].position)
                                                  : (k + 1 == n ? (pts[n - 2].position - pts[n - 1].position)
                                                                : (pts[k - 1].position - pts[k + 1].position));
                    const float tlen = Math::length(tangent);
                    tangent = tlen > 1e-5f ? (tangent / tlen) : view_.up;
                    Math::Vec3 side(0.0f);
                    if (trail.alignment == ECS::TrailAlignment::WorldUp)
                    {
                        side = Math::cross(Math::Vec3(0.0f, 1.0f, 0.0f), tangent);
                        if (Math::lengthSquared(side) < 1e-6f) side = Math::cross(Math::Vec3(1.0f, 0.0f, 0.0f), tangent);
                    }
                    else if (trail.alignment == ECS::TrailAlignment::LocalY)
                    {
                        side = Math::cross(pts[k].up, tangent);
                        if (Math::lengthSquared(side) < 1e-6f) side = Math::cross(view_.position - pts[k].position, tangent);
                    }
                    else
                    {
                        side = Math::cross(view_.position - pts[k].position, tangent);
                    }
                    const float slen = Math::length(side);
                    side = slen > 1e-5f ? (side / slen) : view_.right;

                    const float age_t = Math::saturate(pts[k].age / max_age);
                    const float hw = Particles::ParticleSystem::evaluateTrailWidth(trail, age_t) * 0.5f;
                    left_v[k] = pts[k].position - side * hw;
                    right_v[k] = pts[k].position + side * hw;
                    cols[k] = Particles::ParticleSystem::evaluateTrailColor(trail, age_t);
                    v_coord[k] = trail.uv_mode == ECS::TrailUVMode::Tile
                                     ? std::max(0.0f, (head_dist - pts[k].distance) / tile_len)
                                     : ((float)k / (float)(n - 1));
                }
                for (size_t k = 0; k + 1 < n; ++k)
                {
                    const Math::Vec3 quad[4] = {left_v[k], right_v[k], right_v[k + 1], left_v[k + 1]};
                    const float uv[4][2] = {{0.0f, v_coord[k]}, {1.0f, v_coord[k]},
                                            {1.0f, v_coord[k + 1]}, {0.0f, v_coord[k + 1]}};
                    const Math::Color vc[4] = {cols[k], cols[k], cols[k + 1], cols[k + 1]};
                    pushQuadColored(quad, uv, vc, rs_.settings_.transparent_alpha_discard ? 0.002f : 0.f, 1.f);
                    ++rs_.stats_.trail_segments;
                }
                ++rs_.stats_.trails;
            }

            void drawTransparentScene(const std::vector<RenderItem> &items, uint32_t layers = AllSceneLayers)
            {
                auto &od = rs_.stats_.overdraw;
                od = {};
                const bool overdraw_view = rs_.settings_.transparent_overdraw_view &&
                                           (layers & (SceneTransparent | SceneParticles)) != 0;
                od.heatmap_active = overdraw_view;
                auto &analyzer = rs_.overdraw_analyzer_;
                analyzer.reset(target_.width, target_.height);

                transparent_entries_.clear();
                if (transparent_entries_.capacity() < items.size())
                    transparent_entries_.reserve(items.size());
                for (const RenderItem &item : items)
                {
                    if (!(layers & SceneTransparent)) break;
                    if (item.material && item.material != preview_.get() && item.material->usesSurfaceFx() &&
                        dissolved(*item.material)) continue;
                    TransparentEntry e;
                    e.depth = item.depth;
                    e.item = &item;
                    e.stable_id = item.pick_id;
                    e.screen_rect = ScreenOverdrawAnalyzer::projectAABB(view_.view_projection, item.world_bounds);
                    if (e.screen_rect.valid) analyzer.addRawFill(e.screen_rect.areaRatio(), false);
                    transparent_entries_.push_back(e);
                }
                if (world_ && (layers & SceneTransparent) && !rs_.world_sprites_.empty())
                {
                    const auto frustum = Math::Frustum::fromViewProjection(view_.view_projection);
                    for (uint32_t i = 0; i < rs_.world_sprites_.size(); ++i)
                    {
                        const auto &sprite = rs_.world_sprites_[i];
                        if (!sprite.texture || !sprite.sampler || !world_->isAlive(sprite.entity)) continue;
                        const auto *node = world_->getComponent<ECS::TransformComponent>(sprite.entity);
                        if (!node) continue;
                        const auto &m = node->world_matrix;
                        const auto center = m.translation();
                        // Sum of half extents also bounds sheared parent transforms.
                        const float radius = 0.5f * (sprite.size.x * Math::length(m.xAxis()) +
                                                     sprite.size.y * Math::length(m.yAxis()));
                        if (rs_.settings_.frustum_culling && !frustum.intersectsSphere(center, radius)) continue;
                        TransparentEntry entry;
                        entry.depth = Math::length(view_.position - center);
                        entry.stable_id = sprite.entity.id;
                        entry.sprite_index = i;
                        entry.screen_rect = ScreenOverdrawAnalyzer::projectBillboard(view_.view_projection, view_.right, view_.up, center, radius);
                        if (entry.screen_rect.valid) analyzer.addRawFill(entry.screen_rect.areaRatio(), false);
                        transparent_entries_.push_back(entry);
                    }
                }
                bool has_additive_runs = false;
                const float max_screen_size = rs_.settings_.transparent_max_particle_screen_size;
                if (world_ && (layers & SceneParticles))
                {
                    const Math::Frustum frustum = Math::Frustum::fromViewProjection(view_.view_projection);
                    world_->each<ECS::ParticleEmitterComponent>([&](ECS::Entity entity, ECS::ParticleEmitterComponent &emitter)
                    {
                        if (!emitter.enabled || emitter.alive_count == 0) return;
                        RHI::RHITexture *resolved_tex = nullptr;
                        RHI::RHISampler *resolved_sampler = rs_.linear_clamp_;
                        TextureAlphaHull resolved_hull{};
                        BlendPreset resolved_blend = BlendPreset::Alpha;
                        GpuMesh *mesh = nullptr;
                        if (emitter.render_mode == ECS::ParticleRenderMode::Mesh)
                        {
                            mesh = particleMesh(emitter);
                            if (!mesh) return;
                            resolved_blend = emitter.additive || emitter.blend_mode == ECS::BlendMode::Additive
                                ? BlendPreset::Additive : BlendPreset::Alpha;
                        }
                        else resolveEmitterState(emitter, resolved_tex, resolved_sampler, resolved_blend, &resolved_hull);
                        if (emitter.gpu.id)
                        {
                            if (emitter.gpu_failed) return;
                            const Math::Vec3 origin = emitter.emitter_transform.translation();
                            const float life = std::max(0.05f, emitter.lifetime_max);
                            float max_size_mult = 1.0f;
                            for (const auto &k : emitter.size_curve) max_size_mult = std::max(max_size_mult, k.size);
                            const float part_rad = std::max(0.01f, emitter.base_size * max_size_mult) * (mesh ? 0.87f : 0.75f);
                            const float shape_rad = emitter.shape == ECS::EmissionShape::Box
                                ? Math::length(emitter.shape_extents)
                                : (emitter.shape == ECS::EmissionShape::Point ? 0.0f : std::max(0.0f, emitter.shape_radius));
                            const float accel = Math::length(emitter.gravity) + std::fabs(emitter.radial_acceleration) +
                                                std::fabs(emitter.vortex_strength) + std::max(0.0f, emitter.turbulence);
                            const float travel = std::max(0.0f, emitter.speed_max) * life + 0.5f * accel * life * life;
                            const float bound_r = shape_rad + travel + part_rad + 1.0f;
                            if (rs_.settings_.frustum_culling && emitter.turbulence <= 0.0f &&
                                emitter.vortex_strength == 0.0f && emitter.radial_acceleration == 0.0f &&
                                !frustum.intersectsSphere(origin, bound_r))
                            {
                                ++od.culled_frustum;
                                return;
                            }
                            // Estimate per-particle screen area around the emitter for Auto half-res & contributor ranking.
                            const auto sample_rect = ScreenOverdrawAnalyzer::projectBillboard(
                                view_.view_projection, view_.right, view_.up, origin,
                                std::max(0.01f, emitter.base_size * 0.5f));
                            const auto bound_rect = ScreenOverdrawAnalyzer::projectBillboard(
                                view_.view_projection, view_.right, view_.up, origin,
                                std::max(part_rad, shape_rad + std::min(travel * 0.5f, 4.0f)));
                            if (sample_rect.valid)
                                analyzer.addRawFill(sample_rect.areaRatio() * float(emitter.alive_count), !mesh);
                            has_additive_runs = true;
                            TransparentEntry entry;
                            entry.depth = Math::length(view_.position - origin);
                            entry.particle_emitter = &emitter;
                            entry.particle_entity = entity;
                            entry.particle_mesh = mesh;
                            entry.particle_tex = resolved_tex;
                            entry.particle_sampler = resolved_sampler;
                            entry.particle_hull = resolved_hull;
                            entry.particle_blend = resolved_blend;
                            entry.screen_rect = bound_rect.valid ? bound_rect : sample_rect;
                            entry.fade_scale = sample_rect.valid ? sample_rect.areaRatio() : 0.0f; // per-particle area estimate
                            entry.stable_id = entity.id;
                            transparent_entries_.push_back(entry);
                            return;
                        }

                        if (resolved_blend == BlendPreset::Additive) has_additive_runs = true;
                        const size_t limit = std::min<size_t>(emitter.alive_count, emitter.particles.size());
                        for (size_t i = 0; i < limit; ++i)
                        {
                            const ECS::Particle &p = emitter.particles[i];
                            if (!p.alive || p.color.a <= 0.001f || p.size <= 0.0f) continue;
                            if (rs_.settings_.frustum_culling && !frustum.intersectsSphere(p.position, p.size * (mesh ? 0.87f : 0.75f))) continue;
                            const auto srect = ScreenOverdrawAnalyzer::projectBillboard(
                                view_.view_projection, view_.right, view_.up, p.position, p.size * (mesh ? 0.87f : 0.5f));
                            if (!srect.valid || srect.maxDimPx(target_.width, target_.height) < 0.25f)
                            {
                                ++od.culled_subpixel;
                                continue;
                            }
                            analyzer.addRawFill(srect.areaRatio(), !mesh);
                            float fade_scale = 1.0f;
                            if (!mesh && max_screen_size > 0.0f)
                            {
                                const float h_frac = srect.heightFrac();
                                if (h_frac > max_screen_size * 1.5f)
                                {
                                    ++od.culled_near_size;
                                    continue;
                                }
                                if (h_frac > max_screen_size)
                                    fade_scale = std::clamp(1.0f - (h_frac - max_screen_size) / (0.5f * max_screen_size), 0.0f, 1.0f);
                            }
                            TransparentEntry entry;
                            entry.depth = Math::length(view_.position - p.position);
                            entry.particle = &p;
                            entry.particle_entity = entity;
                            entry.particle_emitter = &emitter;
                            entry.particle_mesh = mesh;
                            entry.particle_index = (uint32_t)i;
                            entry.particle_tex = resolved_tex;
                            entry.particle_sampler = resolved_sampler;
                            entry.particle_hull = resolved_hull;
                            entry.particle_blend = resolved_blend;
                            entry.screen_rect = srect;
                            entry.fade_scale = fade_scale;
                            entry.stable_id = p.id;
                            transparent_entries_.push_back(entry);
                        }
                    });
                    world_->each<ECS::TrailRendererComponent>([&](ECS::Entity entity, ECS::TrailRendererComponent &trail)
                    {
                        if (!trail.enabled || trail.points.empty()) return;
                        Math::AABB bounds;
                        for (const auto &pt : trail.points) bounds.expand(pt.position);
                        if (const auto *tc = world_->getComponent<ECS::TransformComponent>(entity))
                            bounds.expand(tc->world_matrix.translation());
                        const float pad = std::max(trail.width_start, trail.width_end);
                        bounds.minPoint -= Math::Vec3(pad);
                        bounds.maxPoint += Math::Vec3(pad);
                        if (rs_.settings_.frustum_culling && bounds.valid && !frustum.intersectsAABB(bounds)) return;
                        RHI::RHITexture *tex = nullptr;
                        RHI::RHISampler *samp = rs_.linear_clamp_;
                        resolveVfxTexture(trail.texture, tex, samp);
                        TransparentEntry entry;
                        entry.depth = Math::length(view_.position - bounds.center());
                        entry.trail = &trail;
                        entry.particle_entity = entity;
                        entry.particle_tex = tex;
                        entry.particle_sampler = samp;
                        entry.particle_blend = trail.blend_mode == ECS::BlendMode::Additive
                                                   ? BlendPreset::Additive : BlendPreset::Alpha;
                        if (entry.particle_blend == BlendPreset::Additive) has_additive_runs = true;
                        entry.screen_rect = ScreenOverdrawAnalyzer::projectAABB(view_.view_projection, bounds);
                        if (entry.screen_rect.valid) analyzer.addRawFill(entry.screen_rect.areaRatio(), false);
                        entry.stable_id = 0x8000000000000000ull | (uint64_t)entity.id;
                        transparent_entries_.push_back(entry);
                    });
                }
                od.transparent_entries = uint32_t(transparent_entries_.size());

                // Resolve half-res billboard particle policy (with hysteresis in Auto mode).
                const bool can_half_res = depth3d_ && target_.owner && target_.depth &&
                                          target_.width >= 4u && target_.height >= 4u &&
                                          rs_.fg_color_depth_layout_ != nullptr;
                bool half_res_active = false;
                if (can_half_res)
                {
                    const auto res_mode = rs_.settings_.transparent_particle_resolution;
                    if (res_mode == TransparentResolution::Half)
                    {
                        half_res_active = true;
                        rs_.auto_half_res_latched_ = true;
                    }
                    else if (res_mode == TransparentResolution::Auto)
                    {
                        float thresh = std::clamp(rs_.settings_.transparent_auto_half_res_fill, 0.25f, 32.f);
                        if (rs_.stats_.quality.effective == EffectTier::Low) thresh *= 0.6f;
                        // Peek particle raw fill accumulated so far.
                        TransparentOverdrawStats peek{};
                        analyzer.finalize(peek);
                        if (!rs_.auto_half_res_latched_ && peek.particle_fill_ratio >= thresh)
                            rs_.auto_half_res_latched_ = true;
                        else if (rs_.auto_half_res_latched_ && peek.particle_fill_ratio < thresh * 0.7f)
                            rs_.auto_half_res_latched_ = false;
                        half_res_active = rs_.auto_half_res_latched_;
                    }
                    else
                    {
                        rs_.auto_half_res_latched_ = false;
                    }
                }
                od.half_res_active = half_res_active;

                // Sort back-to-front first so front-to-back transmittance/budget culling sees exact depth order.
                auto additive = [](const TransparentEntry &entry)
                {
                    return (entry.particle_emitter || entry.trail) && entry.particle_blend == BlendPreset::Additive;
                };
                {
                    auto first = transparent_entries_.begin(), last = transparent_entries_.end();
                    std::stable_sort(first, last, [](const TransparentEntry &a, const TransparentEntry &b)
                    {
                        if (a.depth != b.depth) return a.depth > b.depth;
                        return a.stable_id < b.stable_id;
                    });
                }

                // Optional front-to-back conservative transmittance & layer-budget culling for CPU billboard particles.
                if ((rs_.settings_.transparent_transmittance_cull || rs_.settings_.transparent_overdraw_budget > 0u) &&
                    !transparent_entries_.empty())
                {
                    const bool use_t = rs_.settings_.transparent_transmittance_cull;
                    const uint32_t budget = rs_.settings_.transparent_overdraw_budget;
                    bool any_culled = false;
                    for (size_t idx = transparent_entries_.size(); idx-- > 0;)
                    {
                        auto &e = transparent_entries_[idx];
                        if (!e.particle || !e.particle_emitter || e.particle_mesh) continue;
                        if (use_t && analyzer.occludedByTransmittance(e.screen_rect))
                        {
                            e.culled = true;
                            ++od.culled_occluded;
                            any_culled = true;
                            continue;
                        }
                        if (budget > 0u && analyzer.exceedsLayerBudget(e.screen_rect, budget))
                        {
                            e.culled = true;
                            ++od.culled_budget;
                            any_culled = true;
                            continue;
                        }
                        const float core_op = e.particle_blend == BlendPreset::Alpha
                            ? (e.particle->color.a * e.fade_scale * e.particle_hull.core_alpha) : 0.0f;
                        analyzer.markFrontToBack(e.screen_rect, core_op, budget > 0u);
                    }
                    if (any_culled)
                    {
                        transparent_entries_.erase(
                            std::remove_if(transparent_entries_.begin(), transparent_entries_.end(),
                                           [](const TransparentEntry &e) { return e.culled; }),
                            transparent_entries_.end());
                    }
                }

                // Screen-space disjoint & commutative-additive topological batch coalescing.
                // Preserves exact back-to-front order for every overlapping non-additive pair while
                // collapsing interleaved draw-call and render-pass splits across separate screen regions.
                if (rs_.settings_.transparent_batch_coalescing &&
                    transparent_entries_.size() > 1u && transparent_entries_.size() <= 4096u)
                {
                    auto batchKey = [&](const TransparentEntry &e) -> uint64_t {
                        if (e.item)
                            return 0x1000000000000000ull ^ (uint64_t(uintptr_t(e.item->material)) * 11400714819323198485ull);
                        if (e.sprite_index != UINT32_MAX)
                            return 0x2000000000000000ull ^ uint64_t(uintptr_t(rs_.world_sprites_[e.sprite_index].texture));
                        if (e.trail)
                            return 0x3000000000000000ull ^ (uint64_t(e.particle_blend) << 48) ^ uint64_t(uintptr_t(e.particle_tex));
                        if (e.particle_emitter)
                        {
                            const uint64_t flags = (e.particle_mesh ? 1ull : 0ull) | (!e.particle ? 2ull : 0ull) |
                                                   (uint64_t(e.particle_blend) << 2);
                            const uint64_t soft_q = uint64_t(std::round(e.particle_emitter->soft_distance * 100.f)) & 0xffffull;
                            return 0x4000000000000000ull ^ (flags << 52) ^ (soft_q << 36) ^
                                   (uint64_t(uintptr_t(e.particle_tex)) * 11400714819323198485ull) ^
                                   (uint64_t(e.particle_entity.id) * 14029467366897019727ull);
                        }
                        return 0ull;
                    };
                    auto passGroup = [&](const TransparentEntry &e) -> int {
                        if (half_res_active && e.particle_emitter && !e.particle_mesh) return 1;
                        if (e.particle_emitter && e.particle_emitter->soft_distance > 0.f) return 2;
                        if (e.item && e.item->material && e.item->material != preview_.get() &&
                            e.item->material->usesSurfaceFx() && e.item->material->depth_test &&
                            e.item->material->fx.depth_fade > 0.f) return 2;
                        if (e.trail || e.sprite_index != UINT32_MAX) return 2;
                        return 0;
                    };
                    const size_t n = transparent_entries_.size();
                    std::vector<uint64_t> masks(n), keys(n);
                    std::vector<uint8_t> is_add(n), done(n, 0);
                    std::vector<int> groups(n);
                    uint32_t before_switches = 0;
                    for (size_t i = 0; i < n; ++i)
                    {
                        masks[i] = ScreenOverdrawAnalyzer::screenMask(transparent_entries_[i].screen_rect);
                        keys[i] = batchKey(transparent_entries_[i]);
                        is_add[i] = additive(transparent_entries_[i]) ? 1u : 0u;
                        groups[i] = passGroup(transparent_entries_[i]);
                        if (i > 0 && keys[i] != keys[i - 1]) ++before_switches;
                    }
                    std::vector<TransparentEntry> ordered;
                    ordered.reserve(n);
                    size_t remaining = n;
                    int last_group = -1;
                    while (remaining > 0)
                    {
                        size_t seed = n, first_ready = n;
                        uint64_t b_all = 0, b_non_add = 0;
                        for (size_t i = 0; i < n; ++i)
                        {
                            if (done[i]) continue;
                            const bool ready = is_add[i] ? ((masks[i] & b_non_add) == 0) : ((masks[i] & b_all) == 0);
                            if (ready)
                            {
                                if (first_ready == n) first_ready = i;
                                if (last_group >= 0 && groups[i] == last_group) { seed = i; break; }
                            }
                            b_all |= masks[i];
                            if (!is_add[i]) b_non_add |= masks[i];
                            if (b_all == ~0ull && first_ready != n) break;
                        }
                        if (seed == n) seed = first_ready;
                        if (seed == n)
                            for (size_t i = 0; i < n; ++i) if (!done[i]) { seed = i; break; }
                        const uint64_t cur_key = keys[seed];
                        last_group = groups[seed];
                        b_all = 0; b_non_add = 0;
                        for (size_t i = 0; i < n; ++i)
                        {
                            if (done[i]) continue;
                            if (keys[i] == cur_key)
                            {
                                const bool ready = is_add[i] ? ((masks[i] & b_non_add) == 0) : ((masks[i] & b_all) == 0);
                                if (ready)
                                {
                                    done[i] = 1;
                                    --remaining;
                                    ordered.push_back(transparent_entries_[i]);
                                    continue;
                                }
                            }
                            b_all |= masks[i];
                            if (!is_add[i]) b_non_add |= masks[i];
                            if (b_all == ~0ull) break;
                        }
                    }
                    uint32_t after_switches = 0;
                    for (size_t i = 1; i < ordered.size(); ++i)
                        if (batchKey(ordered[i]) != batchKey(ordered[i - 1])) ++after_switches;
                    if (before_switches > after_switches) od.additive_merged += (before_switches - after_switches);
                    transparent_entries_.swap(ordered);
                }

                // Populate zero-readback tile overdraw stats and contributor rankings.
                for (const auto &e : transparent_entries_)
                {
                    if (e.item)
                    {
                        const auto *m = e.item->material;
                        const std::string nm = world_ ? world_->entityName(e.item->entity) : std::string("Mesh");
                        const bool fx = m && m->usesSurfaceFx();
                        analyzer.addSubmitted(e.screen_rect, 1.f, 1.f, 1u, e.item->entity.id, nm.c_str(),
                                              TransparentKind::Mesh, m && m->blend == MaterialBlend::Additive,
                                              fx && m->fx.depth_fade > 0.f,
                                              (fx && m->fx.distortion > 0.f) || (m && m->transmits(shading_)), false);
                    }
                    else if (e.particle_emitter)
                    {
                        const std::string nm = world_ ? world_->entityName(e.particle_entity) : std::string("Particles");
                        const bool is_mesh = e.particle_mesh != nullptr;
                        const bool use_half = half_res_active && !is_mesh;
                        const bool tight = !is_mesh && rs_.settings_.transparent_tight_billboards &&
                                           e.particle_emitter->sheet_columns <= 1u &&
                                           e.particle_emitter->sheet_rows <= 1u && e.particle_hull.tight();
                        const float area_scale = tight ? e.particle_hull.area_ratio : 1.f;
                        const float res_scale = use_half ? 0.25f : 1.f;
                        if (e.particle)
                        {
                            analyzer.addSubmitted(e.screen_rect, area_scale, res_scale, 1u, e.particle_entity.id, nm.c_str(),
                                                  is_mesh ? TransparentKind::MeshParticle : TransparentKind::Particle,
                                                  e.particle_blend == BlendPreset::Additive,
                                                  e.particle_emitter->soft_distance > 0.f, false, use_half);
                        }
                        else
                        {
                            // GPU emitter: approximate average overlap layers across the emitter screen bounds.
                            const float bound_area = std::max(1e-4f, e.screen_rect.areaRatio());
                            const float est_layers = (e.fade_scale * float(e.particle_emitter->alive_count)) / bound_area;
                            const uint32_t layers_u = std::max(1u, uint32_t(std::round(est_layers)));
                            analyzer.addSubmitted(e.screen_rect, area_scale, res_scale, layers_u, e.particle_entity.id, nm.c_str(),
                                                  is_mesh ? TransparentKind::MeshParticle : TransparentKind::Particle,
                                                  e.particle_blend == BlendPreset::Additive,
                                                  e.particle_emitter->soft_distance > 0.f, false, use_half);
                        }
                    }
                    else if (e.trail)
                    {
                        const std::string nm = world_ ? world_->entityName(e.particle_entity) : std::string("Trail");
                        analyzer.addSubmitted(e.screen_rect, 1.f, 1.f, 1u, e.particle_entity.id, nm.c_str(),
                                              TransparentKind::Trail, e.particle_blend == BlendPreset::Additive,
                                              false, false, false);
                    }
                    else if (e.sprite_index != UINT32_MAX)
                    {
                        const auto &sp = rs_.world_sprites_[e.sprite_index];
                        const std::string nm = world_ ? world_->entityName(sp.entity) : std::string("Sprite");
                        analyzer.addSubmitted(e.screen_rect, 1.f, 1.f, 1u, sp.entity.id, nm.c_str(),
                                              TransparentKind::Sprite, false, false, false, false);
                    }
                }
                analyzer.finalize(od);

                if (overdraw_view) beginOverdrawHeatmap();
                const uint32_t draws_before = rs_.stats_.draw_calls;

                RenderTexturePtr background;
                bool depth_unavailable = false;
                for (size_t i = 0; i < transparent_entries_.size(); ++i)
                {
                    const auto &entry = transparent_entries_[i];
                    auto *emitter = entry.particle_emitter;
                    const auto *m = entry.item ? entry.item->material : nullptr;
                    const bool fx_depth = m && m != preview_.get() && m->usesSurfaceFx() &&
                                          m->depth_test && m->fx.depth_fade > 0.f;
                    const bool batched_quad = entry.trail != nullptr || entry.sprite_index != UINT32_MAX;
                    const bool eligible_half = half_res_active && emitter && !entry.particle_mesh;

                    if (in_half_res_ && !eligible_half) endHalfResParticles();
                    // Keep trails and world sprites inside an active detached-depth pass
                    // (using soft_distance=0 hard depth comparison) to avoid full-screen pass splits.
                    if (!emitter && !fx_depth && !batched_quad) endDepthSampling();

                    if (eligible_half && !in_half_res_ && !depth_unavailable)
                    {
                        if (!beginHalfResParticles())
                        {
                            depth_unavailable = true;
                            if (emitter->soft_distance > 0.f) ++rs_.stats_.particle_depth_fallbacks;
                        }
                    }
                    if (emitter && emitter->soft_distance > 0 && !depth_source_.depth && !depth_unavailable)
                    {
                        if (beginDepthSampling()) ++rs_.stats_.particle_depth_passes;
                        else
                        {
                            depth_unavailable = true;
                            ++rs_.stats_.particle_depth_fallbacks;
                        }
                    }
                    if (entry.particle_mesh)
                    {
                        uint32_t count = 1;
                        if (emitter->gpu.id) count = emitter->alive_count;
                        else
                        {
                            // Only merge consecutive entries. In particular, never
                            // reorder mesh particles across another alpha surface.
                            while (i + count < transparent_entries_.size() &&
                                   transparent_entries_[i + count].particle_emitter == emitter)
                                ++count;
                            if (emitter->trail_enabled)
                            {
                                beginSegment(rs_.white_, rs_.linear_clamp_, true, entry.particle_blend, emitter->soft_distance);
                                for (uint32_t j = 0; j < count; ++j)
                                {
                                    auto &part = transparent_entries_[i + j];
                                    drawParticleTrailRibbon(*emitter, part.particle_index, *part.particle);
                                }
                            }
                            i += count - 1;
                        }
                        drawParticleMesh(&entry, count);
                    }
                    else if (entry.item)
                        drawMeshItem(entry.item->mesh, entry.item->material, entry.item->model, entry.item->normal_matrix,
                                     entry.item->pick_id, entry.item->vertex_buffer_override, entry.item->vertex_buffer_offset,
                                     entry.item->cpu_vertices, entry.item->cpu_vertex_count, &background);
                    else if (entry.particle && entry.particle_emitter)
                        drawParticleResolved(*entry.particle_emitter, entry.particle_index,
                                             *entry.particle, entry.particle_tex,
                                             entry.particle_sampler, entry.particle_blend,
                                             entry.particle_hull, entry.fade_scale);
                    else if (entry.particle_emitter)
                        drawGpuEmitter(*entry.particle_emitter, entry.particle_tex, entry.particle_sampler, entry.particle_hull);
                    else if (entry.trail)
                        drawTrailResolved(entry.particle_entity, *entry.trail, entry.particle_tex,
                                          entry.particle_sampler, entry.particle_blend);
                    else if (entry.sprite_index != UINT32_MAX)
                    {
                        const auto &sprite = rs_.world_sprites_[entry.sprite_index];
                        const auto &m = world_->getComponent<ECS::TransformComponent>(sprite.entity)->world_matrix;
                        quad3D(m, sprite.size, sprite.tint, sprite.billboard, &sprite);
                    }
                }
                endHalfResParticles();
                endDepthSampling();
                flushBatch();
                od.transparent_draws = rs_.stats_.draw_calls - draws_before;
                if (overdraw_mode_) endOverdrawHeatmap();
            }

            void ensureItems()
            {
                if (items_valid_) return;
                if (following_main_ && main_items_)
                {
                    // Re-use the main camera's culled lists.
                    view_opaque_ = mainOpaque();
                    view_transparent_ = mainTransparent();
                }
                else
                {
                    gather(view_, view_opaque_, view_transparent_, false);
                }
                items_valid_ = true;
            }

            struct GaussianDraw
            {
                RHI::RHIBuffer *instances = nullptr;
                uint64_t offset = 0;
                uint32_t count = 0;
                RHI::RHIBuffer *indirect = nullptr;
                uint32_t bucket = 0;
            };
            struct GaussianBatch { GaussianDraw draws[2]; };
            GaussianBatch main_gaussians_;
            uint32_t gaussian_bucket_ = 0;
            bool collected_gaussians_ = false;
            bool prepared_main_gaussians_ = false;

            const std::vector<Gaussian::CloudBatchEntry> &sceneGaussians()
            {
                if (collected_gaussians_ || !world_) return rs_.gaussian_submissions_;
                collected_gaussians_ = true;
                world_->each<ECS::GaussianSplatComponent>([&](ECS::Entity e, const ECS::GaussianSplatComponent &gs)
                {
                    if (!gs.visible || !gs.tree_visible || gs.source_path.empty()) return;
                    std::string error;
                    const auto *cloud = rs_.getOrLoadGaussianCloud(gs.source_path, &error);
                    if (!error.empty()) rs_.stats_.gaussian.diagnostic = error;
                    if (!cloud) return;
                    Gaussian::SplatSettings s;
                    s.size_scale = gs.size_scale;
                    s.opacity_scale = gs.opacity_scale;
                    s.max_screen_radius = gs.max_screen_radius;
                    s.max_splats = gs.max_splats;
                    s.lod_distance = gs.lod_distance;
                    s.large_splat_sigma = gs.large_splat_sigma;
                    s.sort = gs.sort;
                    s.colored = gs.colored;
                    s.anisotropic = gs.anisotropic;
                    s.evaluate_sh = gs.evaluate_sh;
                    s.depth_test = gs.depth_test;
                    s.srgb_to_linear = gs.srgb_to_linear;
                    s.eps2d = gs.eps2d;
                    s.near_plane = gs.near_plane;
                    s.alpha_cutoff = gs.alpha_cutoff;
                    s.max_alpha = gs.max_alpha;
                    s.tint = gs.tint;
                    if (auto *t = world_->getComponent<ECS::TransformComponent>(e)) s.model_matrix = t->world_matrix;
                    rs_.submitGaussianCloud(cloud, s);
                });
                return rs_.gaussian_submissions_;
            }

            void prepareGaussianClouds(const CameraState &camera, float w, float h,
                                       const std::vector<Gaussian::CloudBatchEntry> &sources, GaussianBatch &output)
            {
                if (sources.empty()) return;
                GS_ZONE_N("Gaussian/project and sort");
                flushBatch();
                endPass();

                const auto mode = rs_.settings_.gaussian_compute_mode;
                const bool gpu = mode != GaussianComputeMode::Cpu && rs_.supportsGaussianGpuCompute();
                auto &stats = rs_.stats_.gaussian;
                // Only the depth state requires separate draws. Opacity limits travel
                // with each instance so they cannot partition the depth ordering.
                for (uint32_t i = 0; i < 2; ++i)
                {
                    std::vector<Gaussian::CloudBatchEntry> entries;
                    bool sort = false;
                    for (const auto &e : sources)
                    {
                        if (e.settings.depth_test != (i == 0)) continue;
                        entries.push_back(e);
                        sort |= e.settings.sort;
                    }
                    if (entries.empty()) continue;
                    const char *failure = "Gaussian compute unavailable on this device";
                    if (gpu)
                    {
                        const uint32_t bucket = gaussian_bucket_++;
                        stats.gpu_budget_bytes = rs_.settings_.gaussian_gpu_budget_bytes;
                        if (!stats.gpu_budget_bytes)
                            stats.gpu_budget_bytes = (rs_.quality_device_.mobile ? 128ull : 512ull) << 20;
                        const auto batch = rs_.gaussian_gpu_.prepareBucket(cmd_, camera, w, h,
                            entries.data(), entries.size(), sort, bucket, rs_.stats_.frame_index, stats.gpu_budget_bytes, &stats);
                        failure = batch.diagnostic ? batch.diagnostic : "Gaussian GPU resource or dispatch failure";
                        if (batch.instances)
                        {
                            output.draws[i] = {batch.instances, 0, 0, batch.indirect, bucket};
                            continue;
                        }
                    }
                    if (mode != GaussianComputeMode::Cpu)
                    {
                        const std::string reason = failure;
                        if (mode == GaussianComputeMode::Gpu)
                        {
                            stats.failed = true;
                            stats.diagnostic = reason;
                            return;
                        }
                        if (stats.diagnostic.empty()) stats.diagnostic = reason + " (CPU fallback)";
                    }

                    std::vector<Gaussian::ProjectedSplat> projected;
                    auto &cpu = rs_.graph_splat_renderer_;
                    cpu.projectAndSortBatch(camera, w, h, entries.data(), entries.size(), projected, sort);
                    stats.total += cpu.stats().total;
                    stats.selected += cpu.stats().selected;
                    stats.visible += cpu.stats().visible;
                    stats.project_ms += cpu.stats().project_ms;
                    stats.sort_ms += cpu.stats().sort_ms;
                    if (projected.empty()) continue;
                    const auto vb = rs_.frames_.uploadVertices(projected.data(), projected.size() * sizeof(projected[0]));
                    if (!vb.valid())
                    {
                        stats.failed = true;
                        stats.diagnostic = "Gaussian instance upload failed";
                        return;
                    }
                    output.draws[i] = {vb.buffer, vb.offset, (uint32_t)projected.size()};
                }
            }

            void prepareMainGaussians()
            {
                // A graph with only an independent splat source must not load or project the ECS scene.
                if (!prepared_main_gaussians_)
                {
                    prepareGaussianClouds(main_view_, rs_.stats_.scene_width, rs_.stats_.scene_height,
                                          sceneGaussians(), main_gaussians_);
                    prepared_main_gaussians_ = true;
                }
            }

            void drawGaussianClouds()
            {
                prepareMainGaussians();
                drawGaussianClouds(main_gaussians_);
            }

            void drawGaussianClouds(const GaussianBatch &batch)
            {
                auto &stats = rs_.stats_.gaussian;
                if (stats.failed || !has_target_) return;
                for (uint32_t i = 0; i < 2; ++i)
                {
                    const auto &draw = batch.draws[i];
                    if (!draw.count && !draw.indirect) continue;
                    flushBatch();
                    ensurePass();
                    PipelineKey key;
                    key.vertex_shader = "scene/gaussian_splat.vert";
                    key.fragment_shader = "scene/gaussian_splat.frag";
                    key.vertex_layout = VertexLayoutKind::GaussianSplat;
                    key.topology = RHI::PrimitiveTopology::TriangleStrip;
                    key.cull = RHI::CullMode::None;
                    key.depth_test = i == 0;
                    key.depth_write = false;
                    key.blend = BlendPreset::Premultiplied;
                    key.color_format = target_.color_format;
                    key.depth_format = target_.depth_format;
                    auto *pipeline = rs_.pipelines_.get(key, "gaussian.ewa");
                    if (!pipeline)
                    {
                        stats.failed = true;
                        stats.diagnostic = "Gaussian raster pipeline unavailable";
                        return;
                    }
                    bindPipelineCached(pipeline);
                    bindVertexBufferCached(draw.instances, draw.offset);
                    if (draw.indirect)
                    {
                        cmd_->drawIndirect(draw.indirect, 0, 1, sizeof(RHI::DrawIndirectCommand));
                        rs_.gaussian_gpu_.recordDraw(draw.bucket);
                        ++stats.indirect_draws;
                    }
                    else
                    {
                        cmd_->draw(4, 0, draw.count, 0);
                        stats.drawn += draw.count;
                        rs_.stats_.triangles += 2 * draw.count;
                    }
                    ++rs_.stats_.draw_calls;
                }
            }

            void drawScene(const GaussianBatch *prepared_gaussians = nullptr)
            {
                if (following_main_ && main_items_)
                {
                    drawOpaqueList(mainOpaque(), true);
                    drawTransparentScene(mainTransparent());
                    drawGaussianClouds();
                    return;
                }
                ensureItems();
                GaussianBatch batch;
                if (!prepared_gaussians)
                    prepareGaussianClouds(view_, target_.width, target_.height, sceneGaussians(), batch);
                drawOpaqueList(view_opaque_, gpu_prepared_for_editor_);
                drawTransparentScene(view_transparent_);
                drawGaussianClouds(prepared_gaussians ? *prepared_gaussians : batch);
            }

            void drawEntity(ECS::Entity e)
            {
                if (!world_ || !world_->isAlive(e)) return;
                ECS::MeshComponent *mc = world_->getComponent<ECS::MeshComponent>(e);
                const RenderSystem::EntityMeshBinding *b = rs_.binding(e);
                if (!mc || !mc->model || !b) return;
                std::vector<RenderItem> opaque, transparent;
                uint32_t culled = 0;
                appendEntityItems(e, *mc, *b, view_, nullptr, false, opaque, transparent, culled);
                drawItems(opaque);
                drawItems(transparent);
            }

            void drawSkybox()
            {
                if (!has_target_) return;
                flushBatch();
                ensurePass();
                auto key = PipelineKey::fullscreen("scene/skybox.frag", rs_.skybox_layout_,
                                                    target_.color_format, target_.depth_format, true);
                RHI::RHIPipeline *p = rs_.pipelines_.get(key, "skybox");
                if (!p) return;
                bindPipelineCached(p);
                bindVertexBufferCached(rs_.quad_vb_, 0);
                RHI::RHIDescriptorSet *sets[2] = {scene_set_, rs_.skybox_set_};
                const uint32_t offsets[3] = {view_offset_, lights_offset_, env_offset_};
                cmd_->bindDescriptorSets(p, sets, 2, offsets, 3);
                cmd_->draw(6, 0, 1, 0);
                ++rs_.stats_.draw_calls;
            }

            void drawDebugLines()
            {
                if (rs_.debug_vertices_.empty() || !has_target_) return;
                flushBatch();
                ensurePass();
                PipelineKey key;
                key.vertex_shader = "scene/debug_line.vert";
                key.fragment_shader = "scene/debug_line.frag";
                key.layout = &rs_.line_layout_->desc();
                key.vertex_layout = VertexLayoutKind::Line;
                key.topology = RHI::PrimitiveTopology::LineList;
                key.cull = RHI::CullMode::None;
                key.depth_test = true;
                key.depth_write = false;
                key.color_format = target_.color_format;
                key.depth_format = target_.depth_format;
                RHI::RHIPipeline *p = rs_.pipelines_.get(key, "debug-lines");
                if (!p) return;
                const uint64_t bytes = rs_.debug_vertices_.size() * sizeof(RenderSystem::DebugVertex);
                TransientAllocation vb = rs_.frames_.uploadVertices(rs_.debug_vertices_.data(), bytes);
                if (!vb.valid()) return;
                struct LinePush
                {
                    float mvp[16];
                    float color[4];
                } push;
                std::memcpy(push.mvp, view_.view_projection.m, sizeof(push.mvp));
                push.color[0] = push.color[1] = push.color[2] = push.color[3] = 1.0f;
                bindPipelineCached(p);
                bindVertexBufferCached(vb.buffer, vb.offset);
                cmd_->bindDescriptorSets(p, nullptr, 0, nullptr, 0);
                cmd_->setPushConstants(&push, sizeof(push));
                cmd_->draw((uint32_t)rs_.debug_vertices_.size(), 0, 1, 0);
                ++rs_.stats_.draw_calls;
            }

            //--------------------------------------------------------------
            // Fullscreen blits
            //--------------------------------------------------------------
            RenderTexturePtr scratchFor(const TargetRef &like)
            {
                const auto format = RHI::pixelFormatIsFloat(like.color_format)
                                        ? RHI::PixelFormat::RGBA16_SFLOAT : RHI::PixelFormat::RGBA8_UNORM;
                for (auto &entry : scratch_)
                {
                    const auto &s = entry.texture;
                    if (s->width() == like.width && s->height() == like.height && s->colorFormat() == format)
                    {
                        entry.last_frame = rs_.stats_.frame_index;
                        return s;
                    }
                }
                RenderTexturePtr rt = rs_.createRenderTexture("blit.scratch", like.width, like.height,
                                                              RHI::pixelFormatIsFloat(like.color_format), false);
                if (rt) scratch_.push_back({rt, rs_.stats_.frame_index});
                return rt;
            }

            bool fullscreenEx(RHI::RHITexture *source, uint32_t src_w, uint32_t src_h, PostEffect effect,
                              const Math::Vec4 &params, const Math::Color &tint, bool tonemap,
                              float exposure, float gamma, TonemapMode tm_mode,
                              float vignette, float saturation, bool flip, bool srgb = false)
            {
                if (!source || !has_target_) return false;
                flushBatch();
                ensurePass();
                auto key = PipelineKey::fullscreen("post/effects.frag", rs_.post_layout_,
                                                    target_.color_format, target_.depth_format);
                RHI::RHIPipeline *p = rs_.pipelines_.get(key, "post");
                if (!p) return false;
                PostParamsUBO u;
                u.a = GpuVec4(exposure, gamma, (float)tm_mode, flip ? 1.0f : 0.0f);
                u.b = GpuVec4(vignette, saturation, (float)rs_.time_, (float)effect);
                u.c = GpuVec4(params.x, params.y, params.z, params.w);
                u.d = GpuVec4(1.0f / (float)std::max(1u, src_w), 1.0f / (float)std::max(1u, src_h), tonemap ? 1.0f : 0.0f, srgb ? 1.f : 0.f);
                u.tint = GpuVec4::from(tint);
                const uint32_t offset = rs_.frames_.pushUniform(u);
                RHI::RHIDescriptorSet *set = rs_.textureSet(rs_.post_layout_, source, rs_.linear_clamp_, true);
                if (!set) return false;
                bindPipelineCached(p);
                bindVertexBufferCached(rs_.quad_vb_, 0);
                cmd_->bindDescriptorSets(p, &set, 1, &offset, 1);
                drawPostQuad();
                if (rs_.editor_viewport_output_ && target_ == rs_.editor_viewport_output_->target())
                    editor_resolved_ = true;
                return true;
            }

            void fullscreen(RHI::RHITexture *source, uint32_t src_w, uint32_t src_h, PostEffect effect,
                            const Math::Vec4 &params, const Math::Color &tint, bool tonemap, float vignette, float saturation,
                            bool flip)
            {
                const RenderSettings &s = rs_.settings_;
                fullscreenEx(source, src_w, src_h, effect, params, tint, tonemap,
                             s.exposure, s.gamma, s.tonemap_mode, vignette, saturation, flip);
            }

            void blit(const TargetRef &src, const TargetRef &dst, PostEffect effect, const Math::Vec4 &params,
                      const Math::Color &tint, bool tonemap, float vignette = 0.0f, float saturation = 1.0f)
            {
                if (!src.valid() || !src.color)
                {
                    GEN_LOG_WARN("[CommandBuffer] blit: the source cannot be sampled (backbuffer or invalid target)");
                    return;
                }
                if (!dst.valid()) return;
                TargetRef source = src;
                if (src == dst)
                {
                    // Reading and writing one texture in a pass is undefined:
                    // copy through a scratch target first.
                    RenderTexturePtr tmp = scratchFor(src);
                    if (!tmp) return;
                    setTarget(tmp->target());
                    fullscreen(src.color, src.width, src.height, PostEffect::None, Math::Vec4(1, 1, 0, 0),
                               Math::Color::white(), false, 0.0f, 1.0f, false);
                    source = tmp->target();
                }
                setTarget(dst);
                // Rendered images are bottom-up; flip when the destination is
                // displayed top-down.
                const bool flip = dst.row0_top && !src.row0_top;
                const bool apply_tonemap = tonemap || (src.hdr && !dst.hdr);
                fullscreen(source.color, source.width, source.height, effect, params, tint, apply_tonemap, vignette,
                           saturation, flip);
            }

            //--------------------------------------------------------------
            // Batched primitives
            //--------------------------------------------------------------
            void beginSegment(RHI::RHITexture *tex, RHI::RHISampler *samp, bool is3d,
                              BlendPreset blend = BlendPreset::Alpha, float soft_distance = 0.f)
            {
                if (!tex) { tex = rs_.white_; samp = rs_.linear_clamp_; }
                const bool depth = is3d && depth3d_;
                if (!segments_.empty())
                {
                    Segment &last = segments_.back();
                    if (last.texture == tex && last.sampler == samp && last.is3d == is3d && last.depth_test == depth &&
                        last.blend == blend && last.soft_distance == soft_distance && (!is3d || last_view_serial_ == view_offset_) &&
                        (is3d || last_2d_serial_ == viewport_serial()))
                        return;
                }
                Segment s;
                s.texture = tex;
                s.sampler = samp;
                s.is3d = is3d;
                s.depth_test = depth;
                s.soft_distance = soft_distance;
                s.blend = blend;
                s.first_index = (uint32_t)indices_.size();
                BatchParamsUBO u;
                if (is3d)
                {
                    u.view_proj = GpuMat4::from(view_.view_projection);
                    last_view_serial_ = view_offset_;
                }
                else
                {
                    float x, y, w, h;
                    viewportRect(x, y, w, h);
                    const auto scale = canvasScale();
                    u.view_proj = GpuMat4::from(pixelToClip(x / scale.x, y / scale.y, w / scale.x, h / scale.y, target_.row0_top));
                    last_2d_serial_ = viewport_serial();
                }
                u.params = GpuVec4(0, 0, 0, 0);
                s.matrix_offset = rs_.frames_.pushUniform(u);
                segments_.push_back(s);
            }

            uint64_t viewport_serial() const
            {
                float x, y, w, h;
                viewportRect(x, y, w, h);
                uint64_t v = 0;
                std::memcpy(&v, &w, 4);
                uint32_t hb;
                std::memcpy(&hb, &h, 4);
                return (v << 32) ^ hb ^ ((uint64_t)(uint32_t)x << 16) ^ (uint64_t)(uint32_t)y ^ (uint64_t)target_.row0_top;
            }

            void pushQuad(const Math::Vec3 p[4], const float uv[4][2], const Math::Color &c, float kind, float outline,
                          const Math::Color &oc, float alpha_cutoff = 0.0f, float overdraw_weight = 1.0f)
            {
                const uint32_t base = (uint32_t)vertices_.size();
                for (int i = 0; i < 4; ++i)
                {
                    BatchVertex v;
                    v.position[0] = p[i].x; v.position[1] = p[i].y; v.position[2] = p[i].z;
                    v.uv[0] = uv[i][0]; v.uv[1] = uv[i][1];
                    v.color[0] = c.r; v.color[1] = c.g; v.color[2] = c.b; v.color[3] = c.a;
                    v.params[0] = kind; v.params[1] = outline; v.params[2] = alpha_cutoff; v.params[3] = overdraw_weight;
                    v.outline[0] = oc.r; v.outline[1] = oc.g; v.outline[2] = oc.b; v.outline[3] = oc.a;
                    vertices_.push_back(v);
                }
                const uint32_t idx[6] = {base, base + 1, base + 2, base, base + 2, base + 3};
                indices_.insert(indices_.end(), idx, idx + 6);
                segments_.back().index_count += 6;
                ++rs_.stats_.batched_quads;
            }

            void pushOctagon(const Math::Vec3 p[8], const float uv[8][2], const Math::Color &c,
                             float alpha_cutoff = 0.0f, float overdraw_weight = 1.0f)
            {
                const uint32_t base = (uint32_t)vertices_.size();
                for (int i = 0; i < 8; ++i)
                {
                    BatchVertex v;
                    v.position[0] = p[i].x; v.position[1] = p[i].y; v.position[2] = p[i].z;
                    v.uv[0] = uv[i][0]; v.uv[1] = uv[i][1];
                    v.color[0] = c.r; v.color[1] = c.g; v.color[2] = c.b; v.color[3] = c.a;
                    v.params[0] = 0.0f; v.params[1] = 0.0f; v.params[2] = alpha_cutoff; v.params[3] = overdraw_weight;
                    v.outline[0] = 0.0f; v.outline[1] = 0.0f; v.outline[2] = 0.0f; v.outline[3] = 0.0f;
                    vertices_.push_back(v);
                }
                const uint32_t idx[18] = {
                    base, base + 1, base + 2,
                    base, base + 2, base + 3,
                    base, base + 3, base + 4,
                    base, base + 4, base + 5,
                    base, base + 5, base + 6,
                    base, base + 6, base + 7,
                };
                indices_.insert(indices_.end(), idx, idx + 18);
                segments_.back().index_count += 18;
                ++rs_.stats_.batched_quads;
            }

            void pushQuadColored(const Math::Vec3 p[4], const float uv[4][2], const Math::Color c[4],
                                 float alpha_cutoff = 0.0f, float overdraw_weight = 1.0f)
            {
                const uint32_t base = (uint32_t)vertices_.size();
                for (int i = 0; i < 4; ++i)
                {
                    BatchVertex v;
                    v.position[0] = p[i].x; v.position[1] = p[i].y; v.position[2] = p[i].z;
                    v.uv[0] = uv[i][0]; v.uv[1] = uv[i][1];
                    v.color[0] = c[i].r; v.color[1] = c[i].g; v.color[2] = c[i].b; v.color[3] = c[i].a;
                    v.params[0] = 0.0f; v.params[1] = 0.0f; v.params[2] = alpha_cutoff; v.params[3] = overdraw_weight;
                    v.outline[0] = 0.0f; v.outline[1] = 0.0f; v.outline[2] = 0.0f; v.outline[3] = 0.0f;
                    vertices_.push_back(v);
                }
                const uint32_t idx[6] = {base, base + 1, base + 2, base, base + 2, base + 3};
                indices_.insert(indices_.end(), idx, idx + 6);
                segments_.back().index_count += 6;
                ++rs_.stats_.batched_quads;
            }

            static BlendPreset toBlendPreset(Blend2D blend)
            {
                switch (blend)
                {
                case Blend2D::Additive: return BlendPreset::Additive;
                case Blend2D::Premultiplied: return BlendPreset::Premultiplied;
                case Blend2D::Alpha:
                default: return BlendPreset::Alpha;
                }
            }

            void rect2D(float x, float y, float w, float h, const Math::Color &c, RHI::RHITexture *tex = nullptr,
                        RHI::RHISampler *samp = nullptr, bool flip_v = false, BlendPreset blend = BlendPreset::Alpha)
            {
                beginSegment(tex, samp, false, blend);
                const Math::Vec3 p[4] = {{x, y, 0}, {x + w, y, 0}, {x + w, y + h, 0}, {x, y + h, 0}};
                const float v0 = flip_v ? 1.0f : 0.0f, v1 = flip_v ? 0.0f : 1.0f;
                const float uv[4][2] = {{0, v0}, {1, v0}, {1, v1}, {0, v1}};
                pushQuad(p, uv, c, 0.0f, 0.0f, Math::Color(0, 0, 0, 0));
            }

            void rect2DUV(float x, float y, float w, float h, const Math::Vec2 &uv0, const Math::Vec2 &uv1,
                          const Math::Color &c, RHI::RHITexture *tex, RHI::RHISampler *samp,
                          BlendPreset blend = BlendPreset::Alpha, float rotation_deg = 0.0f)
            {
                beginSegment(tex, samp, false, blend);
                Math::Vec3 p[4];
                if (std::abs(rotation_deg) > 1e-4f)
                {
                    const float cx = x + w * 0.5f, cy = y + h * 0.5f;
                    const float hw = w * 0.5f, hh = h * 0.5f;
                    const float r = rotation_deg * (3.14159265358979323846f / 180.0f);
                    const float cs = std::cos(r), sn = std::sin(r);
                    auto rot = [&](float lx, float ly) {
                        return Math::Vec3(cx + lx * cs - ly * sn, cy + lx * sn + ly * cs, 0.0f);
                    };
                    p[0] = rot(-hw, -hh);
                    p[1] = rot(hw, -hh);
                    p[2] = rot(hw, hh);
                    p[3] = rot(-hw, hh);
                }
                else
                {
                    p[0] = {x, y, 0};
                    p[1] = {x + w, y, 0};
                    p[2] = {x + w, y + h, 0};
                    p[3] = {x, y + h, 0};
                }
                const float uv[4][2] = {{uv0.x, uv0.y}, {uv1.x, uv0.y}, {uv1.x, uv1.y}, {uv0.x, uv1.y}};
                pushQuad(p, uv, c, 0.0f, 0.0f, Math::Color(0, 0, 0, 0));
            }

            void line2D(const Math::Vec2 &a, const Math::Vec2 &b, const Math::Color &c, float thickness)
            {
                Math::Vec2 d = b - a;
                float len = Math::length(d);
                if (len < 1e-5f) return;
                Math::Vec2 n = Math::Vec2(-d.y, d.x) * (0.5f * std::max(0.5f, thickness) / len);
                beginSegment(nullptr, nullptr, false);
                const Math::Vec3 p[4] = {{a.x + n.x, a.y + n.y, 0}, {b.x + n.x, b.y + n.y, 0},
                                         {b.x - n.x, b.y - n.y, 0}, {a.x - n.x, a.y - n.y, 0}};
                const float uv[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
                pushQuad(p, uv, c, 0.0f, 0.0f, Math::Color(0, 0, 0, 0));
            }

            void text2D(const std::string &text, float x, float y, float size, const Math::Color &c, Text::TextAlign align,
                        float outline, const Math::Color &oc)
            {
                Text::Font *font = rs_.font();
                if (!font || text.empty()) return;
                Text::TextLayout layout = font->layout(text, size, align, Text::TextAnchor::Top, true);
                RHI::RHITexture *page = nullptr;
                for (const Text::GlyphQuad &q : layout.quads)
                {
                    if (page != font->atlas(q.page))
                    {
                        page = font->atlas(q.page);
                        beginSegment(page, font->sampler(), false);
                    }
                    const Math::Vec3 p[4] = {{x + q.x0, y + q.y0, 0}, {x + q.x1, y + q.y0, 0},
                                             {x + q.x1, y + q.y1, 0}, {x + q.x0, y + q.y1, 0}};
                    const float uv[4][2] = {{q.u0, q.v0}, {q.u1, q.v0}, {q.u1, q.v1}, {q.u0, q.v1}};
                    pushQuad(p, uv, c, 1.0f, outline, oc);
                }
            }

            void quad3D(const Math::Mat4 &transform, const Math::Vec2 &size, const Math::Color &c, bool billboard,
                        const RenderSystem::WorldSprite *sprite = nullptr)
            {
                if (sprite)
                {
                    const bool previous_depth = depth3d_;
                    depth3d_ = sprite->depth_test && target_.depth_format != RHI::PixelFormat::Undefined;
                    beginSegment(sprite->texture, sprite->sampler, true);
                    depth3d_ = previous_depth;
                }
                else beginSegment(nullptr, nullptr, true);
                const float hw = size.x * 0.5f, hh = size.y * 0.5f;
                Math::Vec3 p[4];
                if (billboard)
                {
                    const Math::Vec3 o = transform.translation();
                    const Math::Vec3 r = view_.right * (sprite ? hw * Math::length(transform.xAxis()) : hw);
                    const Math::Vec3 u = view_.up * (sprite ? hh * Math::length(transform.yAxis()) : hh);
                    p[0] = o - r + u; p[1] = o + r + u; p[2] = o + r - u; p[3] = o - r - u;
                }
                else
                {
                    p[0] = transform.transformPoint(Math::Vec3(-hw, hh, 0));
                    p[1] = transform.transformPoint(Math::Vec3(hw, hh, 0));
                    p[2] = transform.transformPoint(Math::Vec3(hw, -hh, 0));
                    p[3] = transform.transformPoint(Math::Vec3(-hw, -hh, 0));
                }
                const auto rect = sprite ? sprite->uv : Math::Vec4(0, 0, 1, 1);
                const float uv[4][2] = {{rect.x, rect.y}, {rect.z, rect.y}, {rect.z, rect.w}, {rect.x, rect.w}};
                pushQuad(p, uv, c, 0.0f, 0.0f, Math::Color(0, 0, 0, 0));
            }

            void line3D(const Math::Vec3 &a, const Math::Vec3 &b, const Math::Color &c, float thickness)
            {
                Math::Vec3 d = b - a;
                if (Math::lengthSquared(d) < 1e-12f) return;
                Math::Vec3 to_eye = view_.position - (a + b) * 0.5f;
                Math::Vec3 side = Math::cross(d, to_eye);
                if (Math::lengthSquared(side) < 1e-12f) side = Math::cross(d, view_.up);
                side = Math::normalize(side) * (0.5f * thickness);
                beginSegment(nullptr, nullptr, true);
                const Math::Vec3 p[4] = {a + side, b + side, b - side, a - side};
                const float uv[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
                pushQuad(p, uv, c, 0.0f, 0.0f, Math::Color(0, 0, 0, 0));
            }

            void text3D(const std::string &text, const Math::Mat4 &transform, float size, const Math::Color &c,
                        bool billboard, Text::TextAlign align, float outline, const Math::Color &oc)
            {
                Text::Font *font = rs_.font();
                if (!font || text.empty()) return;
                Text::TextLayout layout = font->layout(text, size, align, Text::TextAnchor::Middle, false);
                RHI::RHITexture *page = nullptr;
                const Math::Vec3 o = transform.translation();
                for (const Text::GlyphQuad &q : layout.quads)
                {
                    if (page != font->atlas(q.page))
                    {
                        page = font->atlas(q.page);
                        beginSegment(page, font->sampler(), true);
                    }
                    Math::Vec3 p[4];
                    const float xs[4] = {q.x0, q.x1, q.x1, q.x0};
                    const float ys[4] = {q.y0, q.y0, q.y1, q.y1};
                    for (int i = 0; i < 4; ++i)
                    {
                        if (billboard) p[i] = o + view_.right * xs[i] + view_.up * ys[i];
                        else p[i] = transform.transformPoint(Math::Vec3(xs[i], ys[i], 0.0f));
                    }
                    const float uv[4][2] = {{q.u0, q.v0}, {q.u1, q.v0}, {q.u1, q.v1}, {q.u0, q.v1}};
                    pushQuad(p, uv, c, 1.0f, outline, oc);
                }
            }

            void flushBatch()
            {
                if (segments_.empty() || flushing_) return;
                flushing_ = true;
                if (!vertices_.empty() && has_target_)
                {
                    rs_.font_.uploadPending();
                    ensurePass();
                    TransientAllocation vb = rs_.frames_.uploadVertices(vertices_.data(), vertices_.size() * sizeof(BatchVertex));
                    TransientAllocation ib = rs_.frames_.uploadVertices(indices_.data(), indices_.size() * sizeof(uint32_t));
                    if (vb.valid() && ib.valid())
                    {
                        for (const Segment &s : segments_)
                        {
                            if (!s.index_count) continue;
                            const bool soft = depth_source_.depth != nullptr;
                            auto key = soft ? rs_.particleKey(target_, s.depth_test, s.blend, {true, false, false}, overdraw_mode_)
                                            : rs_.batchKey(target_, s.depth_test, s.blend, overdraw_mode_);
                            if (!key.layout) continue;
                            RHI::RHIPipeline *p = rs_.pipelines_.get(key, "batch");
                            auto *set = rs_.particleDepthSet(s.texture, s.sampler, depth_source_.depth);
                            if (!p || !set) continue;
                            bindPipelineCached(p);
                            bindVertexBufferCached(vb.buffer, vb.offset);
                            bindIndexBufferCached(ib.buffer, RHI::IndexType::UInt32, ib.offset);
                            uint32_t offsets[] = {s.matrix_offset, soft ? particleDepthOffset(s.soft_distance) : 0};
                            cmd_->bindDescriptorSets(p, &set, 1, offsets, soft ? 2 : 1);
                            cmd_->drawIndexed(s.index_count, s.first_index, 0, 1, 0);
                            ++rs_.stats_.draw_calls;
                        }
                    }
                }
                vertices_.clear();
                indices_.clear();
                segments_.clear();
                flushing_ = false;
            }

            //--------------------------------------------------------------
            // Text components
            //--------------------------------------------------------------
            void drawTextComponents(bool screen_space)
            {
                if (!world_ || !rs_.settings_.draw_text_components || !rs_.font()) return;
                world_->each<ECS::TextComponent>([&](ECS::Entity e, ECS::TextComponent &tc)
                {
                    if (!tc.visible || tc.text.empty() || tc.screen_space != screen_space) return;
                    ECS::TransformComponent *t = world_->getComponent<ECS::TransformComponent>(e);
                    Math::Mat4 m = t ? t->world_matrix : Math::Mat4::identity();
                    const Text::TextAlign align = (Text::TextAlign)std::min(2u, tc.align);
                    if (!screen_space)
                    {
                        Math::Mat4 placed = m * Math::Mat4::translate(tc.offset);
                        const bool keep = depth3d_;
                        depth3d_ = tc.depth_test;
                        text3D(tc.text, placed, tc.size, tc.color, tc.billboard, align, tc.outline, tc.outline_color);
                        depth3d_ = keep;
                        return;
                    }
                    Math::Vec4 clip = main_view_.view_projection * Math::Vec4(m.translation(), 1.0f);
                    if (clip.w <= 1e-4f) return;
                    const float nx = clip.x / clip.w, ny = clip.y / clip.w;
                    const auto scale = canvasScale();
                    const float sx = (nx * 0.5f + 0.5f) * target_.width / scale.x + tc.offset.x;
                    const float sy = (1.0f - (ny * 0.5f + 0.5f)) * target_.height / scale.y + tc.offset.y;
                    Text::Font *font = rs_.font();
                    Math::Vec2 extent = font->measure(tc.text, tc.size);
                    text2D(tc.text, sx, sy - extent.y * 0.5f, tc.size, tc.color, align, tc.outline, tc.outline_color);
                });
            }

            //--------------------------------------------------------------
            // CommandBuffer execution
            //--------------------------------------------------------------
            void execute(const CommandBuffer &cb, const TargetRef &default_target, const CameraState *prepared_view = nullptr)
            {
                const std::string *previous_buffer = buffer_name_;
                if (inspecting_) endPass();
                if (inspecting_ || Profile::current) buffer_name_ = &cb.name();
                GaussianBatch editor_gaussians;
                if (prepared_view)
                {
                    // editorViewportCamera validated one scene draw and its target.
                    // Keep compute outside the pass that clears and draws the viewport.
                    const auto &rt = cb.commands().front().target.texture;
                    prepareGaussianClouds(*prepared_view, rt->width(), rt->height(), sceneGaussians(), editor_gaussians);
                }
                else
                {
                    setTarget(default_target);
                    setMainView();
                }
                custom_viewport_ = false;
                custom_scissor_ = false;
                depth3d_ = true;
                ++rs_.stats_.command_buffers;
                for (const DrawCommand &c : cb.commands())
                {
                    ++rs_.stats_.commands;
                    if (prepared_view && c.type == DrawCommand::Type::SetViewProjection)
                    {
                        // The validated editor stream has a single view. Keep the
                        // same culled lists and skinned vertex slices used by its shadows.
                        setView(*prepared_view, false);
                        items_valid_ = true;
                    }
                    else if (prepared_view && c.type == DrawCommand::Type::DrawScene)
                        drawScene(&editor_gaussians);
                    else run(c);
                }
                flushBatch();
                if (inspecting_) endPass();
                buffer_name_ = previous_buffer;
            }

            void run(const DrawCommand &c)
            {
                using T = DrawCommand::Type;
                switch (c.type)
                {
                case T::SetRenderTarget:
                {
                    TargetRef t = resolve(c.target);
                    if (!t.valid())
                    {
                        GEN_LOG_WARN("[CommandBuffer] setRenderTarget: invalid target");
                        return;
                    }
                    setTarget(t);
                    break;
                }
                case T::ClearRenderTarget: clearTarget(c.b0, c.c0, c.b1, c.f0); break;
                case T::SetViewport:
                {
                    const auto scale = canvasScale();
                    setViewport(c.v0.x * scale.x, c.v0.y * scale.y, c.v0.z * scale.x, c.v0.w * scale.y);
                    break;
                }
                case T::ResetViewport: resetViewport(); break;
                case T::SetScissor:
                {
                    const auto scale = canvasScale();
                    setScissor(c.v0.x * scale.x, c.v0.y * scale.y, c.v0.z * scale.x, c.v0.w * scale.y);
                    break;
                }
                case T::ResetScissor: resetScissor(); break;
                case T::SetViewProjection: setView(viewFromMatrices(c.m0, c.m1), false); break;
                case T::SetCamera:
                    setLookAt(Math::Vec3(c.v0.x, c.v0.y, c.v0.z), Math::Vec3(c.v1.x, c.v1.y, c.v1.z), c.f0, c.f1, c.f2);
                    break;
                case T::SetCameraEntity: setCameraEntity(c.entity); break;
                case T::ResetCamera: setMainView(); break;
                case T::SetDepthTest3D:
                    flushBatch();
                    depth3d_ = c.b0;
                    break;
                case T::DrawMesh:
                {
                    GpuMesh *mesh = rs_.scene_->mesh(c.u0);
                    if (!mesh) return;
                    Material *m = c.material ? c.material.get() : rs_.scene_->material(mesh->material_index);
                    if (!m) m = rs_.scene_->defaultMaterial();
                    if (m->owner != rs_.scene_.get()) rs_.scene_->addMaterial(c.material);
                    drawMeshItem(mesh, m, c.m0, c.m0.normalMatrix(), 0);
                    break;
                }
                case T::DrawEntity: drawEntity(c.entity); break;
                case T::DrawScene: drawScene(); break;
                case T::DrawSkybox: drawSkybox(); break;
                case T::Blit:
                    blit(resolve(c.source), resolve(c.target), (PostEffect)c.u0, c.v1, c.c1, c.b0);
                    break;
                case T::DrawRect: rect2D(c.v0.x, c.v0.y, c.v0.z, c.v0.w, c.c0); break;
                case T::DrawLine2D: line2D(Math::Vec2(c.v0.x, c.v0.y), Math::Vec2(c.v0.z, c.v0.w), c.c0, c.f0); break;
                case T::DrawImage:
                {
                    const BlendPreset blend = toBlendPreset(static_cast<Blend2D>(c.u0));
                    if (c.raw_texture)
                    {
                        rect2D(c.v0.x, c.v0.y, c.v0.z, c.v0.w, c.c0, c.raw_texture,
                               c.raw_sampler ? c.raw_sampler : rs_.linear_clamp_, c.flip_v, blend);
                        break;
                    }
                    TargetRef src = resolve(c.source);
                    if (!src.color) return;
                    RHI::RHISampler *samp = c.source.texture ? c.source.texture->sampler() : rs_.linear_clamp_;
                    rect2D(c.v0.x, c.v0.y, c.v0.z, c.v0.w, c.c0, src.color, samp, !src.row0_top, blend);
                    break;
                }
                case T::DrawSprite:
                    if (c.raw_texture)
                        rect2DUV(c.v0.x, c.v0.y, c.v0.z, c.v0.w, Math::Vec2(c.v1.x, c.v1.y),
                                 Math::Vec2(c.v1.z, c.v1.w), c.c0, c.raw_texture,
                                 c.raw_sampler ? c.raw_sampler : rs_.linear_clamp_,
                                 toBlendPreset(static_cast<Blend2D>(c.u0)), c.f0);
                    break;
                case T::DrawTexture:
                    if (!c.text.empty() && rs_.scene_)
                    {
                        Render::GpuTexture tex = rs_.scene_->textures().acquirePath(c.text, c.b0);
                        if (tex.valid())
                            rect2DUV(c.v0.x, c.v0.y, c.v0.z, c.v0.w, Math::Vec2(c.v1.x, c.v1.y),
                                     Math::Vec2(c.v1.z, c.v1.w), c.c0, tex.texture,
                                     tex.sampler ? tex.sampler : rs_.linear_clamp_,
                                     toBlendPreset(static_cast<Blend2D>(c.u0)), c.f0);
                    }
                    break;
                case T::DrawText:
                    text2D(c.text, c.v0.x, c.v0.y, c.f0, c.c0, (Text::TextAlign)c.u0, c.f1, c.c1);
                    break;
                case T::DrawLine3D:
                    line3D(Math::Vec3(c.v0.x, c.v0.y, c.v0.z), Math::Vec3(c.v1.x, c.v1.y, c.v1.z), c.c0, c.f0);
                    break;
                case T::DrawQuad3D: quad3D(c.m0, Math::Vec2(c.v0.x, c.v0.y), c.c0, c.b1); break;
                case T::DrawText3D: text3D(c.text, c.m0, c.f0, c.c0, c.b1, (Text::TextAlign)c.u0, c.f1, c.c1); break;
                case T::ExecuteEvent:
                {
                    const CameraEvent ev = static_cast<CameraEvent>(c.u0);
                    if (ev == CameraEvent::BeforeScene || ev >= CameraEvent::Count || executing_nested_event_) break;
                    TargetRef dst = resolve(c.target);
                    if (!dst.valid()) break;
                    flushBatch();
                    executing_nested_event_ = true;
                    runEvent(ev, dst);
                    executing_nested_event_ = false;
                    setTarget(dst);
                    break;
                }
                }
            }

            //--------------------------------------------------------------
            // Frame programs
            //--------------------------------------------------------------
            void runEvent(CameraEvent e, const TargetRef &default_target, bool explicit_node = false)
            {
                if (graph_events_[(size_t)e] && !explicit_node) return;
                // Media follows the AfterPost destination, including an explicit
                // graph node. Within each event, injected still precedes immediate.
                if (e == CameraEvent::AfterPost && !rs_.world_2d_.empty())
                    execute(rs_.world_2d_, default_target);
                if (e == CameraEvent::AfterPost && !rs_.screen_media_.empty())
                    execute(rs_.screen_media_, default_target);
                if (e == CameraEvent::Overlay && !rs_.ui_canvas_.empty())
                    execute(rs_.ui_canvas_, default_target);
                for (const CommandBufferPtr &cb : rs_.injected_[(size_t)e])
                    if (cb && !cb->empty()) execute(*cb, default_target);
                const CommandBuffer &imm = rs_.immediate_[(size_t)e];
                if (!imm.empty()) execute(imm, default_target);
            }

            // An explicit graph layer takes the lower, otherwise implicit layers
            // with it. Never paint those again over the resolved graph output.
            void drawThroughScreenText(const TargetRef &target)
            {
                if (!rs_.suppressPresentOverlays()) runEvent(CameraEvent::AfterPost, target);
                setTarget(target);
                setMainView();
                if (rs_.settings_.pipeline_mode != PipelineMode::Custom) drawTextComponents(true);
            }

            void drawThroughOverlay(const TargetRef &target)
            {
                if (!graph_screen_text_ && !rs_.suppressPresentOverlays()) drawThroughScreenText(target);
                runEvent(CameraEvent::Overlay, target, true);
                flushBatch();
            }

            void presentOverlays()
            {
                if (!rs_.suppressPresentOverlays() && !graph_events_[(size_t)CameraEvent::Overlay])
                    drawThroughOverlay(present_);
            }

            void setDisplayTransfer(FgParamsUBO &u) const
            {
                u.p2.w = graph_gamma_;
                u.p3.y = present_.row0_top ? 1.f : 0.f;
                u.p5.x = graph_srgb_ ? 2.f : 1.f;
            }

            void drawPostQuad()
            {
                cmd_->draw(6, 0, 1, 0);
                ++rs_.stats_.draw_calls;
                ++rs_.stats_.post.draws;
                rs_.stats_.post.write_bytes += RHI::textureLevelBytes(target_.color_format, target_.width, target_.height);
            }

            uint32_t pushFgParams(FgParamsUBO &u)
            {
                u.inv_projection = GpuMat4::from(main_view_.projection.inversed());
                u.projection = GpuMat4::from(main_view_.projection);
                return rs_.frames_.pushUniform(u);
            }

            void drawEffect(const TargetRef &dst, const char *fragment, RHI::RHIDescriptorSet *set,
                            uint32_t offset, RHI::RHIResourceLayout *layout)
            {
                if (!dst.valid() || !set || !layout) return;
                setTarget(dst);
                clearTarget(true, Math::Color(0, 0, 0, 1), dst == present_, 1.f);
                auto key = PipelineKey::fullscreen(fragment, layout,
                                                    dst.color_format, dst.depth_format);
                auto *pipe = rs_.pipelines_.get(key, "fg.effect");
                if (pipe)
                {
                    bindPipelineCached(pipe);
                    bindVertexBufferCached(rs_.quad_vb_, 0);
                    cmd_->bindDescriptorSets(pipe, &set, 1, &offset, 1);
                    drawPostQuad();
                }
                if (dst != present_) endPass(); // leave the display open for overlays
            }

            void addHalfBlur(FrameGraph::FrameGraph &graph, FrameGraph::ResourceId image,
                             FrameGraph::ResourceId scratch, const RenderTexturePtr &dst,
                             float radius, const std::string &prefix, bool visual = false)
            {
                // read() captures the latest writer. raw -> scratch -> image
                // therefore has two distinct versions of the same attachment.
                graph.addPass(prefix + (visual ? ".blurH" : "_blur_h")).read(image)
                    .write(scratch, FrameGraph::Access::ColorWrite)
                    .execute([this, dst, radius](const FrameGraph::ExecuteContext &)
                    {
                        FgParamsUBO u{};
                        u.p2.x = radius / dst->width();
                        drawEffect(rs_.fg_temp_a_->target(), "post/fg_blur.frag",
                                   rs_.fgSingleSet(rs_.fg_single_layout_, dst->color()),
                                   rs_.frames_.pushUniform(u), rs_.fg_single_layout_);
                    });
                graph.addPass(prefix + (visual ? ".blurV" : "_blur_v")).read(scratch)
                    .write(image, FrameGraph::Access::ColorWrite)
                    .execute([this, dst, radius](const FrameGraph::ExecuteContext &)
                    {
                        FgParamsUBO u{};
                        u.p2.y = radius / dst->height();
                        drawEffect(dst->target(), "post/fg_blur.frag",
                                   rs_.fgSingleSet(rs_.fg_single_layout_, rs_.fg_temp_a_->color()),
                                   rs_.frames_.pushUniform(u), rs_.fg_single_layout_);
                    });
            }

            void frameGraph();
            void executePipelineGraph();

            bool drawShadowMap(const TargetRef &target, const CascadeShadowData &csm, const std::vector<RenderItem> &items)
            {
                setTarget(target);
                clearTarget(true, Math::Color::white(), true, 1.0f);
                auto key = rs_.shadowKey(target);
                RHI::RHIPipeline *p = rs_.pipelines_.get(key, "shadow-depth");
                if (p)
                {
                    struct ShadowPC { float vp[16]; float model[16]; } pc{};
                    const uint32_t cascade_count = std::clamp(csm.cascade_count, 1u, kMaxShadowCascades);
                    for (uint32_t c = 0; c < cascade_count; ++c)
                    {
                        const Math::Vec4 &avp = csm.atlas_viewports[c];
                        // Row-space viewport (y=0 -> v=0) matches atlas_uv across all 4 backends.
                        cmd_->setViewport(RHI::Viewport{avp.x, avp.y, avp.z, avp.w, 0.0f, 1.0f});
                        cmd_->setScissor(RHI::Rect2D{(int32_t)avp.x, (int32_t)avp.y,
                                                     (uint32_t)std::max(1.0f, avp.z),
                                                     (uint32_t)std::max(1.0f, avp.w)});
                        const bool use_ind = gpu_shadow_views_[c].valid && gpu_plan_.hasBatches();
                        if (use_ind)
                        {
                            const uint32_t sh_draws = rs_.gpu_driven_.drawShadowBatches(
                                cmd_, gpu_plan_, gpu_shadow_views_[c], csm.matrices[c],
                                target.color_format, target.depth_format);
                            resetBoundState();
                            rs_.stats_.draw_calls += sh_draws;
                            rs_.stats_.gpu_driven_shadow_indirect_draws += sh_draws;
                        }
                        const std::vector<RenderItem> &rem = use_ind ? gpu_plan_.fallback_items : items;
                        if (rem.empty()) continue;
                        std::memcpy(pc.vp, csm.matrices[c].m, sizeof(pc.vp));
                        const Math::Frustum cascade_frustum = Math::Frustum::fromViewProjection(csm.matrices[c]);
                        for (const RenderItem &it : rem)
                        {
                            GpuMesh *mesh = it.mesh;
                            if (!mesh) continue;
                            if (it.world_bounds.valid && !cascade_frustum.intersectsAABB(it.world_bounds)) continue;
                            const Material *m = it.material;
                            if (m && m != preview_.get() && m->usesSurfaceLayer() && m->fx.dissolve > 0.f)
                            {
                                if (dissolved(*m)) continue;
                                auto *set = rs_.surfaceLayerSet(true);
                                auto *layer = set ? rs_.pipelines_.get(rs_.shadowKey(target, true), "shadow-layer") : nullptr;
                                if (!layer) continue;
                                bindPipelineCached(layer);
                                const auto offset = rs_.frames_.pushUniform(surfaceParams(m->fx, false, false));
                                cmd_->bindDescriptorSets(layer, &set, 1, &offset, 1);
                                ++rs_.stats_.surface_layer_shadow_draws;
                            }
                            else bindPipelineCached(p);
                            std::memcpy(pc.model, it.model.m, sizeof(pc.model));
                            RHI::RHIBuffer *vb = it.vertex_buffer_override;
                            uint64_t vb_offset = it.vertex_buffer_offset;
                            if (it.cpu_vertices && it.cpu_vertex_count)
                            {
                                TransientAllocation dynamic = rs_.frames_.uploadVertices(
                                    it.cpu_vertices, it.cpu_vertex_count * sizeof(Vertex));
                                if (!dynamic.valid()) continue;
                                vb = dynamic.buffer;
                                vb_offset = dynamic.offset;
                            }
                            if (!vb)
                                vb = mesh->use_animated_vertex_buffer && mesh->animated_vertex_buffer
                                    ? mesh->animated_vertex_buffer : mesh->vertex_buffer;
                            bindVertexBufferCached(vb, vb_offset);
                            bindIndexBufferCached(mesh->index_buffer, mesh->index_type, 0);
                            cmd_->setPushConstants(&pc, sizeof(pc));
                            cmd_->drawIndexed(mesh->index_count, 0, 0, 1, 0);
                            ++rs_.stats_.draw_calls;
                        }
                    }
                }
                endPass();
                return p != nullptr;
            }

            void beginAtmosphere()
            {
                const auto &s = rs_.settings_;
                bool enabled = s.pipeline_mode != PipelineMode::Custom;
                collect_probes_ = enabled && s.ddgi && s.ddgi_strength>0.f;
                atmosphere_enabled_ = collect_probes_ || (enabled && ((s.volume_fog && s.fog_density>0.f) ||
                                                                      (s.volume_clouds && s.cloud_cover>0.f)));
                if (rs_.wind_revision_ != world_->clearRevision())
                {
                    rs_.wind_revision_ = world_->clearRevision();
                    rs_.wind_offset_ = 0;
                }
                if (atmosphere_enabled_) rs_.wind_offset_ += dt_*std::clamp(s.cloud_speed,-1.f,1.f);
                else rs_.atmosphere_target_.reset();
                if (!collect_probes_) { rs_.volume_.reset(); return; }
                if (!rs_.volume_) rs_.volume_ = std::make_unique<IrradianceVolume>();
                rs_.volume_->begin(world_->clearRevision(),s.probe_center,s.probe_spacing);
                world_->each<ECS::Terrain3DComponent>([&](ECS::Entity, ECS::Terrain3DComponent &t) {
                    if (!t.enabled || !t.tree_visible) return;
                    for (const auto &entry : t.resident)
                        if (entry.second.visible)
                        {
                            const auto &tile = entry.second.tile;
                            rs_.volume_->add(std::shared_ptr<const MeshData>(tile,&tile->surface),
                                             Math::Mat4::identity(),Math::Vec3(.28f,.43f,.16f),Math::Vec3(0.f));
                        }
                });
            }

            bool prepareAtmosphere(const TargetRef &camera)
            {
                if (!atmosphere_enabled_ || !camera.depth || !camera.color) return false;
                auto &dst = rs_.atmosphere_target_;
                if (!dst) dst = rs_.createRenderTexture("Atmosphere + DDGI",camera.width,camera.height,true,false);
                else if ((dst->width()!=camera.width || dst->height()!=camera.height) &&
                         !dst->resizeDeferred(camera.width,camera.height,cmd_)) return false;
                if (!dst || !dst->valid()) return false;
                atmosphere_set_ = rs_.atmosphereSet(camera.color,camera.depth);
                if (!atmosphere_set_) return false;
                auto key = PipelineKey::fullscreen(rs_.stats_.quality.atmosphereShader(), rs_.atmosphere_layout_,
                                                    dst->target().color_format, dst->target().depth_format);
                atmosphere_pipe_ = rs_.pipelines_.get(key,"atmosphere");
                return atmosphere_pipe_ != nullptr;
            }

            void resolveAtmosphere(const TargetRef &camera)
            {
                GS_ZONE_N("Atmosphere/resolve");
                const auto &s = rs_.settings_;
                AtmosphereUBO u{};
                u.inv_vp = GpuMat4::from(main_view_.inv_view_projection);
                u.eye_clip = GpuVec4::from(main_view_.position,main_view_.depth_zero_to_one?1.f:0.f);
                if (rs_.volume_)
                {
                    u.probes = rs_.volume_->data();
                    u.grid = GpuVec4::from(rs_.volume_->origin(),rs_.volume_->spacing());
                }
                const auto steps = std::clamp(s.volume_steps, 6u, rs_.stats_.quality.limits.volume_steps);
                u.params = GpuVec4(rs_.stats_.atmosphere.probes?std::clamp(s.ddgi_strength,0.f,5.f):0.f,
                                   s.volume_fog?std::clamp(s.fog_density,0.f,.25f):0.f,
                                   s.volume_clouds?std::clamp(s.cloud_cover,0.f,1.f):0.f, float(steps));
                if (u.params.y > 0 || u.params.z > 0) rs_.stats_.volume_steps = steps;
                u.layer = GpuVec4(s.cloud_base,float(rs_.wind_offset_),main_view_.orthographic?1.f:0.f,s.fog_height);
                u.sun = sun_;
                u.light_color = sun_color_;
                const uint32_t off = rs_.frames_.pushUniform(u);
                if (camera.depth->currentLayout()!=RHI::TextureLayout::ShaderReadOnlyOptimal)
                {
                    RHI::TextureBarrier b;
                    b.texture = camera.depth;
                    b.old_layout = camera.depth->currentLayout();
                    b.new_layout = RHI::TextureLayout::ShaderReadOnlyOptimal;
                    cmd_->pipelineBarrier(&b,1);
                }
                setTarget(rs_.atmosphere_target_->target());
                clearTarget(true,Math::Color::black(),false,1.f);
                ensurePass();
                bindPipelineCached(atmosphere_pipe_);
                bindVertexBufferCached(rs_.quad_vb_,0);
                cmd_->bindDescriptorSets(atmosphere_pipe_,&atmosphere_set_,1,&off,1);
                drawPostQuad();
                rs_.stats_.atmosphere.active = true;
                endPass();
            }

            void addAtmosphere(FrameGraph::FrameGraph &graph, const TargetRef &camera,
                               FrameGraph::ResourceId &hdr, FrameGraph::ResourceId depth, RHI::RHITexture *&color)
            {
                if (!prepareAtmosphere(camera)) return;
                color = rs_.atmosphere_target_->color();
                const auto out = graph.importTexture("atmosphere_hdr",color);
                graph.addPass("Atmosphere + DDGI").read(hdr,FrameGraph::Access::Sample)
                    .read(depth,FrameGraph::Access::Sample).write(out,FrameGraph::Access::ColorWrite)
                    .execute([this,camera](const FrameGraph::ExecuteContext &) { resolveAtmosphere(camera); });
                hdr = out;
            }

            void resolveTaaInto(const RenderTexturePtr &dst, const RenderTexturePtr &prev,
                                RHI::RHITexture *src_hdr, RHI::RHITexture *src_depth,
                                float blend, float variance_gamma, float sharpen)
            {
                if (!dst || !dst->valid() || !src_hdr || !src_depth || !rs_.fg_color_depth_layout_) return;
                const uint32_t w = dst->width();
                const uint32_t h = dst->height();
                FgParamsUBO u{};
                u.inv_projection = GpuMat4::from(unjittered_main_view_.inv_view_projection);
                u.projection = GpuMat4::from(rs_.taa_history_valid_ ? rs_.taa_prev_vp_
                                                                    : unjittered_main_view_.view_projection);
                u.p0 = GpuVec4(1.0f / (float)std::max(1u, w), 1.0f / (float)std::max(1u, h),
                               unjittered_main_view_.near_plane, unjittered_main_view_.far_plane);
                u.p1 = GpuVec4(std::clamp(blend, 0.0f, 0.96f),
                               std::clamp(variance_gamma, 0.5f, 3.0f),
                               std::clamp(sharpen, 0.0f, 0.5f),
                               rs_.taa_history_valid_ ? 0.0f : 1.0f);
                u.p2 = GpuVec4(cur_jitter_uv_.x, cur_jitter_uv_.y,
                               rs_.taa_prev_jitter_uv_.x, rs_.taa_prev_jitter_uv_.y);
                u.p3 = GpuVec4(0.0f, 0.0f, 0.0f, rs_.device_->info().clip_depth_zero_to_one ? 1.0f : 0.0f);
                const uint32_t off = rs_.frames_.pushUniform(u);
                RHI::RHITexture *hist_tex = (prev && prev->valid() && rs_.taa_history_valid_) ? prev->color() : src_hdr;
                // FrameGraph transitions sampled depth for us. Forward also
                // calls this resolve directly, after depth attachment writes.
                if (src_depth->currentLayout() != RHI::TextureLayout::ShaderReadOnlyOptimal)
                {
                    RHI::TextureBarrier barrier;
                    barrier.texture = src_depth;
                    barrier.old_layout = src_depth->currentLayout();
                    barrier.new_layout = RHI::TextureLayout::ShaderReadOnlyOptimal;
                    cmd_->pipelineBarrier(&barrier, 1);
                }
                auto *set = rs_.fgColorDepthSet(src_hdr, hist_tex, src_depth);
                const TargetRef &t = dst->target();
                setTarget(t);
                clearTarget(true, Math::Color(0, 0, 0, 1), false, 1.0f);
                flushBatch();
                ensurePass();
                auto key = PipelineKey::fullscreen("post/taa.frag", rs_.fg_color_depth_layout_,
                                                    t.color_format, t.depth_format);
                RHI::RHIPipeline *p = rs_.pipelines_.get(key, "fg.taa");
                if (p && set)
                {
                    bindPipelineCached(p);
                    bindVertexBufferCached(rs_.quad_vb_, 0);
                    cmd_->bindDescriptorSets(p, &set, 1, &off, 1);
                    drawPostQuad();
                }
                endPass();

                rs_.taa_prev_vp_ = unjittered_main_view_.view_projection;
                rs_.taa_prev_cam_pos_ = unjittered_main_view_.position;
                rs_.taa_prev_cam_fwd_ = unjittered_main_view_.forward;
                rs_.taa_prev_jitter_uv_ = cur_jitter_uv_;
                rs_.taa_history_valid_ = true;
                ++rs_.taa_history_frames_;
                ++rs_.taa_sample_index_;
                rs_.taa_write_index_ = 1u - rs_.taa_write_index_;
                rs_.stats_.taa_active = true;
                rs_.stats_.taa_history_frames = rs_.taa_history_frames_;
            }

            void drawSceneBackground()
            {
                const auto &bg = rs_.background_;
                float x, y, w, h;
                viewportRect(x, y, w, h);
                if (w <= 0 || h <= 0) return;
                // Crop to the displayed aspect, even when the HDR attachment is
                // rounded for dynamic resolution. pixelToClip handles row order.
                const float aspect = !custom_viewport_ && present_.height
                    ? float(present_.width) / present_.height : w / h;
                const float source = float(bg.texture->width()) / bg.texture->height();
                float du = 0.5f * std::min(1.f, aspect / source);
                const float dv = 0.5f * std::min(1.f, source / aspect);
                if (bg.mirror) du = -du;
                rect2DUV(x, y, w, h, {0.5f - du, 0.5f - dv}, {0.5f + du, 0.5f + dv},
                         Math::Color::white(), bg.texture, rs_.linear_clamp_, BlendPreset::Opaque);
                flushBatch(); // no depth writes; finish before any geometry (including indirect draws)
            }

            void drawSceneOpaque(const TargetRef &camera, bool sky, bool opaque)
            {
                setTarget(camera);
                setMainView();
                auto &rate = rs_.stats_.vrs;
                const bool request = rs_.settings_.vrs_enabled && rs_.device_->info().supports_vrs && (sky || opaque);
                if (request) rate = {"rate_setup_failed"};
                clearTarget(true, Math::Color(0, 0, 0, 1), true, 1.f, request ? &rate : nullptr);
                if (rs_.background_.texture) drawSceneBackground();
                else if (sky) drawSkybox();
                if (opaque) drawOpaqueList(mainOpaque(), true);
                // Resolve color and depth before arbitrary camera hooks, alpha,
                // temporal history or screen-space post processing can read them.
                if (request && rate.active) endPass();
            }

            void forward()
            {
                const TargetRef camera = rs_.hdr_target_->target();
                runEvent(CameraEvent::BeforeScene, camera);

                // ---- scene pass --------------------------------------
                auto scene_start = std::chrono::steady_clock::now();
                if (rs_.shadow_active_ && rs_.shadow_rt_ && rs_.shadow_rt_->valid())
                    drawShadowMap(rs_.shadow_rt_->target(), rs_.shadow_csm_, rs_.opaque_items_);
                drawSceneOpaque(camera, rs_.settings_.show_skybox, true);
                runEvent(CameraEvent::AfterOpaque, camera);
                setTarget(camera);
                setMainView();
                drawTransparentScene(mainTransparent());
                drawGaussianClouds();
                drawDebugLines();
                drawTextComponents(false);
                runEvent(CameraEvent::AfterTransparent, camera);
                for (const CommandBufferPtr &cb : rs_.once_)
                    if (cb) execute(*cb, camera);
                runEvent(CameraEvent::BeforePost, camera);
                flushBatch();
                endPass();

                TargetRef present_src = camera;
                if (prepareAtmosphere(camera))
                {
                    resolveAtmosphere(camera);
                    present_src = rs_.atmosphere_target_->target();
                }
                if (taa_active_ && rs_.ensureTaaTargets(camera.width, camera.height, cmd_))
                {
                    RenderTexturePtr taa_dst = rs_.taa_history_[rs_.taa_write_index_];
                    RenderTexturePtr taa_prev = rs_.taa_history_[1u - rs_.taa_write_index_];
                    resolveTaaInto(taa_dst, taa_prev, present_src.color, camera.depth,
                                   rs_.settings_.taa_blend, rs_.settings_.taa_variance_gamma,
                                   rs_.settings_.taa_sharpen);
                    present_src = taa_dst->target();
                }
                auto scene_end = std::chrono::steady_clock::now();
                rs_.stats_.scene_ms = std::chrono::duration<double, std::milli>(scene_end - scene_start).count();

                // ---- present pass -------------------------------------
                const RenderSettings &s = rs_.settings_;
                setTarget(present_);
                clearTarget(true, Math::Color(0, 0, 0, 1), true, 1.0f);
                setMainView();
                blit(present_src, present_, s.post_effect, s.post_params, s.post_tint, true, s.vignette, s.saturation);
                presentOverlays();
                rs_.stats_.present_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - scene_end).count();
            }

            void custom()
            {
                // Custom commands replace the scene and post passes, but share
                // the same screen media, AfterPost and HUD composition.
                auto start = std::chrono::steady_clock::now();
                runEvent(CameraEvent::BeforeScene, rs_.hdr_target_->target());
                setTarget(present_);
                for (const CommandBufferPtr &cb : rs_.custom_)
                    if (cb) execute(*cb, present_);
                for (const CommandBufferPtr &cb : rs_.once_)
                    if (cb) execute(*cb, present_);
                presentOverlays();
                rs_.stats_.scene_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            }

            void finish(bool run_ui)
            {
                setTarget(present_);
                if (!present_rendered_) pending_clear_ = true;
                ensurePass();
                if (run_ui && rs_.post_present_callback_)
                {
                    rs_.post_present_callback_(cmd_, present_, rs_.post_present_user_);
                    resetBoundState();
                }
                endPass();
            }

            // Only the standalone viewport's self-contained stream is eligible.
            // Arbitrary host buffers (including another camera or nested events)
            // must keep the normal command executor and main camera lists.
            const DrawCommand *editorViewportCamera() const
            {
                using T = DrawCommand::Type;
                const auto &output = rs_.editor_viewport_output_;
                if (!output || !output->valid() || output->hdr() || !rs_.editor_view_commands_ ||
                    inspecting_ || rs_.game_view_target_) return nullptr;
                const auto &commands = rs_.editor_view_commands_->commands();
                if (commands.size() < 5 || commands[0].type != T::SetRenderTarget ||
                    commands[1].type != T::ClearRenderTarget || !commands[1].b0 || !commands[1].b1 ||
                    commands[2].type != T::SetViewProjection) return nullptr;
                const auto &scene = commands[0].target.texture;
                const auto &resolve = commands.back();
                if (!scene || !scene->valid() || !scene->hasDepth() || scene == rs_.hdr_target_ || scene == output ||
                    resolve.type != T::Blit || resolve.source.texture != scene || resolve.target.texture != output)
                    return nullptr;
                size_t i = commands[3].type == T::DrawSkybox ? 4 : 3;
                if (commands[i].type != T::DrawScene) return nullptr;
                for (++i; i + 1 < commands.size(); ++i)
                {
                    const T type = commands[i].type;
                    if (type != T::SetDepthTest3D && type != T::DrawLine3D && type != T::DrawText3D &&
                        type != T::DrawQuad3D) return nullptr;
                }
                return &commands[2];
            }

            bool canSkipEditorMain(bool run_ui) const
            {
                const auto &s = rs_.settings_;
                if (!rs_.editor_allow_skip_main_ || !run_ui || !rs_.post_present_callback_ || inspecting_ || rs_.game_view_target_ ||
                    !rs_.suppressPresentOverlays() || rs_.hasLogicalViewportOverride() ||
                    s.pipeline_mode != PipelineMode::Forward || s.framegraph || s.use_pipeline_graph ||
                    !rs_.once_.empty() || !rs_.custom_.empty() || !rs_.world_2d_.empty() || !rs_.ui_canvas_.empty() || !rs_.screen_media_.empty() || !rs_.debug_vertices_.empty() ||
                    rs_.hdr_target_.use_count() != 1) return false;

                // Check after world.update(): scripts can submit offscreen work after
                // the UI has recorded its viewport. Empty persistent buffers are inert.
                for (size_t i = 0; i < (size_t)CameraEvent::Count; ++i)
                {
                    if (!rs_.immediate_[i].empty()) return false;
                    for (const auto &cb : rs_.injected_[i])
                        if (cb && !cb->empty()) return false;
                }
                for (const auto &sprite : rs_.world_sprites_)
                    if (sprite.texture == rs_.hdr_target_->color() || sprite.texture == rs_.hdr_target_->depth())
                        return false;
                return true;
            }

            void renderPipelines(bool run_ui)
            {
                if (rs_.editor_canvas_only_ && (!rs_.editor_view_commands_ || rs_.editor_view_commands_->empty()) &&
                    canSkipEditorMain(run_ui))
                {
                    rs_.stats_.editor_skipped_main = true;
                    rs_.stats_.scene_ms = 0;
                    setTarget(present_);
                    clearTarget(true, Math::Color::black(), true, 1.0f);
                    return;
                }
                const DrawCommand *editor_camera = editorViewportCamera();
                if (editor_camera)
                {
                    GS_ZONE_N("Pipeline/editor viewport");
                    const auto start = std::chrono::steady_clock::now();
                    CameraState editor = viewFromMatrices(editor_camera->m0, editor_camera->m1);
                    editor.orthographic = editor.projection.m[15] != 0.0f;
                    if (std::abs(editor.projection.m[0]) > 1e-6f && std::abs(editor.projection.m[5]) > 1e-6f)
                        editor.aspect = std::abs(editor.projection.m[5] / editor.projection.m[0]);
                    if (editor.orthographic)
                    {
                        if (std::abs(editor.projection.m[5]) > 1e-6f)
                            editor.ortho_size = 1.0f / std::abs(editor.projection.m[5]);
                    }
                    else if (editor.projection.m[5] > 0.0f)
                    {
                        editor.fov_degrees = Math::toDegrees(2.0f * std::atan(1.0f / editor.projection.m[5]));
                        const float m10 = editor.projection.m[10];
                        const float m14 = editor.projection.m[14];
                        if (editor.depth_zero_to_one)
                        {
                            if (std::abs(m10) > 1e-6f) editor.near_plane = std::max(0.01f, m14 / m10);
                            if (std::abs(m10 + 1.0f) > 1e-6f) editor.far_plane = std::max(editor.near_plane + 1.0f, m14 / (m10 + 1.0f));
                        }
                        else
                        {
                            if (std::abs(m10 - 1.0f) > 1e-6f) editor.near_plane = std::max(0.01f, m14 / (m10 - 1.0f));
                            if (std::abs(m10 + 1.0f) > 1e-6f) editor.far_plane = std::max(editor.near_plane + 1.0f, m14 / (m10 + 1.0f));
                        }
                    }
                    const auto &ed_scene = rs_.editor_view_commands_->commands()[0].target.texture;
                    gather(editor, view_opaque_, view_transparent_, true);
                    rs_.streamer_.update(*rs_.device_, rs_.frames_, *cmd_, editor, ed_scene ? ed_scene->width() : 1,
                                         ed_scene ? ed_scene->height() : 1, view_opaque_, view_transparent_,
                                         rs_.settings_.vt_budget, rs_.settings_.vt_borders, rs_.stats_.streaming);
                    // The validated stream binds its target and camera before any
                    // scene commands. Do not upload main-camera UBOs on each RT switch.
                    following_main_ = false;
                    const bool ready = uploadSharedUniforms(nullptr, &editor,
                                                            ed_scene ? ed_scene->width() : 0u,
                                                            ed_scene ? ed_scene->height() : 0u);
                    execute(*rs_.editor_view_commands_, rs_.hdr_target_->target(), &editor);
                    endPass();
                    if (ready && editor_resolved_ && canSkipEditorMain(run_ui))
                    {
                        const auto resolved = std::chrono::steady_clock::now();
                        rs_.stats_.editor_skipped_main = true;
                        rs_.stats_.scene_ms = std::chrono::duration<double, std::milli>(resolved - start).count();
                        setTarget(present_);
                        clearTarget(true, Math::Color::black(), true, 1.0f);
                        rs_.stats_.present_ms = std::chrono::duration<double, std::milli>(
                            std::chrono::steady_clock::now() - resolved).count();
                        return; // common finish() still composites the host UI
                    }
                    setMainView();
                    depth3d_ = true;
                }

                {
                    GS_ZONE_N("Scene/gather+frustum cull");
                    beginAtmosphere();
                    // The first live geometry pass owns the main statistics,
                    // shadow inputs and GPU plan. Editor cameras keep their own default.
                    shading_ = gather_shading_;
                    gather(unjittered_main_view_, rs_.opaque_items_, rs_.transparent_items_, true);
                    setPassShading(rs_.settings_.shading_mode);
                    if (!rs_.stats_.streaming.textures)
                        rs_.streamer_.update(*rs_.device_, rs_.frames_, *cmd_, unjittered_main_view_,
                                             rs_.stats_.scene_width, rs_.stats_.scene_height,
                                             rs_.opaque_items_, rs_.transparent_items_, rs_.settings_.vt_budget,
                                             rs_.settings_.vt_borders, rs_.stats_.streaming);
                }
                main_items_ = true;
                {
                    collect_probes_ = false;
                    main_lights_ = atmosphere_enabled_;
                    GS_ZONE_N("Scene/upload shared uniforms");
                    uploadSharedUniforms();
                }
                {
                    GS_ZONE_N("Scene/gpu driven cull");
                    gpu_prepared_for_editor_ = false;
                    prepareGpuDriven(rs_.opaque_items_, unjittered_main_view_,
                                     rs_.shadow_active_ ? &rs_.shadow_csm_ : nullptr, true);
                }
                if (!editor_camera && rs_.editor_view_commands_ && !rs_.editor_view_commands_->empty())
                {
                    execute(*rs_.editor_view_commands_, rs_.hdr_target_->target());
                    endPass();
                    setMainView();
                    depth3d_ = true;
                }
                // Schedule compute before starting opaque rendering so depth and color stay in the same pass.
                if (!rs_.settings_.use_pipeline_graph && rs_.settings_.pipeline_mode == PipelineMode::Forward)
                    prepareMainGaussians();
                if (rs_.settings_.pipeline_mode == PipelineMode::Custom) { GS_ZONE_N("Pipeline/custom"); custom(); }
                else if (rs_.settings_.use_pipeline_graph) { GS_ZONE_N("Pipeline/visual_graph"); executePipelineGraph(); }
                else if (rs_.settings_.framegraph) { GS_ZONE_N("Pipeline/framegraph"); frameGraph(); }
                else { GS_ZONE_N("Pipeline/forward"); forward(); }
            }

            void run(bool run_ui)
            {
                GS_ZONE_N("FrameExecutor::run");
                // ImGui has already recorded last frame's texture pointers. Keep them
                // alive through finish() even if the inspector changes size or closes.
                std::vector<RenderTexturePtr> displayed;
                displayed.reserve(rs_.pass_previews_.size());
                for (const auto &preview : rs_.pass_previews_) displayed.push_back(preview.thumbnail);
                inspecting_ = rs_.inspect_passes_;
                rs_.source_error_.clear();
                rs_.pass_routes_.clear();
                rs_.stats_.requested_pipeline = rs_.settings_.pipeline_mode == PipelineMode::Custom ? "custom" :
                    rs_.settings_.use_pipeline_graph ? "visual_graph" : rs_.settings_.framegraph ? "framegraph" : "forward";
                rs_.stats_.effective_pipeline = rs_.stats_.requested_pipeline;
                const TargetRef host_target = present_;
                if (rs_.game_view_target_ && rs_.game_view_target_->valid())
                    present_ = rs_.game_view_target_->target();
                else if (inspecting_ && !present_.color)
                {
                    if (rs_.ensureCaptureTarget()) present_ = rs_.capture_target_->target();
                    else inspecting_ = false; // keep presenting even if inspection cannot allocate
                }
                main_view_ = rs_.camera_;
                main_view_.depth_zero_to_one = rs_.device_->info().clip_depth_zero_to_one;
                if (rs_.hdr_target_)
                {
                    const RenderTexture &hdr = *rs_.hdr_target_;
                    main_view_.aspect = hdr.height() ? (float)hdr.width() / (float)hdr.height() : 1.0f;
                }
                main_aspect_override_ = rs_.camera_aspect_override_;
                if (main_aspect_override_ <= 0 && (rs_.game_view_target_ || rs_.stats_.render_scale != 1.f) && present_.height)
                    main_aspect_override_ = float(present_.width) / present_.height;
                if (main_aspect_override_ > 0) main_view_.aspect = main_aspect_override_;
                main_view_.update();
                rs_.camera_.view = main_view_.view;
                rs_.camera_.projection = main_view_.projection;
                rs_.camera_.view_projection = main_view_.view_projection;
                rs_.camera_.inv_view_projection = main_view_.inv_view_projection;
                rs_.camera_.inv_view = main_view_.inv_view;
                rs_.camera_.forward = main_view_.forward;
                rs_.camera_.up = main_view_.up;
                rs_.camera_.right = main_view_.right;
                rs_.camera_.aspect = main_view_.aspect;
                unjittered_main_view_ = main_view_;
                bool graph_has_taa = false, found_geometry = false;
                if (rs_.settings_.use_pipeline_graph)
                {
                    if (rs_.pipeline_graph_.isDirty()) rs_.pipeline_graph_.compile();
                    for (uint32_t nid : rs_.pipeline_graph_.compiledOrder())
                    {
                        const GraphNode *gn = rs_.pipeline_graph_.findNode(nid);
                        if (!gn || !gn->live) continue;
                        if (gn->kind == GraphNodeKind::TAA) graph_has_taa = true;
                        if (!found_geometry && gn->kind == GraphNodeKind::ScenePass && rs_.settings_.pipeline_mode != PipelineMode::Custom)
                        {
                            gather_shading_ = gn->sceneShading();
                            found_geometry = true;
                        }
                        if (found_geometry && graph_has_taa) break;
                    }
                }
                taa_active_ = (rs_.settings_.pipeline_mode != PipelineMode::Custom) &&
                              (rs_.settings_.taa_enabled || graph_has_taa);
                cur_jitter_uv_ = Math::Vec2(0.0f);
                if (taa_active_)
                {
                    if (rs_.taa_history_valid_)
                    {
                        const float move_dist = Math::length(unjittered_main_view_.position - rs_.taa_prev_cam_pos_);
                        const float dir_dot = Math::dot(unjittered_main_view_.forward, rs_.taa_prev_cam_fwd_);
                        if (move_dist > 8.0f || dir_dot < 0.7f) rs_.resetTaaHistory();
                    }
                    const uint32_t hw = rs_.hdr_target_ ? rs_.hdr_target_->width() : std::max(1u, rs_.settings_.hdr_width);
                    const uint32_t hh = rs_.hdr_target_ ? rs_.hdr_target_->height() : std::max(1u, rs_.settings_.hdr_height);
                    main_view_.projection = applyProjectionJitter(unjittered_main_view_.projection,
                                                                  rs_.taa_sample_index_, hw, hh, cur_jitter_uv_);
                    main_view_.view_projection = main_view_.projection * main_view_.view;
                    main_view_.inv_view_projection = main_view_.view_projection.inversed();
                }
                else
                {
                    rs_.resetTaaHistory();
                    // Once disabled, neither history image can be reused as history.
                    // A camera cut still only invalidates history, without reallocating.
                    rs_.taa_history_[0].reset();
                    rs_.taa_history_[1].reset();
                    rs_.taa_w_ = rs_.taa_h_ = 0;
                    rs_.stats_.taa_active = false;
                    rs_.stats_.taa_history_frames = 0;
                }
                renderPipelines(run_ui);
                if (!visual_graph_ran_)
                {
                    rs_.graph_node_textures_.clear();
                    rs_.graph_rt_pool_.clear();
                    rs_.graph_scene_targets_.clear();
                    if (!frame_graph_ran_)
                    {
                        // Release callbacks holding last frame's targets on a path change.
                        if (rs_.fg_ && rs_.fg_->compiledPassCount()) rs_.fg_->reset();
                        if (rs_.fg_temp_a_) rs_.ensureEffectChain(0, 0, false, false, cmd_);
                    }
                }
                if (rs_.stats_.editor_skipped_main)
                {
                    rs_.stats_.effective_pipeline = "editor_only";
                    rs_.stats_.resolution_source = "main_skipped";
                    rs_.stats_.scene_width = rs_.stats_.scene_height = 0;
                }
                {
                    GS_ZONE_N("Frame/finish + UI composite");
                    if (inspecting_ || present_ != host_target)
                    {
                        setTarget(present_);
                        ensurePass();
                        endPass();
                        inspecting_ = false;
                        if (present_ != host_target)
                        {
                            const TargetRef scene_output = present_;
                            present_ = host_target;
                            present_rendered_ = false;
                            setTarget(present_);
                            fullscreenEx(scene_output.color, scene_output.width, scene_output.height,
                                         PostEffect::None, Math::Vec4(1), Math::Color::white(), false,
                                         1, 1, TonemapMode::None, 0, 1,
                                         scene_output.row0_top != present_.row0_top);
                        }
                    }
                    rs_.pass_previews_.resize(preview_count_);
                    finish(run_ui);
                }
            }

        private:
            void recordRoute(const GraphNode &node, RHI::Feature route, const std::string &reason,
                             const std::string &error)
            {
                if (!error.empty()) rs_.source_error_ = error;
                if (!inspecting_ && !rs_.inspect_routes_ && !Profile::current) return;
                if (!error.empty())
                {
                    if (route.cause == RHI::Cause::None || route.cause == RHI::Cause::Unknown)
                        route.cause = RHI::Cause::RuntimeFailure;
                    route.support = RHI::Support::Unavailable;
                    route.path = "none";
                    route.implementation = RHI::Implementation::None;
                }
                rs_.pass_routes_.push_back({node.id, route, error.empty() ? reason : error});
            }

            void fallbackToForward(std::string reason)
            {
                rs_.stats_.effective_pipeline = "forward";
                rs_.stats_.pipeline_fallback = std::move(reason);
                forward();
            }

            RenderSystem &rs_;
            RHI::RHICommandBuffer *cmd_;
            ECS::World *world_;
            float dt_;
            TargetRef present_;
            uint64_t serial_;

            TargetRef target_;
            TargetRef depth_source_;
            RHI::TextureLayout saved_depth_layout_ = RHI::TextureLayout::Undefined;
            ParticleDepthUBO sampled_depth_{};
            uint32_t particle_depth_offset_ = 0;
            bool in_half_res_ = false;
            bool overdraw_mode_ = false;
            bool has_target_ = false;
            bool graph_screen_text_ = false;
            bool graph_events_[(size_t)CameraEvent::Count]{};
            const TargetRef *graph_backbuffer_ = nullptr;
            bool inspecting_ = false;
            bool frame_graph_ran_ = false;
            bool visual_graph_ran_ = false;
            float graph_gamma_ = 1.f;
            bool graph_srgb_ = false;
            size_t preview_count_ = 0;
            std::string pass_name_;
            const std::string *buffer_name_ = nullptr;
            uint32_t pass_node_ = 0;
            bool pass_open_ = false;
            bool pending_clear_ = false;
            bool present_rendered_ = false;
            bool editor_resolved_ = false;
            Math::Color clear_color_ = Math::Color(0, 0, 0, 1);
            float clear_depth_ = 1.0f;
            bool custom_viewport_ = false;
            float vp_[4] = {0, 0, 1, 1};
            bool custom_scissor_ = false;
            float scissor_[4] = {0, 0, 1, 1};
            RHI::RHIPipeline *bound_pipeline_ = nullptr;
            RHI::RHIBuffer *bound_vb_ = nullptr;
            uint64_t bound_vb_offset_ = ~0ull;
            RHI::RHIBuffer *bound_ib_ = nullptr;
            RHI::IndexType bound_ib_type_ = RHI::IndexType::UInt32;
            uint64_t bound_ib_offset_ = ~0ull;

            CameraState main_view_;
            CameraState unjittered_main_view_;
            CameraState view_;
            bool atmosphere_enabled_ = false, collect_probes_ = false, main_lights_ = false;
            GpuVec4 sun_{0,1,0,0}, sun_color_{1,1,1,1};
            RHI::RHIDescriptorSet *atmosphere_set_ = nullptr;
            RHI::RHIPipeline *atmosphere_pipe_ = nullptr;
            bool taa_active_ = false;
            Math::Vec2 cur_jitter_uv_ = Math::Vec2(0.0f);
            uint32_t view_offset_ = 0;
            bool following_main_ = true;
            float main_aspect_override_ = 0.0f;
            MaterialPtr preview_;
            ShadingMode shading_ = rs_.settings_.shading_mode, gather_shading_ = shading_;
            bool has_switchable_items_ = false, alternate_ = false, alternate_ready_ = false;
            bool main_items_ = false;
            bool items_valid_ = false;
            std::vector<RenderItem> &view_opaque_ = rs_.exec_scratch_.view_opaque;
            std::vector<RenderItem> &view_transparent_ = rs_.exec_scratch_.view_transparent;
            uint32_t lights_offset_ = 0;
            uint32_t env_offset_ = 0;
            RHI::RHIDescriptorSet *scene_set_ = nullptr;
            bool depth3d_ = true;
            bool executing_nested_event_ = false;

            std::vector<BatchVertex> &vertices_ = rs_.exec_scratch_.vertices;
            std::vector<uint32_t> &indices_ = rs_.exec_scratch_.indices;
            std::vector<Segment> &segments_ = rs_.exec_scratch_.segments;
            std::vector<TransparentEntry> &transparent_entries_ = rs_.exec_scratch_.transparent_entries;
            uint64_t last_view_serial_ = ~0ull;
            uint64_t last_2d_serial_ = ~0ull;
            bool flushing_ = false;
            std::vector<RenderSystem::ScratchTarget> &scratch_ = rs_.scratch_targets_;

            GpuDrivenPlan gpu_plan_;
            bool gpu_plan_uploaded_ = false;
            bool gpu_prepared_for_editor_ = false;
            GpuCullViewResult gpu_main_view_;
            GpuCullViewResult gpu_shadow_views_[kMaxShadowCascades];

            std::vector<MeshletRenderer::PreparedItem> meshlet_prepared_;
            std::vector<RenderItem> meshlet_fallback_;
            Math::Frustum meshlet_cull_frustum_;
            Math::Vec3 meshlet_cull_pos_ = Math::Vec3(0.0f);
        };

        //==================================================================
        // FrameGraph driven dynamic pipeline (v6)
        //
        // The graph is rebuilt every frame from RenderSettings toggles, so
        // disabling SSAO/Bloom/Shadows removes the corresponding passes at
        // compile time (culling + ordering + lifetime planning happen in the
        // generic FrameGraph module).  Pass callbacks reuse the executor's
        // existing draw / target / batching primitives.
        //==================================================================
        void FrameExecutor::frameGraph()
        {
            namespace fg = FrameGraph;
            const RenderSettings &settings = rs_.settings_;
            const TargetRef camera = rs_.hdr_target_->target();
            const uint32_t fw = rs_.hdr_target_->width();
            const uint32_t fh = rs_.hdr_target_->height();

            const bool use_shadow = settings.fg_shadows && settings.shadows_enabled;
            frame_graph_ran_ = true;
            rs_.ensureEffectChain(fw, fh, settings.fg_ssao && settings.ssao_intensity > 0.f,
                                  settings.fg_bloom && settings.bloom_intensity > 0.f, cmd_);
            const bool use_ssao = bool(rs_.fg_ao_final_);
            const bool use_bloom = bool(rs_.fg_bloom_final_);
            const bool use_taa = taa_active_ && rs_.ensureTaaTargets(fw, fh, cmd_);
            RenderTexturePtr taa_dst = use_taa ? rs_.taa_history_[rs_.taa_write_index_] : nullptr;
            RenderTexturePtr taa_prev = use_taa ? rs_.taa_history_[1u - rs_.taa_write_index_] : nullptr;

            if (!rs_.fg_) rs_.fg_ = std::make_unique<fg::FrameGraph>(rs_.device_);
            fg::FrameGraph &graph = *rs_.fg_;
            graph.reset();
            graph.setExtent(fw, fh);

            // ---- resource declarations (imported engine targets) -----
            const fg::ResourceId rid_hdr = graph.importTexture("camera_hdr", rs_.hdr_target_->color());
            const fg::ResourceId rid_depth = graph.importTexture("camera_depth", camera.depth, true);
            fg::ResourceId rid_taa = fg::INVALID_RESOURCE;
            if (use_taa && taa_dst)
                rid_taa = graph.importTexture("taa_resolved", taa_dst->color());

            fg::ResourceId rid_shadow = fg::INVALID_RESOURCE;
            if (use_shadow && rs_.shadow_rt_)
                rid_shadow = graph.importTexture("shadow_map", rs_.shadow_rt_->color());
            const auto rid_tmp = rs_.fg_temp_a_ ? graph.importTexture("fg_temp_a", rs_.fg_temp_a_->color())
                                                : fg::INVALID_RESOURCE;
            const auto rid_ao = use_ssao ? graph.importTexture("ssao", rs_.fg_ao_final_->color()) : fg::INVALID_RESOURCE;
            const auto rid_bloom = use_bloom ? graph.importTexture("bloom", rs_.fg_bloom_final_->color()) : fg::INVALID_RESOURCE;
            const fg::ResourceId rid_present = graph.importTexture("present", present_.color);

            auto scene_start = std::chrono::steady_clock::now();

            // ---- 1. shadow map -----------------------------------------
            if (use_shadow && rs_.shadow_rt_)
            {
                graph.addPass("shadow_map")
                    .write(rid_shadow, fg::Access::ColorWrite)
                    .execute([&](const fg::ExecuteContext &)
                    {
                        drawShadowMap(rs_.shadow_rt_->target(), rs_.shadow_csm_, rs_.opaque_items_);
                    });
            }

            // ---- 2. main scene -----------------------------------------
            {
                auto &b = graph.addPass("opaque_scene")
                              .write(rid_hdr, fg::Access::ColorWrite)
                              .write(rid_depth, fg::Access::DepthWrite);
                if (rid_shadow != fg::INVALID_RESOURCE) b.read(rid_shadow, fg::Access::Sample);
                b.execute([&](const fg::ExecuteContext &)
                {
                    if (std::getenv("GENESIS_FG_DEBUG")) GEN_LOG_INFO("[FGDBG] scene lambda begin items=%zu", rs_.opaque_items_.size());
                    runEvent(CameraEvent::BeforeScene, camera);
                    drawSceneOpaque(camera, settings.show_skybox, true);
                    runEvent(CameraEvent::AfterOpaque, camera);
                    setTarget(camera);
                    setMainView();
                    drawTransparentScene(mainTransparent());
                    drawGaussianClouds();
                    drawDebugLines();
                    drawTextComponents(false);
                    runEvent(CameraEvent::AfterTransparent, camera);
                    for (const CommandBufferPtr &cb : rs_.once_)
                        if (cb) execute(*cb, camera);
                    runEvent(CameraEvent::BeforePost, camera);
                    flushBatch();
                    endPass();
                });
            }

            auto rid_lit = rid_hdr;
            auto *lit = camera.color;
            addAtmosphere(graph,camera,rid_lit,rid_depth,lit);
            const auto rid_color_for_post = use_taa ? rid_taa : rid_lit;
            auto *hdr_for_post = use_taa ? taa_dst->color() : lit;

            // ---- 2b. Temporal Anti-Aliasing (TAA) ----------------------
            if (use_taa && taa_dst)
            {
                graph.addPass("taa_resolve")
                    .read(rid_lit, fg::Access::Sample)
                    .read(rid_depth, fg::Access::Sample)
                    .write(rid_taa, fg::Access::ColorWrite)
                    .execute([&](const fg::ExecuteContext &)
                    {
                        resolveTaaInto(taa_dst, taa_prev, lit, camera.depth,
                                       settings.taa_blend, settings.taa_variance_gamma, settings.taa_sharpen);
                    });
            }

            // ---- 3. SSAO + separable blur ------------------------------
            if (use_ssao)
            {
                graph.addPass("ssao")
                    .read(rid_depth, fg::Access::Sample)
                    .write(rid_ao, fg::Access::ColorWrite)
                    .execute([&](const fg::ExecuteContext &)
                    {
                        FgParamsUBO u{};
                        u.p0 = GpuVec4(1.0f / fw, 1.0f / fh, main_view_.near_plane, main_view_.far_plane);
                        u.p1 = GpuVec4(settings.ssao_radius, settings.ssao_bias,
                                       settings.ssao_intensity, settings.ssao_power);
                        u.p3.w = rs_.device_->info().clip_depth_zero_to_one ? 1.0f : 0.0f;
                        const uint32_t off = pushFgParams(u);
                        auto *set = rs_.fgSingleSet(rs_.fg_nearest_layout_, camera.depth);
                        drawEffect(rs_.fg_ao_final_->target(), "post/ssao.frag", set, off,
                                   rs_.fg_nearest_layout_);
                    });

                addHalfBlur(graph, rid_ao, rid_tmp, rs_.fg_ao_final_, settings.bloom_blur_radius, "ssao");
            }

            // ---- 4. Bloom bright + H/V blur ----------------------------
            if (use_bloom)
            {
                graph.addPass("bloom_bright").read(rid_color_for_post).write(rid_bloom, fg::Access::ColorWrite)
                    .execute([&](const fg::ExecuteContext &)
                    {
                        FgParamsUBO u{};
                        u.p1.z = settings.bloom_threshold;
                        u.p4.z = settings.bloom_knee;
                        const uint32_t off = rs_.frames_.pushUniform(u);
                        auto *set = rs_.fgSingleSet(rs_.fg_single_layout_, hdr_for_post);
                        drawEffect(rs_.fg_bloom_final_->target(), "post/bloom_bright.frag", set, off,
                                   rs_.fg_single_layout_);
                    });
                addHalfBlur(graph, rid_bloom, rid_tmp, rs_.fg_bloom_final_, settings.bloom_blur_radius, "bloom");
            }

            // ---- 5. composite / tonemap -> present ---------------------
            {
                auto &c = graph.addPass("composite")
                              .read(rid_color_for_post, fg::Access::Sample)
                              .write(rid_present, fg::Access::ColorWrite)
                              .sideEffect();
                if (use_ssao) c.read(rid_ao, fg::Access::Sample);
                if (use_bloom) c.read(rid_bloom, fg::Access::Sample);
                c.execute([&](const fg::ExecuteContext &)
                {
                    const bool flip = present_.row0_top && !camera.row0_top;
                    FgParamsUBO u{};
                    u.p2.z = settings.exposure;
                    u.p2.w = settings.gamma;
                    u.p3.x = (float)settings.tonemap_mode;
                    u.p3.y = flip ? 1.0f : 0.0f;
                    u.p3.z = settings.bloom_intensity;
                    u.p4.x = use_ssao ? 1.0f : 0.0f;
                    u.p4.y = use_bloom ? 1.0f : 0.0f;
                    u.p4.z = settings.ssao_intensity > 0.0f ? 0.85f : 0.0f;
                    u.p4.w = settings.vignette;
                    const uint32_t off = rs_.frames_.pushUniform(u);

                    RHI::RHITexture *ao_tex = use_ssao ? rs_.fg_ao_final_->color() : nullptr;
                    RHI::RHITexture *bloom_tex =
                        use_bloom ? rs_.fg_bloom_final_->color() : nullptr;
                    auto *set = rs_.fgCompositeSet(hdr_for_post, ao_tex, bloom_tex);

                    drawEffect(present_, "post/fg_composite.frag", set, off, rs_.fg_composite_layout_);
                });
            }

            if (!graph.compile())
            {
                GEN_LOG_ERROR("[FrameGraph] compile failed - falling back to forward pipeline");
                fallbackToForward("FrameGraph compilation failed");
                return;
            }
            if (std::getenv("GENESIS_FG_DEBUG"))
            {
                GEN_LOG_INFO("[FGDBG] compiled live=%u resources=%zu", graph.compiledPassCount(),
                              graph.resourceInfos().size());
                for (const auto &pi : graph.passInfos())
                    GEN_LOG_INFO("[FGDBG]  pass '%s' order=%d culled=%d raster=%d", pi.name.c_str(),
                                  pi.execution_order, (int)pi.culled, (int)pi.raster);
            }
            graph.execute(cmd_);

            auto scene_end = std::chrono::steady_clock::now();
            rs_.stats_.scene_ms =
                std::chrono::duration<double, std::milli>(scene_end - scene_start).count();

            presentOverlays();
            rs_.stats_.present_ms =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - scene_end).count();
        }

        //==================================================================
        // Data-driven Visual Pipeline Graph Executor (v8)
        //==================================================================
        void FrameExecutor::executePipelineGraph()
        {
            namespace fg = FrameGraph;
            PipelineGraph &pg = rs_.pipeline_graph_;
            std::string error;
            if ((pg.isDirty() || pg.compiledOrder().empty()) && !pg.compile(&error))
            {
                fallbackToForward(std::move(error));
                return;
            }

            const TargetRef camera = rs_.hdr_target_->target();
            const uint32_t fw = rs_.hdr_target_->width();
            const uint32_t fh = rs_.hdr_target_->height();

            // Build flat O(1) id -> dense-index lookup in reusable scratch buffer
            auto &all_nodes = pg.nodes();
            auto nodeById = [&](uint32_t id) -> GraphNode *
            {
                const int32_t idx = pg.compiledIndex(id);
                return idx >= 0 ? &all_nodes[size_t(idx)] : nullptr;
            };

            visual_graph_ran_ = true;
            bool need_ao = false, need_bloom = false;
            bool has_explicit_taa_node = false;
            for (uint32_t nid : pg.compiledOrder())
            {
                const GraphNode *n = nodeById(nid);
                if (!n || !n->live) continue;
                need_ao |= n->kind == GraphNodeKind::SSAO;
                need_bloom |= n->kind == GraphNodeKind::Bloom;
                has_explicit_taa_node |= n->kind == GraphNodeKind::TAA;
            }
            rs_.ensureEffectChain(fw, fh, need_ao, need_bloom, cmd_);

            if (!rs_.fg_) rs_.fg_ = std::make_unique<fg::FrameGraph>(rs_.device_);
            fg::FrameGraph &graph = *rs_.fg_;
            graph.reset();
            graph.setExtent(fw, fh);
            rs_.graph_node_textures_.clear();

            auto &pins = rs_.exec_scratch_.pg_pins;
            pins.assign(all_nodes.size() * kMaxPinsPerNode, PinState{});

            auto pinAt = [&](uint32_t node_id, uint32_t slot) -> PinState *
            {
                if (slot >= kMaxPinsPerNode) return nullptr;
                const int32_t nidx = pg.compiledIndex(node_id);
                return nidx >= 0 ? &pins[(size_t)nidx * kMaxPinsPerNode + slot] : nullptr;
            };

            // Count downstream consumer reads per output pin so transient full-screen RTs
            // can be recycled immediately (ping-pong register allocation) when thumbnails
            // do not need to retain every intermediate texture simultaneously.
            auto markInputRead = [&](uint32_t to_node, uint32_t to_slot)
            {
                const GraphLink *l = pg.executionInput(to_node, to_slot);
                if (!l) return;
                if (PinState *src_pin = pinAt(l->from_node, l->from_slot))
                    src_pin->remaining_reads++;
            };

            uint32_t last_producing_nid = 0;
            for (uint32_t nid : pg.compiledOrder())
            {
                const GraphNode *n = nodeById(nid);
                if (!n || !n->live) continue;
                switch (n->kind)
                {
                case GraphNodeKind::RayTrace:
                case GraphNodeKind::HybridTrace:
                case GraphNodeKind::DirectionalShadow:
                    last_producing_nid = nid;
                    break;
                case GraphNodeKind::ScreenText:
                    graph_screen_text_ = true;
                    markInputRead(nid, 0);
                    last_producing_nid = nid;
                    break;
                case GraphNodeKind::CameraCommands:
                    graph_events_[std::clamp(n->mode, 0, int(CameraEvent::Count)-1)] = true;
                    [[fallthrough]];
                case GraphNodeKind::GaussianSplats:
                case GraphNodeKind::CustomCommands:
                case GraphNodeKind::PostProcess:
                case GraphNodeKind::FXAA:
                case GraphNodeKind::ColorLut:
                case GraphNodeKind::ScenePass:
                case GraphNodeKind::SSAO:
                case GraphNodeKind::Bloom:
                case GraphNodeKind::GaussianBlur:
                case GraphNodeKind::SobelEdge:
                case GraphNodeKind::ChromaticAberration:
                case GraphNodeKind::ColorGrade:
                case GraphNodeKind::StylizedFX:
                    markInputRead(nid, 0);
                    last_producing_nid = nid;
                    break;
                case GraphNodeKind::HdrComposite:
                    markInputRead(nid, 0);
                    markInputRead(nid, 1);
                    markInputRead(nid, 2);
                    last_producing_nid = nid;
                    break;
                case GraphNodeKind::TwoWayBlend:
                    markInputRead(nid, 0);
                    markInputRead(nid, 1);
                    last_producing_nid = nid;
                    break;
                case GraphNodeKind::ScreenReflection:
                case GraphNodeKind::DepthOfField:
                case GraphNodeKind::TAA:
                    markInputRead(nid, 0);
                    markInputRead(nid, 1);
                    last_producing_nid = nid;
                    break;
                case GraphNodeKind::ViewportOutput:
                    if (pg.soloNode() == 0) markInputRead(nid, 0);
                    break;
                default:
                    break;
                }
            }
            if (pg.soloNode() != 0)
            {
                if (PinState *sp = pinAt(pg.soloNode(), 0))
                    sp->remaining_reads++;
            }
            // Decide from compiled (including bypassed) links before adding
            // the synthetic guard read. Never resample after a nonlinear transfer.
            const bool keep_thumbs = rs_.settings_.pipeline_graph_keep_node_textures;
            auto &output = rs_.stats_.post.output;
            uint32_t terminal = 0;
            bool fused = false;
            if (!rs_.settings_.fuse_output) output = "disabled";
            else if (pg.soloNode()) output = "solo";
            else if (inspecting_ || keep_thumbs) output = "preview";
            else if (fw != present_.width || fh != present_.height) output = "resample";
            else
            {
                output = "separate";
                const auto *sink = nodeById(pg.compiledOrder().back());
                if (sink && sink->kind == GraphNodeKind::ViewportOutput)
                {
                    const auto *link = pg.executionInput(sink->id, 0);
                    const auto *pin = link ? pinAt(link->from_node, 0) : nullptr;
                    if (pin && pin->remaining_reads == 1 && link->from_slot == 0 &&
                        link->from_node == last_producing_nid) terminal = link->from_node;
                }
            }
            if (last_producing_nid != 0)
            {
                // Keep a guard ref on the final producer in case ViewportOutput is unwired
                if (PinState *lp = pinAt(last_producing_nid, 0))
                    lp->remaining_reads++;
            }

            auto &free_slots = rs_.exec_scratch_.pg_free_rt_slots;
            free_slots.clear();
            size_t peak_rt_slots = 0;

            auto acquirePooledTarget = [&](uint32_t w, uint32_t h, int32_t &slot_out) -> RenderTexturePtr
            {
                size_t slot = 0;
                // Recording a resize here would change a previous pass's destination
                // before execution. Reuse only slots with an identical extent.
                auto it = std::find_if(free_slots.rbegin(), free_slots.rend(), [&](size_t i)
                {
                    const auto &rt = rs_.graph_rt_pool_[i];
                    return rt && rt->width() == w && rt->height() == h;
                });
                if (it != free_slots.rend())
                {
                    slot = *it;
                    free_slots.erase(std::next(it).base());
                }
                else
                {
                    slot = peak_rt_slots++;
                }
                slot_out = (int32_t)slot;
                return rs_.acquireGraphTarget(slot, w, h, cmd_);
            };

            auto releaseConsumedInput = [&](uint32_t to_node, uint32_t to_slot)
            {
                if (keep_thumbs) return;
                const GraphLink *l = pg.executionInput(to_node, to_slot);
                if (!l) return;
                PinState *st = pinAt(l->from_node, l->from_slot);
                if (st && st->alias) st = st->alias;
                if (st && st->remaining_reads > 0 && --st->remaining_reads == 0 && st->pool_slot >= 0)
                {
                    free_slots.push_back((size_t)st->pool_slot);
                    st->pool_slot = -1;
                }
            };

            auto getInput = [&](uint32_t to_node, uint32_t to_slot) -> PinState
            {
                const GraphLink *l = pg.executionInput(to_node, to_slot);
                if (!l) return PinState{};
                const PinState *st = pinAt(l->from_node, l->from_slot);
                if (st && st->alias) st = st->alias;
                return st ? *st : PinState{};
            };

            auto setOutput = [&](uint32_t node_id, uint32_t slot, RHI::RHITexture *tex,
                                 uint32_t w, uint32_t h, Encoding encoding, fg::ResourceId rid,
                                 int32_t pool_slot = -1, float gain = 1.0f) -> PinState
            {
                PinState out;
                out.tex = tex;
                out.w = w;
                out.h = h;
                out.encoding = encoding;
                out.gain = gain;
                out.fg_rid = rid;
                out.pool_slot = pool_slot;
                if (PinState *dst = pinAt(node_id, slot))
                {
                    out.remaining_reads = dst->remaining_reads;
                    *dst = out;
                    if (!keep_thumbs && dst->remaining_reads <= 0 && dst->pool_slot >= 0)
                    {
                        free_slots.push_back((size_t)dst->pool_slot);
                        dst->pool_slot = -1;
                    }
                }
                return out;
            };

            auto scene_start = std::chrono::steady_clock::now();
            PinState last_produced{};
            last_produced.tex = rs_.white_;
            graph_gamma_ = rs_.settings_.gamma;
            // Solo and attachment previews use the same transfer as the sink,
            // even when the output itself was culled by solo mode.
            for (const auto &sink : all_nodes)
                if (sink.kind == GraphNodeKind::ViewportOutput && sink.enabled)
                {
                    graph_gamma_ = std::max(.1f, sink.params.x);
                    graph_srgb_ = sink.mode == 1;
                    break;
                }
            size_t scene_count = 0;
            uint32_t ssao_instance_count = 0;
            uint32_t bloom_instance_count = 0;
            char name_buf[64];

            const fg::ResourceId rid_present = graph.importTexture("present", present_.color);
            fg::ResourceId rid_fg_tmp = rs_.fg_temp_a_
                                            ? graph.importTexture("pg_temp_half", rs_.fg_temp_a_->color())
                                            : fg::INVALID_RESOURCE;

            for (uint32_t nid : pg.compiledOrder())
            {
                GraphNode *node = nodeById(nid);
                if (!node || !node->live) continue;

                graph.setRecordingNode(nid);
                switch (node->kind)
                {
                case GraphNodeKind::DirectionalShadow:
                {
                    rs_.ensureShadowMap();
                    if (rs_.shadow_rt_)
                    {
                        std::snprintf(name_buf, sizeof(name_buf), "shadow_%u", node->id);
                        const fg::ResourceId rid_sh = graph.importTexture(name_buf, rs_.shadow_rt_->color());
                        graph.addPass(node->title)
                            .write(rid_sh, fg::Access::ColorWrite)
                            .execute([this](const fg::ExecuteContext &)
                            {
                                drawShadowMap(rs_.shadow_rt_->target(), rs_.shadow_csm_, rs_.opaque_items_);
                            });
                        last_produced = setOutput(node->id, 0, rs_.shadow_rt_->color(),
                                                  rs_.shadow_rt_size_, rs_.shadow_rt_size_, Encoding::Data, rid_sh);
                        rs_.graph_node_textures_[node->id] = last_produced.tex;
                    }
                    break;
                }
                case GraphNodeKind::ScenePass:
                {
                    RenderTexturePtr scene_target = rs_.hdr_target_;
                    if (scene_count++ > 0)
                    {
                        auto &targets = rs_.graph_scene_targets_;
                        if (targets.size() < scene_count - 1) targets.resize(scene_count - 1);
                        auto &rt = targets[scene_count - 2];
                        if (!rt || rt->width() != fw || rt->height() != fh)
                            rt = rs_.createRenderTexture("graph.scene", fw, fh, true, true);
                        if (!rt) break;
                        scene_target = rt;
                    }
                    const TargetRef camera = scene_target->target();
                    const fg::ResourceId rid_hdr = graph.importTexture("scene_hdr", camera.color);
                    const fg::ResourceId rid_depth = graph.importTexture("scene_depth", camera.depth, true);
                    const PinState sh_in = getInput(node->id, 0);
                    releaseConsumedInput(node->id, 0);
                    const bool show_sky = node->params.x >= 0.5f;
                    auto &b = graph.addPass(node->title)
                                  .write(rid_hdr, fg::Access::ColorWrite)
                                  .write(rid_depth, fg::Access::DepthWrite);
                    if (sh_in.fg_rid != fg::INVALID_RESOURCE) b.read(sh_in.fg_rid, fg::Access::Sample);
                    b.execute([this, camera, show_sky, node, &scene_count](const fg::ExecuteContext &)
                    {
                        if (node->scene_layers & SceneTransparent) prepareMainGaussians();
                        if (scene_count > 1) uploadSharedUniforms(node);
                        const ShadingMode prev_shading = shading_;
                        setPassShading(node->sceneShading());

                        runEvent(CameraEvent::BeforeScene, camera);
                        drawSceneOpaque(camera, show_sky && rs_.settings_.show_skybox, node->scene_layers & SceneOpaque);
                        runEvent(CameraEvent::AfterOpaque, camera);
                        setTarget(camera);
                        setMainView();
                        drawTransparentScene(mainTransparent(), node->scene_layers);
                        if (node->scene_layers & SceneTransparent) drawGaussianClouds();
                        if (node->scene_layers & SceneDebug) drawDebugLines();
                        if (node->scene_layers & SceneWorldText) drawTextComponents(false);
                        runEvent(CameraEvent::AfterTransparent, camera);
                        for (const CommandBufferPtr &cb : rs_.once_)
                            if (cb) execute(*cb, camera);
                        runEvent(CameraEvent::BeforePost, camera);
                        flushBatch();
                        endPass();

                        setPassShading(prev_shading);
                    });
                    RHI::RHITexture *out_hdr_tex = camera.color;
                    fg::ResourceId out_hdr_rid = rid_hdr;
                    if (scene_count == 1) addAtmosphere(graph,camera,out_hdr_rid,rid_depth,out_hdr_tex);
                    if (scene_count == 1 && !has_explicit_taa_node && taa_active_ && rs_.ensureTaaTargets(fw, fh, cmd_))
                    {
                        RenderTexturePtr taa_dst = rs_.taa_history_[rs_.taa_write_index_];
                        RenderTexturePtr taa_prev = rs_.taa_history_[1u - rs_.taa_write_index_];
                        const fg::ResourceId rid_taa = graph.importTexture("pg_auto_taa", taa_dst->color());
                        graph.addPass("TAA Resolve")
                            .read(out_hdr_rid, fg::Access::Sample)
                            .read(rid_depth, fg::Access::Sample)
                            .write(rid_taa, fg::Access::ColorWrite)
                            .execute([this, taa_dst, taa_prev, camera, out_hdr_tex](const fg::ExecuteContext &)
                            {
                                resolveTaaInto(taa_dst, taa_prev, out_hdr_tex, camera.depth,
                                               rs_.settings_.taa_blend, rs_.settings_.taa_variance_gamma,
                                               rs_.settings_.taa_sharpen);
                            });
                        out_hdr_tex = taa_dst->color();
                        out_hdr_rid = rid_taa;
                    }
                    PinState hdr_img = setOutput(node->id, 0, out_hdr_tex, fw, fh, Encoding::HDR, out_hdr_rid);
                    setOutput(node->id, 1, camera.depth, fw, fh, Encoding::Data, rid_depth);
                    last_produced = hdr_img;
                    rs_.graph_node_textures_[node->id] = hdr_img.tex;
                    break;
                }
                case GraphNodeKind::TAA:
                {
                    const PinState hdr_in = getInput(node->id, 0);
                    const PinState dep_in = getInput(node->id, 1);
                    releaseConsumedInput(node->id, 0);
                    releaseConsumedInput(node->id, 1);
                    RHI::RHITexture *src_hdr = hdr_in.tex ? hdr_in.tex : rs_.hdr_target_->color();
                    RHI::RHITexture *src_dep = dep_in.tex ? dep_in.tex : camera.depth;
                    if (src_hdr && src_dep && rs_.ensureTaaTargets(fw, fh, cmd_))
                    {
                        RenderTexturePtr taa_dst = rs_.taa_history_[rs_.taa_write_index_];
                        RenderTexturePtr taa_prev = rs_.taa_history_[1u - rs_.taa_write_index_];
                        std::snprintf(name_buf, sizeof(name_buf), "taa_%u", node->id);
                        const fg::ResourceId rid_taa = graph.importTexture(name_buf, taa_dst->color());
                        const Math::Vec4 np = node->params;
                        auto &pb = graph.addPass(node->title).write(rid_taa, fg::Access::ColorWrite);
                        if (hdr_in.fg_rid != fg::INVALID_RESOURCE) pb.read(hdr_in.fg_rid, fg::Access::Sample);
                        if (dep_in.fg_rid != fg::INVALID_RESOURCE) pb.read(dep_in.fg_rid, fg::Access::Sample);
                        pb.execute([this, taa_dst, taa_prev, src_hdr, src_dep, np](const fg::ExecuteContext &)
                        {
                            resolveTaaInto(taa_dst, taa_prev, src_hdr, src_dep, np.x, np.y, np.z);
                        });
                        last_produced = setOutput(node->id, 0, taa_dst->color(), fw, fh, Encoding::HDR, rid_taa);
                        rs_.graph_node_textures_[node->id] = last_produced.tex;
                    }
                    break;
                }
                case GraphNodeKind::ScreenReflection:
                case GraphNodeKind::DepthOfField:
                case GraphNodeKind::ColorLut:
                case GraphNodeKind::FXAA:
                {
                    const auto kind = node->kind;
                    const bool needs_depth = kind == GraphNodeKind::ScreenReflection || kind == GraphNodeKind::DepthOfField;
                    const PinState src = getInput(nid, 0), depth = getInput(nid, 1);
                    const Math::Vec4 params = node->params;
                    node->bypass_reason = nullptr;
                    GpuTexture lut;
                    if (!node->enabled)
                        node->bypass_reason = "Disabled.";
                    else if (!src.tex || src.encoding == Encoding::Data)
                        node->bypass_reason = "Connect a color input.";
                    else if (needs_depth && (!depth.tex || src.encoding != Encoding::HDR))
                        node->bypass_reason = "Connect HDR and Scene Depth before HDR Composite.";
                    else if (kind == GraphNodeKind::ColorLut && src.encoding != Encoding::Linear)
                        node->bypass_reason = "Connect linear color from HDR Composite.";
                    else if (kind == GraphNodeKind::DepthOfField ? (params.z <= 0 || params.w <= 0) : params.x <= 0)
                        node->bypass_reason = "Effect strength is zero.";
                    else if (kind == GraphNodeKind::ColorLut)
                    {
                        lut = rs_.scene_->textures().acquireColorLut(node->asset);
                        if (!lut.valid()) node->bypass_reason = "Select an N*N by N LUT strip (N = 2 to 64).";
                    }

                    int32_t slot = -1;
                    RenderTexturePtr dst;
                    const bool direct = nid == terminal && kind == GraphNodeKind::FXAA &&
                                        src.encoding == Encoding::Linear && src.w == fw && src.h == fh;
                    if (!node->bypass_reason && !direct)
                    {
                        dst = acquirePooledTarget(fw, fh, slot);
                        if (!dst) node->bypass_reason = "Render target unavailable.";
                    }
                    if (needs_depth) releaseConsumedInput(nid, 1);
                    if (node->bypass_reason)
                    {
                        // Alias the original producer and transfer all downstream
                        // reads before releasing ours (including forked chains).
                        const auto *link = pg.executionInput(nid, 0);
                        auto *owner = link ? pinAt(link->from_node, link->from_slot) : nullptr;
                        auto *out = pinAt(nid, 0);
                        if (owner && out && src.tex)
                        {
                            if (owner->alias) owner = owner->alias;
                            owner->remaining_reads += out->remaining_reads;
                            out->alias = owner;
                            last_produced = *owner;
                            rs_.graph_node_textures_[nid] = owner->tex;
                        }
                        releaseConsumedInput(nid, 0);
                        break;
                    }
                    releaseConsumedInput(nid, 0);
                    std::snprintf(name_buf, sizeof(name_buf), "camera_filter_%u", nid);
                    const auto rid = direct ? rid_present : graph.importTexture(name_buf, dst->color());
                    auto &pass = graph.addPass(node->title).read(src.fg_rid, fg::Access::Sample)
                                      .write(rid, fg::Access::ColorWrite);
                    if (direct) pass.sideEffect();
                    if (needs_depth) pass.read(depth.fg_rid, fg::Access::Sample);
                    pass.execute([this, dst, direct, src, depth, params, kind, fw, fh, filter_mode = node->mode, lut_tex = lut.texture,
                                  lut_size = lut.height](const fg::ExecuteContext &)
                    {
                        FgParamsUBO u{};
                        u.p0 = GpuVec4(1.f / fw, 1.f / fh, main_view_.near_plane, main_view_.far_plane);
                        u.p1 = GpuVec4(params.x, params.y, params.z, params.w);
                        if (kind == GraphNodeKind::FXAA)
                        {
                            u.p3.x = src.encoding == Encoding::Display ? 1.f : 0.f;
                            if (direct) setDisplayTransfer(u);
                            drawEffect(direct ? present_ : dst->target(), "post/fxaa.frag",
                                       rs_.fgSingleSet(rs_.fg_single_layout_, src.tex),
                                       rs_.frames_.pushUniform(u), rs_.fg_single_layout_);
                        }
                        else if (kind == GraphNodeKind::ColorLut)
                        {
                            u.p1.y = float(lut_size);
                            u.p1.z = filter_mode == 1 ? 1.f : 0.f;
                            drawEffect(dst->target(), "post/color_lut.frag", rs_.fgCompositeSet(src.tex, lut_tex, nullptr),
                                       rs_.frames_.pushUniform(u), rs_.fg_composite_layout_);
                        }
                        else
                        {
                            // View-space plane normal (world up) and signed eye height for SSR.
                            const auto &m = main_view_.view.m;
                            u.p2 = GpuVec4(m[4], m[5], m[6], main_view_.position.y - params.y);
                            u.p3.x = main_view_.orthographic ? 1.f : 0.f;
                            if (kind == GraphNodeKind::ScreenReflection)
                            {
                                const uint32_t steps = filter_mode == 2 ? 96u : filter_mode == 1 ? 64u : 32u;
                                const auto budget = std::min(steps, rs_.stats_.quality.limits.reflection_steps);
                                u.p3.y = float(budget);
                                rs_.stats_.reflection_steps = std::max(rs_.stats_.reflection_steps, budget);
                            }
                            u.p3.w = main_view_.depth_zero_to_one ? 1.f : 0.f;
                            const char *shader = kind == GraphNodeKind::DepthOfField ?
                                                 rs_.stats_.quality.depthOfFieldShader() : "post/screen_reflection.frag";
                            drawEffect(dst->target(), shader, rs_.fgColorDepthSet(src.tex, nullptr, depth.tex),
                                       pushFgParams(u), rs_.fg_color_depth_layout_);
                        }
                    });
                    if (direct)
                    {
                        fused = true;
                        output = "fxaa";
                        break;
                    }
                    last_produced = setOutput(nid, 0, dst->color(), fw, fh, src.encoding, rid, slot);
                    rs_.graph_node_textures_[nid] = dst->color();
                    break;
                }
                case GraphNodeKind::SSAO:
                case GraphNodeKind::Bloom:
                {
                    const bool ao = node->kind == GraphNodeKind::SSAO;
                    const PinState input = getInput(nid, 0);
                    auto *src = input.tex ? input.tex : (ao ? camera.depth : camera.color);
                    auto dst = ao ? rs_.fg_ao_final_ : rs_.fg_bloom_final_;
                    int32_t slot = -1;
                    auto &count = ao ? ssao_instance_count : bloom_instance_count;
                    if (dst && count++ > 0) dst = acquirePooledTarget(dst->width(), dst->height(), slot);
                    releaseConsumedInput(nid, 0);
                    if (!dst || !src) break;
                    const auto np = node->params;
                    std::snprintf(name_buf, sizeof(name_buf), "%s_%u", ao ? "ssao" : "bloom", nid);
                    const std::string prefix = name_buf;
                    const auto rid = graph.importTexture(prefix, dst->color());
                    graph.addPass(prefix + (ao ? ".raw" : ".bright")).read(input.fg_rid)
                        .write(rid, fg::Access::ColorWrite)
                        .execute([this, fw, fh, np, src, dst, ao](const fg::ExecuteContext &)
                        {
                            FgParamsUBO u{};
                            auto *layout = ao ? rs_.fg_nearest_layout_ : rs_.fg_single_layout_;
                            if (ao)
                            {
                                u.p0 = GpuVec4(1.f / fw, 1.f / fh, main_view_.near_plane, main_view_.far_plane);
                                u.p1 = GpuVec4(np.x, rs_.settings_.ssao_bias, np.y, np.z);
                                u.p3.w = rs_.device_->info().clip_depth_zero_to_one ? 1.f : 0.f;
                            }
                            else
                            {
                                u.p1.z = np.x;
                                u.p4.z = np.y;
                            }
                            drawEffect(dst->target(), ao ? "post/ssao.frag" : "post/bloom_bright.frag",
                                       rs_.fgSingleSet(layout, src), ao ? pushFgParams(u) : rs_.frames_.pushUniform(u), layout);
                        });
                    addHalfBlur(graph, rid, rid_fg_tmp, dst, std::max(.2f, np.w), prefix, true);
                    const float gain = ao ? 1.f : std::max(0.f, np.z / .62f);
                    last_produced = setOutput(nid, 0, dst->color(), dst->width(), dst->height(),
                                              Encoding::Data, rid, slot, gain);
                    rs_.graph_node_textures_[nid] = dst->color();
                    break;
                }
                case GraphNodeKind::HdrComposite:
                {
                    int32_t out_slot = -1;
                    const bool direct = nid == terminal;
                    RenderTexturePtr dst_rt;
                    if (!direct)
                    {
                        dst_rt = acquirePooledTarget(fw, fh, out_slot);
                        if (!dst_rt) break;
                    }
                    const PinState hdr_in = getInput(node->id, 0);
                    const PinState ao_in  = getInput(node->id, 1);
                    const PinState bl_in  = getInput(node->id, 2);
                    releaseConsumedInput(node->id, 0);
                    releaseConsumedInput(node->id, 1);
                    releaseConsumedInput(node->id, 2);

                    RHI::RHITexture *hdr_tex = hdr_in.tex ? hdr_in.tex : rs_.white_;
                    std::snprintf(name_buf, sizeof(name_buf), "hdr_comp_%u", node->id);
                    const auto rid_out = direct ? rid_present : graph.importTexture(name_buf, dst_rt->color());
                    const Math::Vec4 np = node->params;
                    const int tm_mode = node->mode;

                    auto &pb = graph.addPass(node->title).write(rid_out, fg::Access::ColorWrite);
                    if (direct) pb.sideEffect();
                    if (hdr_in.fg_rid != fg::INVALID_RESOURCE) pb.read(hdr_in.fg_rid, fg::Access::Sample);
                    if (ao_in.fg_rid != fg::INVALID_RESOURCE)  pb.read(ao_in.fg_rid, fg::Access::Sample);
                    if (bl_in.fg_rid != fg::INVALID_RESOURCE)  pb.read(bl_in.fg_rid, fg::Access::Sample);
                    pb.execute([this, dst_rt, direct, hdr_tex, ao_in, bl_in, np, tm_mode](const fg::ExecuteContext &)
                    {
                        FgParamsUBO u{};
                        u.p2.z = std::max(0.01f, np.x); // exposure
                        u.p2.w = 1.0f;                  // stay linear in intermediate float RT
                        u.p3.x = (float)tm_mode;        // 0 None, 1 Reinhard, 2 ACES
                        u.p3.y = 0.0f;                  // no UV flip between offscreen RTs
                        u.p3.z = np.y * bl_in.gain;     // bloom weight * upstream Bloom intensity gain
                        u.p4.x = ao_in.tex ? 1.0f : 0.0f;
                        u.p4.y = bl_in.tex ? 1.0f : 0.0f;
                        u.p4.z = np.z;                  // ao weight
                        u.p4.w = np.w;                  // vignette
                        if (direct) setDisplayTransfer(u);
                        auto *set = rs_.fgCompositeSet(hdr_tex, ao_in.tex, bl_in.tex);
                        drawEffect(direct ? present_ : dst_rt->target(), "post/fg_composite.frag",
                                   set, rs_.frames_.pushUniform(u), rs_.fg_composite_layout_);
                    });
                    if (direct)
                    {
                        fused = true;
                        output = "composite";
                        break;
                    }
                    last_produced = setOutput(node->id, 0, dst_rt->color(), fw, fh, Encoding::Linear, rid_out, out_slot);
                    rs_.graph_node_textures_[node->id] = last_produced.tex;
                    break;
                }
                case GraphNodeKind::RayTrace:
                case GraphNodeKind::HybridTrace:
                {
                    const auto &source = node->kind == GraphNodeKind::RayTrace ? rs_.ray_source_ : rs_.hybrid_source_;
                    const RHI::Feature requested = node->kind == GraphNodeKind::RayTrace ?
                        RHI::Feature{"ray_trace", "Sphere ray tracer"} : RHI::Feature{"hybrid_trace", "Hybrid ray query"};
                    if (!source)
                    {
                        recordRoute(*node, requested, {}, "No ray source registered");
                        break;
                    }
                    int32_t slot = -1;
                    auto dst = acquirePooledTarget(fw, fh, slot);
                    if (!dst)
                    {
                        recordRoute(*node, requested, {}, "Ray output target allocation failed");
                        break;
                    }
                    auto rid = graph.importTexture(node->title, dst->color());
                    graph.addPass(node->title).write(rid).execute([this, dst, node, source, requested](const fg::ExecuteContext &)
                    {
                        endPass();
                        if (Profile::current) Profile::current->beginPass("Source / " + node->title, node->id, false, false);
                        auto image = source(*node, main_view_, cmd_, inspecting_);
                        if (node->kind == GraphNodeKind::HybridTrace && image.color)
                        {
                            rs_.stats_.hybrid_width = image.color->width();
                            rs_.stats_.hybrid_height = image.color->height();
                        }
                        if (image.ray_queue)
                        {
                            ++rs_.stats_.ray_queues;
                            rs_.stats_.ray_tile_capacity += image.ray_tile_capacity;
                            rs_.stats_.ray_tile_overlay |= image.ray_tile_overlay;
                        }
                        if (Profile::current) Profile::current->endPass();
                        if (!image.color && image.error.empty()) image.error = "Ray source produced no image";
                        if (!*image.route.id)
                        {
                            image.route = requested;
                            image.route.support = RHI::Support::Full;
                            image.route.path = "external";
                            image.route.implementation = RHI::Implementation::External;
                            image.route.cause = RHI::Cause::None;
                        }
                        recordRoute(*node, image.route, image.fallback_reason, image.error);
                        for (const auto &pass : image.passes)
                        {
                            pass_name_ = pass.texture->name();
                            pass_node_ = node->id;
                            captureAttachment(pass.texture, pass.display, image.row0_top);
                        }
                        setTarget(dst->target());
                        clearTarget(true, Math::Color::black(), false, 1);
                        if (image.color) fullscreenEx(image.color, image.color->width(), image.color->height(), PostEffect::None,
                            Math::Vec4(1), Math::Color::white(), false, 1, 1, TonemapMode::None, 0, 1, image.row0_top);
                        endPass();
                    });
                    last_produced = setOutput(nid, 0, dst->color(), fw, fh, Encoding::Display, rid, slot);
                    rs_.graph_node_textures_[nid] = dst->color();
                    break;
                }
                case GraphNodeKind::ScreenText:
                case GraphNodeKind::CameraCommands:
                case GraphNodeKind::GaussianSplats:
                case GraphNodeKind::CustomCommands:
                case GraphNodeKind::PostProcess:
                case GraphNodeKind::GaussianBlur:
                case GraphNodeKind::SobelEdge:
                case GraphNodeKind::ChromaticAberration:
                case GraphNodeKind::ColorGrade:
                case GraphNodeKind::StylizedFX:
                {
                    int32_t out_slot = -1;
                    RenderTexturePtr dst_rt = acquirePooledTarget(fw, fh, out_slot);
                    if (!dst_rt) break;
                    const PinState src_in = getInput(node->id, 0);
                    releaseConsumedInput(node->id, 0);

                    RHI::RHITexture *src_tex = src_in.tex ? src_in.tex : last_produced.tex;
                    const uint32_t sw = src_in.tex ? src_in.w : fw;
                    const uint32_t sh = src_in.tex ? src_in.h : fh;
                    const bool auto_tm = src_in.encoding == Encoding::HDR;

                    PostEffect fx = PostEffect::None;
                    Math::Vec4 fx_params = node->params;
                    // A cloud tint applies to its instances only, never to the background.
                    Math::Color fx_tint = node->kind == GraphNodeKind::GaussianSplats ? Math::Color::white() : node->tint;
                    float vig = 0.0f;
                    float sat = 1.0f;

                    if (node->kind == GraphNodeKind::PostProcess) fx = PostEffect(std::clamp(node->mode, 0, int(PostEffect::Count)-1));
                    else if (node->kind == GraphNodeKind::GaussianBlur) fx = PostEffect::Blur;
                    else if (node->kind == GraphNodeKind::SobelEdge) fx = PostEffect::Edge;
                    else if (node->kind == GraphNodeKind::ChromaticAberration) fx = PostEffect::Chromatic;
                    else if (node->kind == GraphNodeKind::ColorGrade)
                    {
                        fx = node->mode == 1 ? PostEffect::Sepia
                             : node->mode == 2 ? PostEffect::Grayscale
                             : node->mode == 3 ? PostEffect::Invert
                                               : PostEffect::Tint;
                        sat = std::max(0.0f, node->params.y);
                        vig = std::max(0.0f, node->params.z);
                    }
                    else if (node->kind == GraphNodeKind::StylizedFX)
                    {
                        fx = node->mode == 1 ? PostEffect::Posterize
                             : node->mode == 2 ? PostEffect::Scanline
                                               : PostEffect::Pixelate;
                    }

                    std::snprintf(name_buf, sizeof(name_buf), "fx_%u", node->id);
                    const fg::ResourceId rid_out = graph.importTexture(name_buf, dst_rt->color());
                    auto &pb = graph.addPass(node->title).write(rid_out, fg::Access::ColorWrite);
                    if (src_in.fg_rid != fg::INVALID_RESOURCE) pb.read(src_in.fg_rid, fg::Access::Sample);
                    pb.execute([this, dst_rt, src_tex, sw, sh, fx, fx_params, fx_tint, auto_tm, vig, sat, node, src_in](const fg::ExecuteContext &)
                    {
                        GaussianBatch splats;
                        if (node->kind == GraphNodeKind::GaussianSplats)
                        {
                            std::string error;
                            const auto *cloud = rs_.getOrLoadGaussianCloud(node->asset, &error);
                            if (cloud)
                            {
                                auto settings = Gaussian::SplatSettings::gsplatExact();
                                settings.size_scale = node->params.x;
                                settings.opacity_scale = node->params.y;
                                settings.max_screen_radius = node->params.z;
                                settings.tint = node->tint;
                                settings.srgb_to_linear = src_in.tex && src_in.encoding != Encoding::Display;
                                prepareGaussianClouds(main_view_, dst_rt->width(), dst_rt->height(), {{cloud, settings}}, splats);
                            }
                            if (!error.empty()) rs_.stats_.gaussian.diagnostic = error;
                            recordRoute(*node, {"gaussian_splats", "Gaussian splats", RHI::Support::Full, "raster", "",
                                        RHI::Implementation::Native, cloud ? RHI::Cause::None : RHI::Cause::SceneInput},
                                        {}, cloud ? "" : error);
                        }
                        setTarget(dst_rt->target());
                        clearTarget(true, Math::Color(0, 0, 0, 1), false, 1.0f);
                        const bool commands = node->kind == GraphNodeKind::CameraCommands || node->kind == GraphNodeKind::CustomCommands ||
                                              node->kind == GraphNodeKind::GaussianSplats || node->kind == GraphNodeKind::ScreenText;
                        if (!commands || src_in.tex)
                            fullscreenEx(src_tex, sw, sh, fx, fx_params, fx_tint, auto_tm,
                                     rs_.settings_.exposure, 1.0f, rs_.settings_.tonemap_mode,
                                     vig, sat, false);
                        if (commands)
                        {
                            graph_backbuffer_ = &dst_rt->target();
                            if (node->kind == GraphNodeKind::CameraCommands)
                            {
                                const auto event = CameraEvent(std::clamp(node->mode, 0, int(CameraEvent::Count)-1));
                                if (event == CameraEvent::Overlay) drawThroughOverlay(*graph_backbuffer_);
                                else runEvent(event, *graph_backbuffer_, true);
                            }
                            else if (node->kind == GraphNodeKind::GaussianSplats)
                                drawGaussianClouds(splats);
                            else if (node->kind == GraphNodeKind::ScreenText)
                            {
                                drawThroughScreenText(*graph_backbuffer_);
                                flushBatch();
                            }
                            else
                                for (const auto &cb : rs_.custom_) if (cb) execute(*cb, *graph_backbuffer_);
                            graph_backbuffer_ = nullptr;
                        }
                        endPass();
                    });

                    const auto encoding = auto_tm ? Encoding::Linear : src_in.tex ? src_in.encoding : Encoding::Display;
                    last_produced = setOutput(node->id, 0, dst_rt->color(), fw, fh, encoding, rid_out, out_slot);
                    rs_.graph_node_textures_[node->id] = last_produced.tex;
                    break;
                }
                case GraphNodeKind::TwoWayBlend:
                {
                    int32_t out_slot = -1;
                    RenderTexturePtr dst_rt = acquirePooledTarget(fw, fh, out_slot);
                    if (!dst_rt) break;
                    const PinState in_a = getInput(node->id, 0);
                    const PinState in_b = getInput(node->id, 1);
                    releaseConsumedInput(node->id, 0);
                    releaseConsumedInput(node->id, 1);

                    RHI::RHITexture *tex_a = in_a.tex ? in_a.tex : rs_.white_;
                    RHI::RHITexture *tex_b = in_b.tex ? in_b.tex : tex_a;
                    const bool tm_a = in_a.encoding == Encoding::HDR;
                    const bool tm_b = in_b.encoding == Encoding::HDR;
                    const int blend_mode = node->mode;
                    const float factor = Math::clampf(node->params.x, 0.0f, 1.0f);
                    const float line_w = std::max(0.0f, node->params.y);

                    std::snprintf(name_buf, sizeof(name_buf), "blend_%u", node->id);
                    const fg::ResourceId rid_out = graph.importTexture(name_buf, dst_rt->color());
                    auto &pb = graph.addPass(node->title).write(rid_out, fg::Access::ColorWrite);
                    if (in_a.fg_rid != fg::INVALID_RESOURCE) pb.read(in_a.fg_rid, fg::Access::Sample);
                    if (in_b.fg_rid != fg::INVALID_RESOURCE) pb.read(in_b.fg_rid, fg::Access::Sample);
                    pb.execute([this, dst_rt, fw, fh, tex_a, tex_b, tm_a, tm_b, blend_mode, factor, line_w](const fg::ExecuteContext &)
                    {
                        if (blend_mode == 2 || blend_mode == 3)
                        {
                            // Additive Glow (mode 2) or Multiply Mask (mode 3) via fg_composite.frag
                            FgParamsUBO u{};
                            u.p2.z = 1.0f; // exposure
                            u.p2.w = 1.0f; // linear
                            u.p3.x = 0.0f; // clamp
                            u.p3.y = 0.0f;
                            u.p3.z = factor;
                            u.p4.x = (blend_mode == 3) ? 1.0f : 0.0f;
                            u.p4.y = (blend_mode == 2) ? 1.0f : 0.0f;
                            u.p4.z = factor;
                            const uint32_t off = pushFgParams(u);
                            auto *set = (blend_mode == 2)
                                            ? rs_.fgCompositeSet(tex_a, nullptr, tex_b)
                                            : rs_.fgCompositeSet(tex_a, tex_b, nullptr);
                            drawEffect(dst_rt->target(), "post/fg_composite.frag", set, off, rs_.fg_composite_layout_);
                        }
                        else
                        {
                            setTarget(dst_rt->target());
                            clearTarget(true, Math::Color(0, 0, 0, 1), false, 1.0f);
                            fullscreenEx(tex_a, fw, fh, PostEffect::None, Math::Vec4(1, 1, 0, 0),
                                         Math::Color::white(), tm_a, rs_.settings_.exposure, 1.0f,
                                         rs_.settings_.tonemap_mode, 0.0f, 1.0f, false);
                            if (blend_mode == 0)
                            {
                                // Split-Screen Wipe: draw Branch B in right region [split_x..fw]
                                const float split_x = factor * (float)fw;
                                if (split_x < (float)fw - 0.5f)
                                {
                                    rect2DUV(split_x, 0.0f, (float)fw - split_x, (float)fh,
                                             Math::Vec2(factor, 1.0f), Math::Vec2(1.0f, 0.0f),
                                             Math::Color::white(), tex_b, rs_.linear_clamp_);
                                }
                                if (line_w > 0.05f)
                                {
                                    line2D(Math::Vec2(split_x, 0.0f), Math::Vec2(split_x, (float)fh),
                                           Math::Color(0.18f, 0.94f, 1.0f, 0.95f), line_w);
                                }
                                flushBatch();
                            }
                            else
                            {
                                // Crossfade Mix (alpha blend Branch B on top of Branch A)
                                (void)tm_b;
                                rect2DUV(0.0f, 0.0f, (float)fw, (float)fh,
                                         Math::Vec2(0.0f, 1.0f), Math::Vec2(1.0f, 0.0f),
                                         Math::Color(1.0f, 1.0f, 1.0f, factor), tex_b, rs_.linear_clamp_);
                                flushBatch();
                            }
                            endPass();
                        }
                    });

                    // Preserve display-referred external sources. Two linear branches
                    // remain linear until Viewport Output, including after a wipe.
                    const auto encoding = in_a.encoding == Encoding::Display || in_b.encoding == Encoding::Display
                        ? Encoding::Display : Encoding::Linear;
                    last_produced = setOutput(node->id, 0, dst_rt->color(), fw, fh, encoding, rid_out, out_slot);
                    rs_.graph_node_textures_[node->id] = last_produced.tex;
                    break;
                }
                case GraphNodeKind::ViewportOutput:
                {
                    const PinState final_in = getInput(node->id, 0);
                    if (final_in.tex) last_produced = final_in;
                    break;
                }
                default:
                    break;
                }
            }

            rs_.graph_scene_targets_.resize(scene_count ? scene_count - 1 : 0);
            rs_.graph_rt_pool_.resize(peak_rt_slots);
            pg.setLastPeakTransientTargets((uint32_t)peak_rt_slots);

            // If Solo mode is active, display that node's primary output
            if (pg.soloNode() != 0)
            {
                if (const PinState *sp = pinAt(pg.soloNode(), 0))
                {
                    if (sp->tex) last_produced = *sp;
                }
            }

            graph.setRecordingNode(0);
            for (uint32_t id : pg.compiledOrder())
                if (nodeById(id)->kind == GraphNodeKind::ViewportOutput) graph.setRecordingNode(id);
            // Terminal present pass (applies display gamma & row0_top orientation once)
            if (!fused)
            {
                auto &p_out = graph.addPass("viewport_output")
                                  .write(rid_present, fg::Access::ColorWrite)
                                  .sideEffect();
                if (last_produced.fg_rid != fg::INVALID_RESOURCE)
                    p_out.read(last_produced.fg_rid, fg::Access::Sample);
                p_out.execute([this, last_produced](const fg::ExecuteContext &)
                {
                    setTarget(present_);
                    clearTarget(true, Math::Color(0, 0, 0, 1), true, 1.0f);
                    const bool flip = present_.row0_top;
                    RHI::RHITexture *src = last_produced.tex ? last_produced.tex : rs_.white_;
                    const bool hdr = last_produced.encoding == Encoding::HDR;
                    const bool encode = hdr || last_produced.encoding == Encoding::Linear;
                    // The fullscreen shader couples tone mapping and gamma. Use
                    // unity exposure and identity mapping for linear LDR inputs.
                    fullscreenEx(src, last_produced.w, last_produced.h, PostEffect::None,
                                 Math::Vec4(1, 1, 0, 0), Math::Color::white(),
                                 encode, hdr ? rs_.settings_.exposure : 1.f, graph_gamma_,
                                 hdr ? rs_.settings_.tonemap_mode : TonemapMode::None, 0.0f, 1.0f, flip, graph_srgb_);
                    // Leave present pass open for 2D overlay & ImGui finish()
                });
            }

            if (!graph.compile())
            {
                std::fill(std::begin(graph_events_), std::end(graph_events_), false);
                graph_screen_text_ = false;
                output = "fallback";
                fallbackToForward("Visual graph frame compilation failed");
                return;
            }
            graph.execute(cmd_);

            auto scene_end = std::chrono::steady_clock::now();
            rs_.stats_.scene_ms =
                std::chrono::duration<double, std::milli>(scene_end - scene_start).count();

            presentOverlays();
            rs_.stats_.present_ms =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - scene_end).count();
        }

        //==================================================================
        // Scene synchronisation (RenderSystem::update)
        //==================================================================
        void RenderSystem::update(ECS::World &world, float delta_time)
        {
            if (!initialized_) return;
            syncFromWorld(world, delta_time);
        }

        void RenderSystem::syncFromWorld(ECS::World &world, float delta_time)
        {
            GS_ZONE_N("RenderSystem::syncFromWorld");
            (void)delta_time;
            if (!scene_) return;
            world_ = &world;

            bool camera_found = false;
            camera_aspect_override_ = 0.0f;
            world.each<ECS::CameraComponent>([&](ECS::Entity e, ECS::CameraComponent &cam)
            {
                if (camera_found || !cam.active) return;
                ECS::TransformComponent *t = world.getComponent<ECS::TransformComponent>(e);
                if (!t) return;
                camera_found = true;
                camera_.updateFromTransform(t->world_matrix);
                camera_.fov_degrees = cam.fov_degrees;
                camera_.near_plane = cam.near_plane;
                camera_.far_plane = cam.far_plane;
                camera_.orthographic = cam.orthographic;
                camera_.ortho_size = cam.ortho_size;
                camera_aspect_override_ = cam.aspect_override;
            });

            world.each<ECS::EnvironmentComponent>([&](ECS::Entity e, ECS::EnvironmentComponent &env)
            {
                (void)e;
                settings_.env_intensity = env.env_intensity;
                settings_.env_rotation_degrees = env.env_rotation_degrees;
                settings_.show_skybox = env.show_skybox;
                settings_.use_ibl = env.use_ibl;
                // Keep the dirty bit until a consumer actually needs a cube.
                // An unlit scene with both switches off should not submit a
                // full environment bake on its first frame.
                if (env.ibl_dirty && (env.use_ibl || env.show_skybox))
                {
                    IblBakeSettings bake;
                    bake.cubemap_size = env.cubemap_size;
                    bake.irradiance_size = env.irradiance_size;
                    bake.prefiltered_size = env.prefiltered_size;
                    bake.brdf_lut_size = env.brdf_lut_size;
                    bool ok = env.hdr_equirect_path.empty() ? bakeProceduralIBL(bake) : bakeIBL(env.hdr_equirect_path, bake);
                    env.ibl_dirty = !ok;
                    if (ok) settings_.sky_mode = SkyMode::Cubemap;
                }
            });
        }

        //==================================================================
        // Frame entry points
        //==================================================================
        void RenderSystem::sampleResolution(const std::shared_ptr<Profile::GPU> &gpu)
        {
            const bool calibrate = calibratingQuality();
            if ((!settings_.dynamic_resolution && !calibrate) || settings_.pipeline_mode == PipelineMode::Custom ||
                stats_.editor_skipped_main) return;
            auto &pending = resolution_pending_;
            // Bound retention if the driver stops returning queries. Never poll
            // synchronously or infer GPU cost from simulation delta or vsync.
            if (pending.size() >= 8) pending.pop_front();
            if (gpu) pending.push_back(gpu);
            if (missing_timings_ < 8 && ++missing_timings_ == 8)
            {
                resolution_ms_ = 0;
                resolution_.resetSamples();
                calibration_.interrupt();
            }
            while (!pending.empty() && pending.front()->ready.load())
            {
                const double ms = pending.front()->ms;
                pending.pop_front();
                if (!ResolutionController::validTiming(ms))
                {
                    calibration_.interrupt();
                    resolution_.sample(ms);
                    continue;
                }
                missing_timings_ = 0;
                resolution_ms_ = ms;
                const bool changed = calibrate && calibration_.observe(ms, stats_.quality.effective);
                if (resolution_.sample(ms) || changed)
                {
                    pending.clear(); // remaining results belong to the old size or tier
                    calibration_.interrupt();
                    break;
                }
            }
            if (calibrate) calibration_.submitted();
            if (!settings_.dynamic_resolution && !calibration_.active()) pending.clear();
        }

        void RenderSystem::prepareResolution(RHI::RHICommandBuffer *cmd, const TargetRef &output)
        {
            const bool custom = settings_.pipeline_mode == PipelineMode::Custom;
            const bool automatic = !custom && settings_.dynamic_resolution;
            if (resolution_.configure(automatic, settings_.resolutionCeiling(adaptive_cap_),
                                      settings_.min_render_scale, settings_.target_gpu_ms))
            {
                resolution_pending_.clear();
                resolution_ms_ = 0;
                missing_timings_ = 0;
            }
            stats_.output_width = output.width;
            stats_.output_height = output.height;
            stats_.render_scale = resolution_.scale();
            stats_.resolution_source = custom ? "custom" : !automatic ? "fixed" :
                                       resolution_ms_ > 0 ? "gpu" :
                                       missing_timings_ >= 8 ? "no_gpu_timing" : "awaiting_gpu";
            stats_.resolution_ms = resolution_ms_;
            stats_.vrs_requested = settings_.vrs_enabled;
            if (settings_.vrs_enabled)
                stats_.vrs.path = device_->info().supports_vrs ? "no_scene_pass" : "unsupported";
            const uint32_t w = ResolutionController::extent(custom ? width() : output.width, resolution_.scale());
            const uint32_t h = ResolutionController::extent(custom ? height() : output.height, resolution_.scale());
            if (w != hdr_target_->width() || h != hdr_target_->height())
            {
                if (hdr_target_->resizeDeferred(w, h, cmd))
                {
                    resetTaaHistory();
                    graph_node_textures_.clear();
                    scratch_targets_.clear();
                }
                else
                {
                    stats_.render_scale = float(hdr_target_->width()) / std::max(1u, output.width);
                    stats_.resolution_source = "allocation_failed";
                }
            }
            stats_.scene_width = hdr_target_->width();
            stats_.scene_height = hdr_target_->height();
        }

        void RenderSystem::executeFrame(RHI::RHICommandBuffer *cmd, ECS::World &world, float delta_time, const TargetRef &present,
                                        bool run_ui)
        {
            GS_ZONE_N("RenderSystem::executeFrame");
            world_ = &world;
            uint64_t keep_frame = stats_.frame_index;
            const bool wasAuto = stats_.quality.requested == EffectTier::Auto;
            stats_ = RenderStats();
            stats_.frame_index = keep_frame;
            stats_.quality = effectQuality();
            if (quality_device_.mobile && wasAuto != (stats_.quality.requested == EffectTier::Auto))
            {
                calibration_ = {};
                resolution_pending_.clear();
                resolution_.resetSamples();
                resolution_ms_ = 0;
                missing_timings_ = 0;
            }
            uploadSceneBackground(cmd);
            prepareResolution(cmd, game_view_target_ && game_view_target_->valid() ? game_view_target_->target() : present);
            terrain_.sync(world, *device_, scene_->textures(), frames_);
            stats_.terrain_tiles = terrain_.tileCount();
            stats_.terrain_uploads = terrain_.uploads;
            gpu_particles_.prepare(world, device_, frames_, cmd, stats_);
            skinning_.beginFrame();
            world.each<ECS::SkeletonComponent>([&](ECS::Entity entity, ECS::SkeletonComponent &s)
            {
                auto *mc = world.getComponent<ECS::MeshComponent>(entity);
                auto *bound = binding(entity);
                if (!mc || !mc->visible || !bound || !s.initialized || !s.model || s.model != mc->model) return;
                if (s.ik_solved) ++stats_.ik_solved;
                if (s.lod_stride > 1) ++stats_.lod_characters;
                for (auto &out : s.skinned_meshes)
                {
                    const size_t index = size_t(out.mesh_index);
                    if (index >= bound->mesh_indices.size() || index >= s.model->meshes.size()) continue;
                    if (!mc->mesh_indices.empty() && std::find(mc->mesh_indices.begin(), mc->mesh_indices.end(),
                        out.mesh_index) == mc->mesh_indices.end()) continue;
                    auto *mesh = scene_->mesh(bound->mesh_indices[index]);
                    if (!mesh) continue;
                    bool dispatched = false;
                    if (!out.hasMorph() && s.gpu_skinning && s.model->meshes[index].has_skin &&
                        skinning_.prepare(device_, frames_, cmd, mesh->vertex_buffer, mesh->vertex_count,
                                          out, s.pose_revision, dispatched))
                    {
                        ++stats_.skin_gpu;
                        if (dispatched) ++stats_.skin_dispatches;
                    }
                    else
                    {
                        Animation::ensureCpuSkin(s, out);
                        ++stats_.skin_cpu;
                    }
                }
            });
            skinning_.endFrame(frames_);
            gpu_driven_.beginFrame(frames_.slot(), settings_.async_compute);
            meshlet_.beginFrame(frames_.slot());
            stats_.gpu_driven_path = (settings_.gpu_driven_enabled && gpu_driven_.ready()) ? gpu_driven_.pathName() : "off";
            stats_.meshlet_path = (settings_.mesh_shader_enabled && meshlet_.ready()) ? meshlet_.pathName() : "off";
            time_ += delta_time;
            ++exec_serial_;
            FrameExecutor exec(*this, cmd, &world, delta_time, present, exec_serial_);
            exec.run(run_ui);
            collectPostStats();
            // Drop stale sizes after a short grace period. RenderTexture defers
            // GPU destruction until all referencing commands are retired.
            scratch_targets_.erase(std::remove_if(scratch_targets_.begin(), scratch_targets_.end(),
                [this](const ScratchTarget &s) { return stats_.frame_index - s.last_frame > 3; }), scratch_targets_.end());
            stats_.cull_queue = gpu_driven_.queueStats();
            stats_.meshes = (uint32_t)scene_->meshCount();
            stats_.materials = (uint32_t)scene_->materialCount();
            stats_.uniform_bytes = frames_.uniformBytesUsed();
        }

        void RenderSystem::finishFrame()
        {
            gaussian_submissions_.clear();
            if (stats_.frame_index % 60u == 0u)
            {
                for (auto it = gaussian_sources_.begin(); it != gaussian_sources_.end();)
                {
                    if (stats_.frame_index <= it->second.last_used + 180) { ++it; continue; }
                    gaussian_gpu_.invalidateCloud(&it->second.cloud);
                    it = gaussian_sources_.erase(it);
                }
            }
            if (gaussian_gpu_.available() && stats_.frame_index % 60u == 0u)
                gaussian_gpu_.gcStaleClouds(stats_.frame_index);
            stats_.gaussian.gpu_buffer_bytes = gaussian_gpu_.gpuMemoryBytes();
            if (stats_.gaussian.failed) GEN_LOG_ERROR("[3DGS] %s", stats_.gaussian.diagnostic.c_str());
            setEditorViewportOutput({}, false);
            for (auto &cb : immediate_) cb.clear();
            world_2d_.clear();
            ui_canvas_.clear();
            screen_media_.clear();
            world_sprites_.clear();
            once_.clear();
            debug_vertices_.clear();
            warmup_.last = pipelines_.counts() - frame_start_;
            frame_start_ = pipelines_.counts();
            if (!warmup_.first_ready)
            {
                warmup_.first = warmup_.last;
                warmup_.first_ready = true;
            }
            ++stats_.frame_index;
            if (scene_) scene_->textures().setFrameStamp(stats_.frame_index);
        }

        TargetRef RenderSystem::swapchainTarget()
        {
            TargetRef t;
            RHI::RHIRenderPass *pass = device_->swapchainRenderPass();
            RHI::RHIFramebuffer *fb = device_->currentSwapchainFramebuffer();
            if (!pass || !fb) return t;
            if (!swapchain_load_pass_ || swapchain_load_format_ != device_->swapchainFormat())
            {
                RHI::RenderPassDesc d = pass->desc();
                d.name = "swapchain.load";
                d.attachments[0].load_op = RHI::LoadOp::Load;
                d.attachments[0].initial_layout = RHI::TextureLayout::PresentSrc;
                d.attachments[0].final_layout = RHI::TextureLayout::PresentSrc;
                swapchain_load_pass_ = device_->createRenderPass(d);
                swapchain_load_format_ = device_->swapchainFormat();
            }
            t.pass_clear = pass;
            t.pass_load = swapchain_load_pass_;
            t.framebuffer = fb;
            t.color_format = device_->swapchainFormat();
            t.depth_format = RHI::PixelFormat::Undefined;
            t.width = fb->width();
            t.height = fb->height();
            t.row0_top = device_->info().present_row0_top;
            t.hdr = false;
            t.identity = device_;
            return t;
        }

        void RenderSystem::renderFrame(ECS::World &world, float delta_time, bool present_to_swapchain)
        {
            GS_ZONE_N("RenderSystem::renderFrame");
            if (!initialized_) return;
            RHI::RHICommandBuffer *cmd = device_->currentCommandBuffer();
            if (!cmd)
            {
                GEN_LOG_WARN("[Render] no current command buffer (did the device begin a frame?)");
                return;
            }
            frames_.beginFrame(device_->currentFrameIndex());
            TargetRef present = present_to_swapchain ? swapchainTarget() : TargetRef();
            if (!present.valid())
            {
                if (!ensureCaptureTarget())
                {
                    GEN_LOG_ERROR("[Render] unable to allocate offscreen output");
                    finishFrame();
                    return;
                }
                present = capture_target_->target();
            }
            else if (!inspect_passes_ || game_view_target_) capture_target_.reset();
            executeFrame(cmd, world, delta_time, present, true);
            finishFrame();
        }

        bool RenderSystem::renderAndCapture(ECS::World &world, float delta_time, std::vector<uint8_t> &rgba_out,
                                            uint32_t &width, uint32_t &height)
        {
            GS_ZONE_N("RenderSystem::renderAndCapture");
            if (!initialized_ || !ensureCaptureTarget())
            {
                GEN_LOG_ERROR("[Render] renderAndCapture requires a valid offscreen output");
                return false;
            }
            // Offscreen frames run outside the swapchain loop: make sure no
            // in-flight frame still uses the current transient region.
            device_->waitIdle();
            frames_.beginFrame(frames_.slot());
            syncFromWorld(world, delta_time);

            RHI::RHICommandBuffer *cmd = device_->createCommandBuffer(RHI::CommandBufferUsage::OneTimeSubmit);
            if (!cmd) return false;
            cmd->begin(RHI::CommandBufferUsage::OneTimeSubmit);
            // A readback is an explicit consumer, even when the UI also has a viewport.
            editor_allow_skip_main_ = false;
            executeFrame(cmd, world, delta_time, capture_target_->target(), true);
            cmd->end();
            device_->submitAndWait(cmd);
            device_->destroyCommandBuffer(cmd);
            const size_t cpu_drawn = stats_.gaussian.drawn;
            gaussian_gpu_.resolveCapture(stats_.frame_index, stats_.gaussian);
            stats_.triangles += uint32_t(2 * (stats_.gaussian.drawn - cpu_drawn));
            finishFrame();
            if (stats_.gaussian.failed)
            {
                rgba_out.clear();
                width = height = 0;
                return false;
            }

            width = capture_target_->width();
            height = capture_target_->height();
            rgba_out.assign((size_t)width * height * 4, 0);
            RHI::RHICommandBuffer *read_cmd = device_->createCommandBuffer(RHI::CommandBufferUsage::OneTimeSubmit);
            if (!read_cmd) return false;
            bool ok = read_cmd->readImagePixels(capture_target_->color(), 0, 0, rgba_out.data(), (uint32_t)rgba_out.size());
            device_->destroyCommandBuffer(read_cmd);
            if (!ok) GEN_LOG_ERROR("[Render] readback of the capture target failed");
            return ok;
        }

    } // namespace Render
} // namespace Genesis
