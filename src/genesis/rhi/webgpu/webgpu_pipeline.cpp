/*
 * Genesis Render - WebGPU backend: layouts, pipelines, render passes,
 * framebuffers, command buffer objects and destruction.
 */
#include "debug/frame_profile.hpp"
#include "rhi/webgpu/webgpu_device.hpp"
#include "rhi/webgpu/webgpu_util.hpp"
#include "foundation_layer/genesis_log.hpp"
#include "renderer/shaders/generated/genesis_shaders_generated.h"

#include <algorithm>
#include <cstring>
#include <string>

namespace Genesis
{
    namespace RHI
    {
        namespace
        {
            struct PopCtx
            {
                bool done = false;
                WGPUErrorType type = WGPUErrorType_NoError;
                std::string message;
            };
            static void onPop(WGPUPopErrorScopeStatus, WGPUErrorType t, WGPUStringView m, void *u1, void *)
            {
                PopCtx *c = static_cast<PopCtx *>(u1);
                c->done = true;
                c->type = t;
                if (m.data && m.length)
                    c->message.assign(m.data, m.length == SIZE_MAX ? strlen(m.data) : m.length);
            }
            static bool check(WGPUDevice d, WGPUInstance i, const char *what)
            {
                PopCtx ctx;
                WGPUPopErrorScopeCallbackInfo ci{};
                ci.mode = GS_WGPU_CALLBACK_MODE;
                ci.callback = onPop;
                ci.userdata1 = &ctx;
                wgpuDevicePopErrorScope(d, ci);
                wgPumpUntil(i, [&] { return ctx.done; });
                if (ctx.type != WGPUErrorType_NoError)
                {
                    GEN_LOG_ERROR("[WebGPU] %s: %s", what, ctx.message.c_str());
                    return false;
                }
                return true;
            }

            static uint64_t passHash(const RenderPassDesc &d)
            {
                uint64_t h = 1469598103934665603ull;
                auto mix = [&](uint64_t v) { h ^= v; h *= 1099511628211ull; };
                mix(d.attachment_count);
                for (uint32_t i = 0; i < d.attachment_count; ++i)
                {
                    const AttachmentDesc &a = d.attachments[i];
                    mix((uint64_t)a.format);
                    mix((uint64_t)a.load_op);
                    mix((uint64_t)a.store_op);
                    mix((uint64_t)a.stencil_load_op);
                    mix((uint64_t)a.stencil_store_op);
                    mix(a.is_depth_stencil ? 1u : 0u);
                }
                return h;
            }

            template <class C, class T>
            bool eraseItem(C &c, T *p)
            {
                auto it = std::find(c.begin(), c.end(), p);
                if (it == c.end()) return false;
                c.erase(it);
                return true;
            }
        } // namespace

        //==================================================================
        // Resource layout
        //==================================================================
        RHIResourceLayout *WebGPUDevice::createResourceLayout(const ResourceLayoutDesc &desc)
        {
            WebGPUResourceLayout *l = new WebGPUResourceLayout();
            l->desc_ = desc;
            layouts_.push_back(l);
            return l;
        }

