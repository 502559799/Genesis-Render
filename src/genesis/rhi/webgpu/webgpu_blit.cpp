/*
 * Genesis Render - WebGPU backend: internal fullscreen-triangle blit and
 * mipmap downsampling.  WebGPU has no vkCmdBlitImage, so these are emulated
 * with a cached WGSL pipeline per target texture format.
 */
#include "rhi/webgpu/webgpu_device.hpp"
#include "rhi/webgpu/webgpu_util.hpp"
#include "foundation_layer/genesis_log.hpp"

namespace Genesis
{
    namespace RHI
    {
        namespace
        {
            const char *kBlitWgsl = R"(
struct VOut {
    @builtin(position) pos: vec4f,
    @location(0) uv: vec2f,
};
@vertex
fn vsMain(@builtin(vertex_index) vi: u32) -> VOut {
    var p = array<vec2f, 3>(vec2f(-3.0, -1.0), vec2f(3.0, -1.0), vec2f(-1.0, 3.0));
    var o: VOut;
    let q = p[vi];
    o.pos = vec4f(q, 0.0, 1.0);
    // NDC y=+1 is the destination top row; texture row 0 (first uploaded
    // byte) is uv.y = 0, so flip Y to preserve orientation.
    o.uv = vec2f((q.x + 1.0) * 0.5, (1.0 - q.y) * 0.5);
    return o;
}
@group(0) @binding(0) var src_tex: texture_2d<f32>;
@group(0) @binding(1) var src_smp: sampler;
@fragment
fn fsMain(i: VOut) -> @location(0) vec4f {
    return textureSample(src_tex, src_smp, i.uv);
}
)";

            bool formatFilterable(WGPUTextureFormat f)
            {
                switch (f)
                {
                case WGPUTextureFormat_R32Float:
                case WGPUTextureFormat_RG32Float:
                case WGPUTextureFormat_RGBA32Float:
                case WGPUTextureFormat_Depth32Float:
                case WGPUTextureFormat_Depth24Plus:
                case WGPUTextureFormat_Depth24PlusStencil8:
                case WGPUTextureFormat_Depth16Unorm:
                    return false;
                default:
                    return true; // 8/16-bit normalized and 16F are filterable
                }
            }

            WGPUTextureView singleLayerMipView(WGPUDevice dev, WGPUTexture tex, WGPUTextureFormat fmt,
                                               uint32_t mip, uint32_t layer)
            {
                WGPUTextureViewDescriptor vd{};
                vd.format = WGPUTextureFormat_Undefined; // inherit texture format
                vd.dimension = WGPUTextureViewDimension_2D;
                vd.baseMipLevel = mip;
                vd.mipLevelCount = 1;
                vd.baseArrayLayer = layer;
                vd.arrayLayerCount = 1;
                vd.aspect = WGPUTextureAspect_All; // blit is color-only
                (void)fmt;
                return wgpuTextureCreateView(tex, &vd);
            }
        } // namespace

        WGPUSampler WebGPUDevice::blitSampler(bool linear)
        {
            WGPUSampler *slot = linear ? &blit_sampler_linear_ : &blit_sampler_nearest_;
            if (*slot) return *slot;
            WGPUSamplerDescriptor sd{};
            sd.addressModeU = sd.addressModeV = sd.addressModeW = WGPUAddressMode_ClampToEdge;
            sd.minFilter = sd.magFilter = linear ? WGPUFilterMode_Linear : WGPUFilterMode_Nearest;
            sd.mipmapFilter = WGPUMipmapFilterMode_Nearest;
            sd.lodMinClamp = 0;
            sd.lodMaxClamp = 16;
            sd.maxAnisotropy = 1;
            *slot = wgpuDeviceCreateSampler(device_, &sd);
            return *slot;
        }

        WGPUBindGroupLayout WebGPUDevice::blitLayout(bool filterable)
        {
            WGPUBindGroupLayout *slot = filterable ? &blit_bgl_filter_ : &blit_bgl_unfilter_;
            WGPUPipelineLayout *pl_slot =
                filterable ? &blit_pipeline_layout_filter_ : &blit_pipeline_layout_unfilter_;
            if (*slot) return *slot;

            WGPUBindGroupLayoutEntry e[2]{};
            e[0].binding = 0;
            e[0].visibility = WGPUShaderStage_Fragment;
            e[0].texture.sampleType =
                filterable ? WGPUTextureSampleType_Float : WGPUTextureSampleType_UnfilterableFloat;
            e[0].texture.viewDimension = WGPUTextureViewDimension_2D;
            e[1].binding = 1;
            e[1].visibility = WGPUShaderStage_Fragment;
            e[1].sampler.type =
                filterable ? WGPUSamplerBindingType_Filtering : WGPUSamplerBindingType_NonFiltering;

            WGPUBindGroupLayoutDescriptor bgld{};
            bgld.entryCount = 2;
            bgld.entries = e;
            *slot = wgpuDeviceCreateBindGroupLayout(device_, &bgld);

            WGPUPipelineLayoutDescriptor pld{};
            pld.bindGroupLayoutCount = 1;
            pld.bindGroupLayouts = slot;
            *pl_slot = wgpuDeviceCreatePipelineLayout(device_, &pld);
            return *slot;
        }