        //==================================================================
        // Pipeline
        //==================================================================
        RHIPipeline *WebGPUDevice::createPipeline(const PipelineDesc &desc)
        {
            GS_PROFILE_SCOPE(Pipeline);
            const bool compute = desc.is_compute;

            // ---- Resolve all shader stages + reflection ------------------
            struct StageMod
            {
                WGPUShaderModule module = nullptr;
                ShaderStageFlagBits stage = ShaderStageFlagBits::Vertex;
                std::vector<uint32_t> words;
            };
            std::vector<StageMod> modules;
            std::unordered_map<uint64_t, WebGpuImageBindingInfo> refl;

            for (const ShaderStageDesc &sd : desc.shaders)
            {
                StageMod sm;
                sm.stage = sd.stage;
                std::vector<WebGpuImageBindingInfo> imgs;
                // SPIR-V reflection (texture dimensions / scalar kinds) is useful
                // on every vendor; on WGSL-only bakes its absence is non-fatal.
                const bool have_spirv = resolveSpirv(sd, sm.words, imgs);
                if (have_spirv)
                    for (const auto &img : imgs)
                        refl[(uint64_t(img.set) << 32) | uint64_t(img.binding)] = img;

                if (gsWgpuHasNativeSpirv())
                {
                    if (!have_spirv)
                    {
                        GEN_LOG_ERROR("[WebGPU] no SPIR-V binary for shader '%s'", sd.name.c_str());
                        for (auto &m : modules)
                            if (m.module) wgpuShaderModuleRelease(m.module);
                        return nullptr;
                    }
                    sm.module = createSpirvModule(sm.words);
                }
                else
                {
                    // Dawn / Emscripten: use the baked WGSL source (renderer already
                    // tags it WgslSource, but fall back to the registry by name).
                    const char *wgsl_code = nullptr;
                    size_t wgsl_len = 0;
                    if (sd.code_type == ShaderCodeType::WgslSource && sd.code && sd.code_size > 0)
                    {
                        wgsl_code = static_cast<const char *>(sd.code);
                        wgsl_len = sd.code_size;
                    }
                    else if (const Shaders::ShaderBinary *bin = Shaders::findShader(sd.name.c_str()))
                    {
                        wgsl_code = bin->wgsl;
                        wgsl_len = bin->wgsl_size;
                    }
                    if (wgsl_code && wgsl_len > 0)
                    {
                        const std::string wgsl_text(wgsl_code, wgsl_len);
                        ingestWgslReflection(parseWgslBindings(wgsl_text));
                        sm.module = createWgslModule(wgsl_code, wgsl_len);
                    }
                    else
                    {
                        GEN_LOG_ERROR("[WebGPU] no WGSL binary for shader '%s' (rebuild shaders with naga)",
                                      sd.name.c_str());
                    }
                }

                if (!sm.module)
                {
                    GEN_LOG_ERROR("[WebGPU] shader module creation failed for '%s'", sd.name.c_str());
                    for (auto &m : modules)
                        if (m.module) wgpuShaderModuleRelease(m.module);
                    return nullptr;
                }
                modules.push_back(std::move(sm));
            }

            // ---- Bind group layouts + pipeline layout --------------------
            const ResourceLayoutDesc &rl = desc.resource_layout;
            uint32_t max_set = 0;
            bool any_binding = false;
            for (const auto &b : rl.bindings)
            {
                any_binding = true;
                max_set = std::max(max_set, b.set);
            }
            const uint32_t group_count = any_binding ? max_set + 1 : 0;

            std::vector<WGPUBindGroupLayout> group_layouts(group_count, nullptr);
            for (uint32_t g = 0; g < group_count; ++g)
            {
                std::vector<WgBglEntry> entries = pipelineBglEntries(rl, g, refl);
                group_layouts[g] = internBindGroupLayout(entries);
            }

            // Portable push-constant fallback: reserve group 3 / binding 0 as a
            // dynamic uniform buffer (WGSL dialect emitted GS_PUSH there).
            const bool need_push_ubo = pushUboFallback() && rl.push_constant_size > 0;
            if (need_push_ubo)
            {
                constexpr uint32_t kPushGroup = 3;
                if (group_count > kPushGroup)
                {
                    GEN_LOG_ERROR("[WebGPU] resource layout uses group %u which collides with the "
                                  "reserved push-constant group 3",
                                  group_count - 1);
                }
                while (group_layouts.size() <= kPushGroup)
                    group_layouts.push_back(nullptr);
                // Fill any sparse gap with a valid empty BGL (more portable than
                // null pipeline-layout entries).
                WGPUBindGroupLayout empty_bgl = internBindGroupLayout({});
                for (uint32_t g = group_count; g < kPushGroup; ++g)
                    if (!group_layouts[g]) group_layouts[g] = empty_bgl;
                group_layouts[kPushGroup] = pushUboLayout();
            }

            WGPUPipelineLayoutDescriptor pld{};
            pld.bindGroupLayoutCount = group_layouts.size();
            pld.bindGroupLayouts = group_layouts.empty() ? nullptr : group_layouts.data();
            const uint32_t immediate_size =
                (has_immediates_ && rl.push_constant_size > 0) ? rl.push_constant_size : 0;
#if GS_WGPU_NATIVE
            // wgpu-native extension field (absent from stock Dawn webgpu.h).
            pld.immediateSize = immediate_size;
#endif
            WGPUPipelineLayout playout = wgpuDeviceCreatePipelineLayout(device_, &pld);

            WebGPUPipeline *p = new WebGPUPipeline();
            p->desc_ = desc;
            p->compute_ = compute;
            p->immediate_size_ = immediate_size;
            p->uses_push_ubo_ = need_push_ubo;
            p->push_ubo_size_ = rl.push_constant_size;
            p->pipeline_layout = playout;

            auto findModule = [&](ShaderStageFlagBits bit) -> WGPUShaderModule {
                for (const auto &m : modules)
                    if (uint32_t(m.stage) & uint32_t(bit)) return m.module;
                // Geometry stage folded into vertex.
                if (bit == ShaderStageFlagBits::Vertex)
                    for (const auto &m : modules)
                        if (uint32_t(m.stage) & (uint32_t)ShaderStageFlagBits::Geometry) return m.module;
                return nullptr;
            };

            wgpuDevicePushErrorScope(device_, WGPUErrorFilter_Validation);

            if (compute)
            {
                WGPUShaderModule cm = findModule(ShaderStageFlagBits::Compute);
                WGPUComputePipelineDescriptor cp{};
                cp.layout = playout;
                cp.compute.module = cm;
                cp.compute.entryPoint = wgStr("main");
                p->compute_pipeline = wgpuDeviceCreateComputePipeline(device_, &cp);
                if (!check(device_, instance_, "compute pipeline"))
                {
                    if (p->compute_pipeline) wgpuComputePipelineRelease(p->compute_pipeline);
                    p->compute_pipeline = nullptr;
                }
            }
            else
            {
                WGPUShaderModule vm = findModule(ShaderStageFlagBits::Vertex);
                WGPUShaderModule fm = findModule(ShaderStageFlagBits::Fragment);

                // Vertex attributes -----------------------------------------
                std::vector<WGPUVertexAttribute> attrs;
                const VertexLayout &vl = desc.vertex_layout;
                for (const auto &a : vl.attributes)
                {
                    WGPUVertexAttribute wa{};
                    wa.format = wgVertexFormat(a.format);
                    wa.offset = a.offset;
                    wa.shaderLocation = a.location;
                    attrs.push_back(wa);
                }
                WGPUVertexBufferLayout vbl{};
                vbl.arrayStride = vl.stride;
                vbl.stepMode = vl.per_instance ? WGPUVertexStepMode_Instance : WGPUVertexStepMode_Vertex;
                vbl.attributeCount = attrs.size();
                vbl.attributes = attrs.data();

                WGPUVertexState vs{};
                vs.module = vm;
                vs.entryPoint = wgStr("main");
                vs.bufferCount = vl.valid() ? 1u : 0u;
                vs.buffers = vl.valid() ? &vbl : nullptr;

                // Primitive / raster ----------------------------------------
                WGPUPrimitiveState prim{};
                prim.topology = wgTopology(desc.topology);
                prim.frontFace = wgFrontFace(desc.rasterizer.front_face);
                prim.cullMode = wgCullMode(desc.rasterizer.cull_mode);
#if GS_WGPU_NATIVE
                WGPUPrimitiveStateExtras poly_extras{};
                if (desc.rasterizer.polygon_mode == PolygonMode::Line && has_line_mode_)
                {
                    poly_extras.chain.sType = (WGPUSType)0x0003000A; // WGPUSType_PrimitiveStateExtras
                    poly_extras.polygonMode = WGPUPolygonMode_Line;
                    prim.nextInChain = reinterpret_cast<WGPUChainedStruct *>(&poly_extras);
                }
#else
                // Core WebGPU has no polygon-mode line rasterization.  Line-list
                // topology still draws lines; the "wireframe triangles" mode
                // degrades to filled triangles with a single warning.
                if (desc.rasterizer.polygon_mode == PolygonMode::Line)
                {
                    static bool s_warned_line_mode = false;
                    if (!s_warned_line_mode)
                    {
                        GEN_LOG_WARN("[WebGPU] polygon-mode line wireframe unsupported on this "
                                     "implementation; falling back to fill (line topology unaffected)");
                        s_warned_line_mode = true;
                    }
                }
#endif

                WGPUMultisampleState ms{};
                ms.count = 1;
                ms.mask = 0xFFFFFFFFu;

                // Color targets + blend --------------------------------------
                WGPUColorTargetState targets[8]{};
                WGPUBlendState blends[8]{};
                uint32_t target_count = 0;
                for (uint32_t i = 0; i < desc.color_format_count && i < 8; ++i)
                {
                    PixelFormat pf = desc.color_formats[i];
                    if (pf == PixelFormat::Undefined) continue;
                    WGPUColorTargetState &ct = targets[target_count];
                    ct.format = wgTextureFormat(pf);
                    ct.writeMask = WGPUColorWriteMask_All;
                    const BlendAttachmentState &src =
                        desc.blend.attachments[std::min(i, desc.blend.attachment_count ? desc.blend.attachment_count - 1 : 0)];
                    if (src.blend_enable)
                    {
                        WGPUBlendState &bs = blends[target_count];
                        bs.color.srcFactor = wgBlendFactor(src.src_color);
                        bs.color.dstFactor = wgBlendFactor(src.dst_color);
                        bs.color.operation = wgBlendOp(src.color_op);
                        bs.alpha.srcFactor = wgBlendFactor(src.src_alpha);
                        bs.alpha.dstFactor = wgBlendFactor(src.dst_alpha);
                        bs.alpha.operation = wgBlendOp(src.alpha_op);
                        ct.blend = &bs;
                    }
                    ++target_count;
                }

                WGPUFragmentState fs{};
                fs.module = fm;
                fs.entryPoint = wgStr("main");
                fs.targetCount = target_count;
                fs.targets = targets;

                // Depth/stencil ----------------------------------------------
                WGPUDepthStencilState ds{};
                bool has_depth = desc.depth_format != PixelFormat::Undefined;
                if (has_depth)
                {
                    PixelFormat df = wgResolveDepthFormat(desc.depth_format, has_d32s8_);
                    ds.format = wgTextureFormat(df);
                    const bool test = desc.depth_stencil.depth_test;
                    const bool write = test && desc.depth_stencil.depth_write;
                    ds.depthWriteEnabled = write ? WGPUOptionalBool_True : WGPUOptionalBool_False;
                    ds.depthCompare = test ? wgCompare(desc.depth_stencil.depth_compare) : WGPUCompareFunction_Always;
                    WGPUStencilFaceState face{};
                    face.compare = desc.depth_stencil.stencil_test
                                       ? wgCompare(desc.depth_stencil.stencil_compare)
                                       : WGPUCompareFunction_Always;
                    face.failOp = WGPUStencilOperation_Keep;
                    face.depthFailOp = WGPUStencilOperation_Keep;
                    face.passOp = WGPUStencilOperation_Keep;
                    ds.stencilFront = face;
                    ds.stencilBack = face;
                    ds.stencilReadMask = desc.depth_stencil.stencil_read_mask;
                    ds.stencilWriteMask = desc.depth_stencil.stencil_test
                                              ? desc.depth_stencil.stencil_write_mask
                                              : 0u;
                }

                WGPURenderPipelineDescriptor rp{};
                rp.layout = playout;
                rp.vertex = vs;
                rp.primitive = prim;
                rp.multisample = ms;
                rp.fragment = fm ? &fs : nullptr;
                if (has_depth) rp.depthStencil = &ds;

                p->render_pipeline = wgpuDeviceCreateRenderPipeline(device_, &rp);
                if (!check(device_, instance_, "render pipeline"))
                {
                    if (p->render_pipeline) wgpuRenderPipelineRelease(p->render_pipeline);
                    p->render_pipeline = nullptr;
                }
            }

            for (auto &m : modules)
                if (m.module) wgpuShaderModuleRelease(m.module);

            const bool ok = compute ? (p->compute_pipeline != nullptr) : (p->render_pipeline != nullptr);
            if (!ok)
            {
                if (playout) wgpuPipelineLayoutRelease(playout);
                delete p;
                return nullptr;
            }
            pipelines_.push_back(p);
            return p;
        }