        WGPURenderPipeline WebGPUDevice::blitPipeline(WGPUTextureFormat target_format, bool filterable)
        {
            const uint64_t key = (uint64_t(target_format) << 1) | (filterable ? 1u : 0u);
            auto it = blit_pipelines_.find(key);
            if (it != blit_pipelines_.end()) return it->second;

            WGPUShaderSourceWGSL wgsl{};
            wgsl.chain.sType = WGPUSType_ShaderSourceWGSL;
            wgsl.code = wgStr(kBlitWgsl);
            WGPUShaderModuleDescriptor md{};
            md.nextInChain = reinterpret_cast<WGPUChainedStruct *>(&wgsl);
            WGPUShaderModule mod = wgpuDeviceCreateShaderModule(device_, &md);

            WGPUBindGroupLayout bgl = blitLayout(filterable);
            WGPUPipelineLayout playout =
                filterable ? blit_pipeline_layout_filter_ : blit_pipeline_layout_unfilter_;

            WGPUColorTargetState target{};
            target.format = target_format;
            target.writeMask = WGPUColorWriteMask_All;
            WGPUFragmentState fs{};
            fs.module = mod;
            fs.entryPoint = wgStr("fsMain");
            fs.targetCount = 1;
            fs.targets = &target;

            WGPUVertexState vs{};
            vs.module = mod;
            vs.entryPoint = wgStr("vsMain");

            WGPUPrimitiveState prim{};
            prim.topology = WGPUPrimitiveTopology_TriangleList;
            prim.cullMode = WGPUCullMode_None;
            prim.frontFace = WGPUFrontFace_CCW;

            WGPUMultisampleState ms{};
            ms.count = 1;
            ms.mask = 0xFFFFFFFFu;

            WGPURenderPipelineDescriptor rp{};
            rp.layout = playout;
            rp.vertex = vs;
            rp.fragment = &fs;
            rp.primitive = prim;
            rp.multisample = ms;

            WGPURenderPipeline pipe = wgpuDeviceCreateRenderPipeline(device_, &rp);
            if (mod) wgpuShaderModuleRelease(mod);
            blit_pipelines_[key] = pipe;
            return pipe;
        }

        void WebGPUDevice::destroyBlitCache()
        {
            for (auto &kv : blit_pipelines_)
                if (kv.second) wgpuRenderPipelineRelease(kv.second);
            blit_pipelines_.clear();
            if (blit_pipeline_layout_filter_) wgpuPipelineLayoutRelease(blit_pipeline_layout_filter_);
            if (blit_pipeline_layout_unfilter_) wgpuPipelineLayoutRelease(blit_pipeline_layout_unfilter_);
            if (blit_bgl_filter_) wgpuBindGroupLayoutRelease(blit_bgl_filter_);
            if (blit_bgl_unfilter_) wgpuBindGroupLayoutRelease(blit_bgl_unfilter_);
            if (blit_sampler_linear_) wgpuSamplerRelease(blit_sampler_linear_);
            if (blit_sampler_nearest_) wgpuSamplerRelease(blit_sampler_nearest_);
            blit_pipeline_layout_filter_ = blit_pipeline_layout_unfilter_ = nullptr;
            blit_bgl_filter_ = blit_bgl_unfilter_ = nullptr;
            blit_sampler_linear_ = blit_sampler_nearest_ = nullptr;
        }

        static WGPUBindGroup makeBlitGroup(WGPUDevice dev, WGPUBindGroupLayout bgl, WGPUTextureView src,
                                           WGPUSampler smp)
        {
            WGPUBindGroupEntry be[2]{};
            be[0].binding = 0;
            be[0].textureView = src;
            be[1].binding = 1;
            be[1].sampler = smp;
            WGPUBindGroupDescriptor bgd{};
            bgd.layout = bgl;
            bgd.entryCount = 2;
            bgd.entries = be;
            return wgpuDeviceCreateBindGroup(dev, &bgd);
        }