        //==================================================================
        // Render pass / framebuffer
        //==================================================================
        RHIRenderPass *WebGPUDevice::createRenderPass(const RenderPassDesc &desc)
        {
            uint64_t h = passHash(desc);
            auto it = render_passes_.find(h);
            if (it != render_passes_.end()) return it->second;
            WebGPURenderPass *rp = new WebGPURenderPass();
            rp->desc_ = desc;
            render_passes_[h] = rp;
            return rp;
        }

        RHIFramebuffer *WebGPUDevice::createFramebuffer(const FramebufferDesc &desc)
        {
            WebGPUFramebuffer *fb = new WebGPUFramebuffer();
            fb->w = std::max(1u, desc.width);
            fb->h = std::max(1u, desc.height);
            fb->fb_name = desc.name;
            fb->pass_desc_ = desc.render_pass;
            // Some call sites (IBL bake) start a pass via fb->renderPass().
            if (desc.render_pass.attachment_count > 0)
                fb->pass_obj = static_cast<WebGPURenderPass *>(createRenderPass(desc.render_pass));

            for (const auto &a : desc.attachments)
            {
                WebGPUTexture *tex = static_cast<WebGPUTexture *>(a.texture);
                if (!tex || !tex->texture)
                {
                    fb->views.push_back(nullptr);
                    fb->textures.push_back(nullptr);
                    continue;
                }
                WGPUTextureViewDescriptor vd{};
                vd.dimension = WGPUTextureViewDimension_2D;
                vd.baseMipLevel = a.mip_level;
                vd.mipLevelCount = 1;
                vd.baseArrayLayer = a.array_layer;
                vd.arrayLayerCount = 1;
                vd.aspect = WGPUTextureAspect_All; // color and depth-stencil attachments
                WGPUTextureView view = wgpuTextureCreateView(tex->texture, &vd);
                fb->views.push_back(view);
                fb->textures.push_back(tex);
            }
            framebuffers_.push_back(fb);
            return fb;
        }