        void WebGPUDevice::recordGenerateMipmaps(WGPUCommandEncoder encoder, WebGPUTexture *tex)
        {
            if (!encoder || !tex || !tex->texture || tex->mipLevels() <= 1)
            {
                if (tex) tex->setCurrentLayout(TextureLayout::ShaderReadOnlyOptimal);
                return;
            }

            const WGPUTextureFormat fmt = wgTextureFormat(wgResolveDepthFormat(tex->format(), has_d32s8_));
            const bool filterable = formatFilterable(fmt);
            WGPURenderPipeline pipe = blitPipeline(fmt, filterable);
            WGPUSampler smp = blitSampler(filterable);
            WGPUBindGroupLayout bgl = blitLayout(filterable);
            const uint32_t layers = tex->layerCount();

            for (uint32_t layer = 0; layer < layers; ++layer)
            {
                for (uint32_t mip = 1; mip < tex->mipLevels(); ++mip)
                {
                    WGPUTextureView src = singleLayerMipView(device_, tex->texture, fmt, mip - 1, layer);
                    WGPUTextureView dst = singleLayerMipView(device_, tex->texture, fmt, mip, layer);

                    WGPURenderPassColorAttachment ca{};
                    ca.view = dst;
                    ca.depthSlice = WGPU_DEPTH_SLICE_UNDEFINED;
                    ca.loadOp = WGPULoadOp_Clear;
                    ca.storeOp = WGPUStoreOp_Store;
                    ca.clearValue = WGPUColor{0, 0, 0, 1};
                    WGPURenderPassDescriptor rpd{};
                    rpd.colorAttachmentCount = 1;
                    rpd.colorAttachments = &ca;
                    WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(encoder, &rpd);

                    const uint32_t mw = std::max(1u, tex->width() >> mip);
                    const uint32_t mh = std::max(1u, tex->height() >> mip);
                    wgpuRenderPassEncoderSetViewport(pass, 0, 0, (float)mw, (float)mh, 0, 1);
                    wgpuRenderPassEncoderSetScissorRect(pass, 0, 0, mw, mh);
                    wgpuRenderPassEncoderSetPipeline(pass, pipe);
                    WGPUBindGroup bg = makeBlitGroup(device_, bgl, src, smp);
                    wgpuRenderPassEncoderSetBindGroup(pass, 0, bg, 0, nullptr);
                    wgpuRenderPassEncoderDraw(pass, 3, 1, 0, 0);
                    wgpuRenderPassEncoderEnd(pass);

                    wgpuBindGroupRelease(bg);
                    wgpuTextureViewRelease(src);
                    wgpuTextureViewRelease(dst);
                    wgpuRenderPassEncoderRelease(pass);
                }
            }
            tex->setCurrentLayout(TextureLayout::ShaderReadOnlyOptimal);
        }

        void WebGPUDevice::recordBlitImage(WGPUCommandEncoder encoder, WebGPUTexture *src_tex,
                                          uint32_t src_mip, WebGPUTexture *dst_tex, uint32_t dst_mip,
                                          uint32_t src_layer, uint32_t dst_layer, uint32_t layer_count,
                                          bool linear_filter)
        {
            if (!encoder || !src_tex || !dst_tex) return;

            const WGPUTextureFormat fmt =
                wgTextureFormat(wgResolveDepthFormat(dst_tex->format(), has_d32s8_));
            const bool filterable = formatFilterable(fmt);
            WGPURenderPipeline pipe = blitPipeline(fmt, filterable);
            WGPUSampler smp = blitSampler(linear_filter && filterable);
            WGPUBindGroupLayout bgl = blitLayout(filterable);
            const uint32_t count = std::max(1u, layer_count);

            for (uint32_t k = 0; k < count; ++k)
            {
                WGPUTextureView src = singleLayerMipView(device_, src_tex->texture, fmt, src_mip,
                                                         src_layer + k);
                WGPUTextureView dst = singleLayerMipView(device_, dst_tex->texture, fmt, dst_mip,
                                                         dst_layer + k);

                WGPURenderPassColorAttachment ca{};
                ca.view = dst;
                ca.depthSlice = WGPU_DEPTH_SLICE_UNDEFINED;
                ca.loadOp = WGPULoadOp_Clear;
                ca.storeOp = WGPUStoreOp_Store;
                ca.clearValue = WGPUColor{0, 0, 0, 1};
                WGPURenderPassDescriptor rpd{};
                rpd.colorAttachmentCount = 1;
                rpd.colorAttachments = &ca;
                WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(encoder, &rpd);

                const uint32_t dw = std::max(1u, dst_tex->width() >> dst_mip);
                const uint32_t dh = std::max(1u, dst_tex->height() >> dst_mip);
                wgpuRenderPassEncoderSetViewport(pass, 0, 0, (float)dw, (float)dh, 0, 1);
                wgpuRenderPassEncoderSetScissorRect(pass, 0, 0, dw, dh);
                wgpuRenderPassEncoderSetPipeline(pass, pipe);
                WGPUBindGroup bg = makeBlitGroup(device_, bgl, src, smp);
                wgpuRenderPassEncoderSetBindGroup(pass, 0, bg, 0, nullptr);
                wgpuRenderPassEncoderDraw(pass, 3, 1, 0, 0);
                wgpuRenderPassEncoderEnd(pass);

                wgpuBindGroupRelease(bg);
                wgpuTextureViewRelease(src);
                wgpuTextureViewRelease(dst);
                wgpuRenderPassEncoderRelease(pass);
            }
            dst_tex->setCurrentLayout(TextureLayout::ColorAttachmentOptimal);
        }

    } // namespace RHI
} // namespace Genesis