        RHICommandBuffer *WebGPUDevice::createCommandBuffer(CommandBufferUsage usage)
        {
            WebGPUCommandBuffer *cb = new WebGPUCommandBuffer();
            cb->device = this;
            cb->usage_ = usage;
            command_buffers_.push_back(cb);
            return cb;
        }

        //==================================================================
        // Default resources for unwritten descriptor bindings
        //==================================================================
        void WebGPUDevice::createDefaults()
        {
            WGPUSamplerDescriptor sd{};
            sd.addressModeU = sd.addressModeV = sd.addressModeW = WGPUAddressMode_ClampToEdge;
            sd.minFilter = sd.magFilter = WGPUFilterMode_Linear;
            sd.mipmapFilter = WGPUMipmapFilterMode_Linear;
            sd.lodMinClamp = 0;
            sd.lodMaxClamp = 16;
            sd.maxAnisotropy = 1;
            default_sampler_ = wgpuDeviceCreateSampler(device_, &sd);

            auto makeTex = [&](WGPUTextureViewDimension dim, uint32_t layers, const char *label) {
                (void)label;
                WGPUTextureDescriptor td{};
                td.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
                td.dimension = WGPUTextureDimension_2D;
                td.size = WGPUExtent3D{1, 1, layers};
                td.format = WGPUTextureFormat_RGBA8Unorm;
                td.mipLevelCount = 1;
                td.sampleCount = 1;
                WGPUTexture t = wgpuDeviceCreateTexture(device_, &td);
                WGPUTextureViewDescriptor vd{};
                vd.format = WGPUTextureFormat_RGBA8Unorm;
                vd.dimension = dim;
                vd.baseMipLevel = 0;
                vd.mipLevelCount = 1;
                vd.baseArrayLayer = 0;
                vd.arrayLayerCount = layers;
                WGPUTextureView v = wgpuTextureCreateView(t, &vd);
                uint8_t white[4] = {255, 255, 255, 255};
                std::vector<uint8_t> padded(size_t(256) * layers, 0);
                for (uint32_t l = 0; l < layers; ++l)
                    memcpy(padded.data() + size_t(l) * 256, white, 4);
                WGPUTexelCopyTextureInfo dest{};
                dest.texture = t;
                dest.aspect = WGPUTextureAspect_All;
                WGPUTexelCopyBufferLayout lay{};
                lay.bytesPerRow = 256;
                lay.rowsPerImage = 1;
                WGPUExtent3D ext{1, 1, layers};
                wgpuQueueWriteTexture(queue_, &dest, padded.data(), padded.size(), &lay, &ext);
                return std::pair<WGPUTexture, WGPUTextureView>{t, v};
            };
            auto t2d = makeTex(WGPUTextureViewDimension_2D, 1, "def2d");
            default_tex_2d_ = t2d.first;
            default_view_2d_ = t2d.second;
            auto tcube = makeTex(WGPUTextureViewDimension_Cube, 6, "defcube");
            default_tex_cube_ = tcube.first;
            default_view_cube_ = tcube.second;

            WGPUBufferDescriptor bd{};
            bd.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst;
            bd.size = 256;
            default_ubo_ = wgpuDeviceCreateBuffer(device_, &bd);
            bd.usage = WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst;
            default_ssbo_ = wgpuDeviceCreateBuffer(device_, &bd);
            uint8_t zeros[256]{};
            wgpuQueueWriteBuffer(queue_, default_ubo_, 0, zeros, sizeof(zeros));
            wgpuQueueWriteBuffer(queue_, default_ssbo_, 0, zeros, sizeof(zeros));
        }

        //==================================================================
        // Destruction
        //==================================================================
        void WebGPUDevice::destroyBuffer(RHIBuffer *p)
        {
            WebGPUBuffer *b = static_cast<WebGPUBuffer *>(p);
            if (!b || !eraseItem(buffers_, b)) return;
            if (b->map_staging)
            {
                wgpuBufferUnmap(b->map_staging);
                wgpuBufferRelease(b->map_staging);
            }
            if (b->buffer) wgpuBufferRelease(b->buffer);
            delete b;
        }
        void WebGPUDevice::destroyTexture(RHITexture *p)
        {
            WebGPUTexture *t = static_cast<WebGPUTexture *>(p);
            if (!t || !eraseItem(textures_, t)) return;
            if (t->default_view) wgpuTextureViewRelease(t->default_view);
            if (t->texture) wgpuTextureRelease(t->texture);
            delete t;
        }
        void WebGPUDevice::destroySampler(RHISampler *p)
        {
            WebGPUSampler *s = static_cast<WebGPUSampler *>(p);
            if (!s || !eraseItem(samplers_, s)) return;
            if (s->sampler) wgpuSamplerRelease(s->sampler);
            delete s;
        }
        void WebGPUDevice::destroyShader(RHIShader *p)
        {
            WebGPUShader *s = static_cast<WebGPUShader *>(p);
            if (!s || !eraseItem(shaders_, s)) return;
            if (s->module) wgpuShaderModuleRelease(s->module);
            delete s;
        }
        void WebGPUDevice::destroyResourceLayout(RHIResourceLayout *p)
        {
            WebGPUResourceLayout *l = static_cast<WebGPUResourceLayout *>(p);
            if (!l || !eraseItem(layouts_, l)) return;
            delete l;
        }
        void WebGPUDevice::destroyPipeline(RHIPipeline *p)
        {
            WebGPUPipeline *pl = static_cast<WebGPUPipeline *>(p);
            if (!pl || !eraseItem(pipelines_, pl)) return;
            if (pl->render_pipeline) wgpuRenderPipelineRelease(pl->render_pipeline);
            if (pl->compute_pipeline) wgpuComputePipelineRelease(pl->compute_pipeline);
            if (pl->pipeline_layout) wgpuPipelineLayoutRelease(pl->pipeline_layout);
            delete pl;
        }
        void WebGPUDevice::destroyRenderPass(RHIRenderPass *p)
        {
            WebGPURenderPass *rp = static_cast<WebGPURenderPass *>(p);
            if (!rp) return;
            for (auto it = render_passes_.begin(); it != render_passes_.end(); ++it)
                if (it->second == rp) { render_passes_.erase(it); break; }
            delete rp;
        }
        void WebGPUDevice::destroyFramebuffer(RHIFramebuffer *p)
        {
            WebGPUFramebuffer *f = static_cast<WebGPUFramebuffer *>(p);
            if (!f || !eraseItem(framebuffers_, f)) return;
            for (WGPUTextureView v : f->views)
                if (v) wgpuTextureViewRelease(v);
            delete f;
        }
        void WebGPUDevice::destroyDescriptorSet(RHIDescriptorSet *p)
        {
            WebGPUDescriptorSet *s = static_cast<WebGPUDescriptorSet *>(p);
            if (!s || !eraseItem(descriptor_sets_, s)) return;
            delete s; // destructor releases bind group + sampled views
        }
        void WebGPUDevice::destroyCommandBuffer(RHICommandBuffer *p)
        {
            WebGPUCommandBuffer *c = static_cast<WebGPUCommandBuffer *>(p);
            if (!c || !eraseItem(command_buffers_, c)) return;
            if (frame_command_buffer_ == c) frame_command_buffer_ = nullptr;
            delete c;
        }

    } // namespace RHI
} // namespace Genesis
