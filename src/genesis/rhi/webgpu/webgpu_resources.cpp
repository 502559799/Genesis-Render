/*
 * Genesis Render - WebGPU backend: resource creation, pipelines, descriptor
 * sets, buffer/texture uploads and CPU mapping.
 */
#include "debug/frame_profile.hpp"
#include "rhi/webgpu/webgpu_device.hpp"
#include "rhi/webgpu/webgpu_util.hpp"
#include "foundation_layer/genesis_log.hpp"
#include "renderer/shaders/generated/genesis_shaders_generated.h"

#include <algorithm>
#include <cstring>
#include <unordered_set>

namespace Genesis
{
    namespace RHI
    {
        namespace
        {
            uint64_t bindingKey(uint32_t set, uint32_t binding)
            {
                return (uint64_t(set) << 32) | uint64_t(binding);
            }

            // ---- Validation error scope helper ----------------------------
            struct PopCtx
            {
                bool done = false;
                WGPUErrorType type = WGPUErrorType_NoError;
                std::string message;
            };
            static void onPopError(WGPUPopErrorScopeStatus, WGPUErrorType type, WGPUStringView msg, void *u1, void *)
            {
                PopCtx *c = static_cast<PopCtx *>(u1);
                c->done = true;
                c->type = type;
                if (msg.data && msg.length)
                    c->message.assign(msg.data, msg.length == SIZE_MAX ? strlen(msg.data) : msg.length);
            }

            static bool checkErrorScope(WGPUDevice dev, WGPUInstance inst, const char *what)
            {
                PopCtx ctx;
                WGPUPopErrorScopeCallbackInfo ci{};
                ci.mode = GS_WGPU_CALLBACK_MODE;
                ci.callback = onPopError;
                ci.userdata1 = &ctx;
                wgpuDevicePopErrorScope(dev, ci);
                wgPumpUntil(inst, [&] { return ctx.done; });
                if (ctx.type != WGPUErrorType_NoError && !ctx.message.empty())
                {
                    GEN_LOG_ERROR("[WebGPU] %s failed:\n%s", what, ctx.message.c_str());
                    return false;
                }
                return true;
            }

            static uint64_t hashPass(const RenderPassDesc &d)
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

            static uint64_t alignUp64(uint64_t v, uint64_t a) { return a ? (v + a - 1) & ~(a - 1) : v; }
        } // namespace

        //==================================================================
        // WgBglEntry
        //==================================================================
        std::string WgBglEntry::key() const
        {
            char buf[160];
            snprintf(buf, sizeof(buf),
                     "b%u|v%llu|bt%d|dyn%d|st%d|dim%d|ms%d|sm%d|sf%d|sa%d;",
                     binding, (unsigned long long)visibility, (int)buffer_type, (int)has_dynamic_offset,
                     (int)sample_type, (int)view_dimension, (int)multisampled, (int)sampler_type,
                     (int)storage_format, (int)storage_access);
            return buf;
        }

        const ResourceBinding *WebGPUResourceLayout::findBinding(uint32_t set, uint32_t binding) const
        {
            for (const auto &b : desc_.bindings)
                if (b.set == set && b.binding == binding) return &b;
            return nullptr;
        }

        //==================================================================
        // Texture kind semantic registry
        //==================================================================
        static std::string namedTexKey(const std::string &name, uint32_t set, uint32_t binding)
        {
            return name + "#" + std::to_string(set) + "#" + std::to_string(binding);
        }

        void WebGPUDevice::rememberTexKind(const std::string &name, uint32_t set, uint32_t binding,
                                           const TexKind &k)
        {
            if (!k.known) return;
            tex_kind_named_[namedTexKey(name, set, binding)] = k;
            const uint64_t gk = bindingKey(set, binding);
            auto it = tex_kind_global_.find(gk);
            if (it == tex_kind_global_.end())
            {
                tex_kind_global_[gk] = k;
            }
            else if (!tex_kind_ambiguous_.count(gk))
            {
                if (it->second.dim != k.dim || it->second.sample != k.sample)
                    tex_kind_ambiguous_.insert(gk);
            }
        }

        WebGPUDevice::TexKind WebGPUDevice::resolveTexKind(const std::string &name, uint32_t set,
                                                           uint32_t binding) const
        {
            TexKind out; // unknown default (2D/Float)
            auto nit = tex_kind_named_.find(namedTexKey(name, set, binding));
            if (nit != tex_kind_named_.end()) return nit->second;
            const uint64_t gk = bindingKey(set, binding);
            if (!tex_kind_ambiguous_.count(gk))
            {
                auto git = tex_kind_global_.find(gk);
                if (git != tex_kind_global_.end()) return git->second;
            }
            return out;
        }

        //==================================================================
        // Bind group layout interning
        //==================================================================
        WGPUBindGroupLayout WebGPUDevice::internBindGroupLayout(const std::vector<WgBglEntry> &entries_in)
        {
            std::vector<WgBglEntry> entries = entries_in;
            std::sort(entries.begin(), entries.end(), [](const WgBglEntry &a, const WgBglEntry &b) {
                return a.binding < b.binding;
            });
            std::string key;
            for (const auto &e : entries) key += e.key();
            auto it = bgl_cache_.find(key);
            if (it != bgl_cache_.end()) return it->second;

            std::vector<WGPUBindGroupLayoutEntry> native(entries.size());
            for (size_t i = 0; i < entries.size(); ++i)
            {
                const WgBglEntry &e = entries[i];
                WGPUBindGroupLayoutEntry &n = native[i];
                memset(&n, 0, sizeof(n));
                n.binding = e.binding;
                n.visibility = e.visibility;
                if (e.buffer_type != WGPUBufferBindingType_BindingNotUsed)
                {
                    n.buffer.type = e.buffer_type;
                    n.buffer.hasDynamicOffset = e.has_dynamic_offset ? WGPU_TRUE : WGPU_FALSE;
                    n.buffer.minBindingSize = 0;
                }
                if (e.sample_type != WGPUTextureSampleType_BindingNotUsed)
                {
                    n.texture.sampleType = e.sample_type;
                    n.texture.viewDimension = e.view_dimension;
                    n.texture.multisampled = e.multisampled ? WGPU_TRUE : WGPU_FALSE;
                }
                if (e.sampler_type != WGPUSamplerBindingType_BindingNotUsed)
                    n.sampler.type = e.sampler_type;
                if (e.storage_access != WGPUStorageTextureAccess_BindingNotUsed)
                {
                    n.storageTexture.access = e.storage_access;
                    n.storageTexture.format = e.storage_format;
                    n.storageTexture.viewDimension = e.view_dimension;
                }
            }
            WGPUBindGroupLayoutDescriptor d{};
            d.entryCount = native.size();
            d.entries = native.data();
            WGPUBindGroupLayout handle = wgpuDeviceCreateBindGroupLayout(device_, &d);
            if (!handle) GEN_LOG_ERROR("[WebGPU] createBindGroupLayout failed for %s", key.c_str());
            bgl_cache_.emplace(key, handle);
            return handle;
        }

        // Shared rule: texture dimension/sample kind from SPIR-V reflection.
        static void texKindFromReflection(const WebGpuImageBindingInfo *img, WGPUTextureViewDimension &dim,
                                          WGPUTextureSampleType &sample, WGPUSamplerBindingType &sampler,
                                          bool &multisampled)
        {
            dim = WGPUTextureViewDimension_2D;
            sample = WGPUTextureSampleType_Float;
            sampler = WGPUSamplerBindingType_Filtering;
            multisampled = false;
            if (!img) return;
            multisampled = img->multisampled;
            switch (img->dim)
            {
            case 2: dim = WGPUTextureViewDimension_3D; break;
            case 3:
                dim = img->arrayed ? WGPUTextureViewDimension_CubeArray : WGPUTextureViewDimension_Cube;
                break;
            case 1:
            default:
                dim = img->arrayed ? WGPUTextureViewDimension_2DArray : WGPUTextureViewDimension_2D;
                break;
            }
            if (img->depth == 1)
            {
                sample = WGPUTextureSampleType_Depth;
                sampler = WGPUSamplerBindingType_Comparison;
            }
            else if (img->scalar_kind == 2)
            {
                sample = WGPUTextureSampleType_Uint;
                sampler = WGPUSamplerBindingType_NonFiltering;
            }
            else if (img->scalar_kind == 1)
            {
                sample = WGPUTextureSampleType_Sint;
                sampler = WGPUSamplerBindingType_NonFiltering;
            }
        }

        static void texKindFromObject(WebGPUTexture *tex, WebGPUSampler *smp,
                                      WGPUTextureViewDimension &dim, WGPUTextureSampleType &sample,
                                      WGPUSamplerBindingType &sampler_type)
        {
            dim = WGPUTextureViewDimension_2D;
            sample = WGPUTextureSampleType_Float;
            sampler_type = WGPUSamplerBindingType_Filtering;
            if (smp && smp->desc_.compare_enable)
                sampler_type = WGPUSamplerBindingType_Comparison;

            if (tex)
            {
                const TextureDesc &td = tex->desc_;
                if (td.type == TextureType::TexCube)
                    dim = td.array_layers > 1 ? WGPUTextureViewDimension_CubeArray : WGPUTextureViewDimension_Cube;
                else if (td.type == TextureType::Tex3D)
                    dim = WGPUTextureViewDimension_3D;
                else if (td.array_layers > 1)
                    dim = WGPUTextureViewDimension_2DArray;

                if (pixelFormatIsDepth(td.format))
                {
                    if (smp && smp->desc_.compare_enable)
                    {
                        sample = WGPUTextureSampleType_Depth;
                        sampler_type = WGPUSamplerBindingType_Comparison;
                    }
                    else
                    {
                        // Engine samples depth maps with ordinary sampler2D
                        // (non-shadow); SPIR-V then declares a non-depth image.
                        sample = WGPUTextureSampleType_Float;
                    }
                }
                else
                {
                    switch (td.format)
                    {
                    case PixelFormat::R32_UINT:
                    case PixelFormat::RGBA32_UINT: sample = WGPUTextureSampleType_Uint; break;
                    default: break;
                    }
                }
            }
            if (sample == WGPUTextureSampleType_Uint || sample == WGPUTextureSampleType_Sint)
                sampler_type = WGPUSamplerBindingType_NonFiltering;
        }

        static WGPUBufferBindingType bufferTypeFor(const ResourceBinding &b, bool &dynamic)
        {
            dynamic = false;
            const bool read_only_storage =
                b.read_only ||
                ((b.stages & (uint32_t)ShaderStageFlagBits::Vertex) != 0 &&
                 (b.stages & (uint32_t)ShaderStageFlagBits::Compute) == 0);
            switch (b.type)
            {
            case ResourceType::UniformBufferDynamic:
                dynamic = true;
                return WGPUBufferBindingType_Uniform;
            case ResourceType::UniformBuffer:
                return WGPUBufferBindingType_Uniform;
            case ResourceType::StorageBufferDynamic:
                dynamic = true;
                return read_only_storage ? WGPUBufferBindingType_ReadOnlyStorage : WGPUBufferBindingType_Storage;
            case ResourceType::StorageBuffer:
                return read_only_storage ? WGPUBufferBindingType_ReadOnlyStorage : WGPUBufferBindingType_Storage;
            default:
                return WGPUBufferBindingType_Uniform;
            }
        }

        std::vector<WgBglEntry> WebGPUDevice::pipelineBglEntries(
            const ResourceLayoutDesc &layout, uint32_t group,
            const std::unordered_map<uint64_t, WebGpuImageBindingInfo> &refl)
        {
            std::vector<const ResourceBinding *> bs;
            for (const auto &b : layout.bindings)
                if (b.set == group) bs.push_back(&b);
            std::sort(bs.begin(), bs.end(), [](const ResourceBinding *a, const ResourceBinding *b) {
                return a->binding < b->binding;
            });

            std::vector<WgBglEntry> out;
            for (const ResourceBinding *pb : bs)
            {
                const ResourceBinding &b = *pb;
                WGPUShaderStage vis = wgStageFlags(b.stages);
                bool dynamic = false;
                WGPUBufferBindingType bt = bufferTypeFor(b, dynamic);

                if (resourceTypeIsBuffer(b.type))
                {
                    WgBglEntry e;
                    e.binding = b.binding;
                    e.visibility = vis;
                    e.buffer_type = bt;
                    e.has_dynamic_offset = dynamic;
                    out.push_back(e);
                }
                else if (b.type == ResourceType::CombinedImageSampler)
                {
                    const WebGpuImageBindingInfo *img = nullptr;
                    auto it = refl.find(bindingKey(group, b.binding));
                    if (it != refl.end()) img = &it->second;
                    WGPUTextureViewDimension dim;
                    WGPUTextureSampleType st;
                    WGPUSamplerBindingType smt;
                    bool ms;
                    texKindFromReflection(img, dim, st, smt, ms);
                    if (b.unfilterable_float)
                    {
                        st = WGPUTextureSampleType_UnfilterableFloat;
                        smt = WGPUSamplerBindingType_NonFiltering;
                    }
                    else if (img)
                        rememberTexKind(layout.name, group, b.binding, TexKind{dim, st, smt, ms, true});
                    else
                    {
                        TexKind known = resolveTexKind(layout.name, group, b.binding);
                        if (known.known)
                        {
                            dim = known.dim;
                            st = known.sample;
                            smt = known.sampler;
                            ms = known.multisampled;
                        }
                        else if (b.name.find("cube") != std::string::npos ||
                                 b.name.find("irradiance") != std::string::npos ||
                                 b.name.find("prefilter") != std::string::npos)
                        {
                            dim = WGPUTextureViewDimension_Cube;
                        }
                    }
                    {
                        WgBglEntry e;
                        e.binding = b.binding;
                        e.visibility = vis;
                        e.sample_type = st;
                        e.view_dimension = dim;
                        e.multisampled = ms;
                        out.push_back(e);
                    }
                    {
                        WgBglEntry e;
                        e.binding = resolveSamplerBinding(group, b.binding);
                        e.visibility = vis;
                        e.sampler_type = smt;
                        out.push_back(e);
                    }
                }
                else if (b.type == ResourceType::SampledImage)
                {
                    WGPUTextureViewDimension dim = WGPUTextureViewDimension_2D;
                    WGPUTextureSampleType st = WGPUTextureSampleType_Float;
                    WGPUSamplerBindingType smt = WGPUSamplerBindingType_Filtering;
                    bool ms = false;
                    auto it = refl.find(bindingKey(group, b.binding));
                    const bool has_img = it != refl.end();
                    texKindFromReflection(has_img ? &it->second : nullptr, dim, st, smt, ms);
                    if (has_img)
                        rememberTexKind(layout.name, group, b.binding, TexKind{dim, st, smt, ms, true});
                    else
                    {
                        TexKind known = resolveTexKind(layout.name, group, b.binding);
                        if (known.known) { dim = known.dim; st = known.sample; }
                        else if (b.name.find("cube") != std::string::npos ||
                                 b.name.find("irradiance") != std::string::npos ||
                                 b.name.find("prefilter") != std::string::npos)
                        {
                            dim = WGPUTextureViewDimension_Cube;
                        }
                    }
                    WgBglEntry e;
                    e.binding = b.binding;
                    e.visibility = vis;
                    e.sample_type = st;
                    e.view_dimension = dim;
                    e.multisampled = ms;
                    out.push_back(e);
                }
                else if (b.type == ResourceType::Sampler)
                {
                    WgBglEntry e;
                    e.binding = b.binding;
                    e.visibility = vis;
                    e.sampler_type = WGPUSamplerBindingType_Filtering;
                    out.push_back(e);
                }
                else if (b.type == ResourceType::StorageImage)
                {
                    WgBglEntry e;
                    e.binding = b.binding;
                    e.visibility = vis;
                    e.storage_access = WGPUStorageTextureAccess_WriteOnly;
                    e.storage_format = WGPUTextureFormat_RGBA8Unorm;
                    e.view_dimension = WGPUTextureViewDimension_2D;
                    out.push_back(e);
                }
            }
            return out;
        }

        std::vector<WgBglEntry> WebGPUDevice::setBglEntries(WebGPUDescriptorSet *set, uint32_t group)
        {
            std::vector<WgBglEntry> out;
            if (!set || !set->layout_obj) return out;
            const ResourceLayoutDesc &layout = set->layout_obj->desc_;

            std::vector<const ResourceBinding *> bs;
            for (const auto &b : layout.bindings)
                if (b.set == group) bs.push_back(&b);
            std::sort(bs.begin(), bs.end(), [](const ResourceBinding *a, const ResourceBinding *b) {
                return a->binding < b->binding;
            });

            for (const ResourceBinding *pb : bs)
            {
                const ResourceBinding &b = *pb;
                WGPUShaderStage vis = wgStageFlags(b.stages);
                bool dynamic = false;
                WGPUBufferBindingType bt = bufferTypeFor(b, dynamic);

                if (resourceTypeIsBuffer(b.type))
                {
                    WgBglEntry e;
                    e.binding = b.binding;
                    e.visibility = vis;
                    e.buffer_type = bt;
                    e.has_dynamic_offset = dynamic;
                    out.push_back(e);
                }
                else if (b.type == ResourceType::CombinedImageSampler || b.type == ResourceType::SampledImage)
                {
                    WGPUTextureViewDimension dim = WGPUTextureViewDimension_2D;
                    WGPUTextureSampleType st = WGPUTextureSampleType_Float;
                    WGPUSamplerBindingType smt = WGPUSamplerBindingType_Filtering;
                    auto iit = set->image_writes.find(b.binding);
                    WebGPUTexture *tex = nullptr;
                    WebGPUSampler *smp = nullptr;
                    if (iit != set->image_writes.end())
                    {
                        tex = iit->second.texture;
                        smp = iit->second.sampler;
                        if (iit->second.view_dim != WGPUTextureViewDimension_Undefined)
                            dim = iit->second.view_dim;
                    }
                    WGPUTextureViewDimension odim;
                    WGPUTextureSampleType ost;
                    WGPUSamplerBindingType osmt;
                    // Dimension/sample kind derive from the texture object
                    // itself; sampling always uses its full default view
                    // (cube / array / complete mip chain), matching Vulkan.
                    texKindFromObject(tex, smp, odim, ost, osmt);
                    if (b.unfilterable_float)
                    {
                        ost = WGPUTextureSampleType_UnfilterableFloat;
                        osmt = WGPUSamplerBindingType_NonFiltering;
                    }
                    (void)dim;
                    if (tex)
                        rememberTexKind(layout.name, group, b.binding, TexKind{odim, ost, osmt, false, true});
                    WgBglEntry te;
                    te.binding = b.binding;
                    te.visibility = vis;
                    te.sample_type = ost;
                    te.view_dimension = odim;
                    out.push_back(te);
                    if (b.type == ResourceType::CombinedImageSampler)
                    {
                        WgBglEntry se;
                        se.binding = resolveSamplerBinding(group, b.binding);
                        se.visibility = vis;
                        se.sampler_type = osmt;
                        out.push_back(se);
                    }
                }
                else if (b.type == ResourceType::Sampler)
                {
                    WgBglEntry e;
                    e.binding = b.binding;
                    e.visibility = vis;
                    e.sampler_type = WGPUSamplerBindingType_Filtering;
                    out.push_back(e);
                }
                else if (b.type == ResourceType::StorageImage)
                {
                    WgBglEntry e;
                    e.binding = b.binding;
                    e.visibility = vis;
                    e.storage_access = WGPUStorageTextureAccess_WriteOnly;
                    e.storage_format = WGPUTextureFormat_RGBA8Unorm;
                    out.push_back(e);
                }
            }
            return out;
        }

        //==================================================================
        // WGSL reflection + portable push-constant (group 3 UBO) fallback
        //==================================================================
        void WebGPUDevice::ingestWgslReflection(const std::vector<WgslBindingInfo> &infos)
        {
            // Texture bindings present in this merged stage table.
            std::unordered_set<uint64_t> texture_bindings;
            texture_bindings.reserve(infos.size() * 2);
            for (const auto &e : infos)
            {
                if (e.kind == WgslResourceKind::Texture || e.kind == WgslResourceKind::StorageTexture)
                    texture_bindings.insert(bindingKey(e.group, e.binding));
            }
            // Our offline combined-sampler split places each sampler at
            // textureBinding + WEBGPU_SAMPLER_BINDING_SHIFT, and naga preserves
            // those explicit decorations.  Pair via the reflected table and
            // only record when a texture actually occupies (g, S-32).
            for (const auto &e : infos)
            {
                if (e.kind != WgslResourceKind::Sampler) continue;
                if (e.binding < WEBGPU_SAMPLER_BINDING_SHIFT) continue;
                const uint32_t tex_binding = e.binding - WEBGPU_SAMPLER_BINDING_SHIFT;
                const uint64_t tk = bindingKey(e.group, tex_binding);
                if (texture_bindings.count(tk))
                    wgsl_sampler_binding_[tk] = e.binding;
            }
        }

        uint32_t WebGPUDevice::resolveSamplerBinding(uint32_t group, uint32_t texture_binding) const
        {
            auto it = wgsl_sampler_binding_.find(bindingKey(group, texture_binding));
            if (it != wgsl_sampler_binding_.end()) return it->second;
            // Deterministic convention from webgpu_spirv.cpp (also valid for the
            // native SPIR-V path, whose map is empty and always uses the shift).
            return texture_binding + WEBGPU_SAMPLER_BINDING_SHIFT;
        }

        WGPUBindGroupLayout WebGPUDevice::pushUboLayout()
        {
            if (push_bgl_) return push_bgl_;
            WgBglEntry e;
            e.binding = 0;
            e.visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment | WGPUShaderStage_Compute;
            e.buffer_type = WGPUBufferBindingType_Uniform;
            e.has_dynamic_offset = true;
            std::vector<WgBglEntry> entries{e};
            push_bgl_ = internBindGroupLayout(entries);
            return push_bgl_;
        }

        WGPUBindGroup WebGPUDevice::pushUboBindGroup()
        {
            if (push_bg_) return push_bg_;
            WGPUBindGroupLayout bgl = pushUboLayout();
            if (!bgl || !device_) return nullptr;

            const uint32_t align = limits_.minUniformBufferOffsetAlignment
                                       ? limits_.minUniformBufferOffsetAlignment
                                       : 256u;
            uint32_t stride = std::max<uint32_t>(align, kPushWindowBytes);
            if (align > 0) stride = ((stride + align - 1) / align) * align;
            push_slot_stride_ = stride;

            // 131072 slots * 256B = 32 MiB of per-frame draw data.  The cursor
            // resets every beginFrame; the queue timeline orders next frame's
            // writeBuffer copies after this frame's submit, so slot reuse across
            // frames is safe without a CPU fence.
            constexpr uint64_t kSlotCount = 131072;
            push_ring_size_ = uint64_t(push_slot_stride_) * kSlotCount;

            WGPUBufferDescriptor bd{};
            bd.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst;
            bd.size = push_ring_size_;
            push_ring_ = wgpuDeviceCreateBuffer(device_, &bd);
            if (!push_ring_)
            {
                GEN_LOG_ERROR("[WebGPU] failed to allocate push-constant ring (%llu bytes)",
                              (unsigned long long)push_ring_size_);
                return nullptr;
            }

            WGPUBindGroupEntry ge{};
            ge.binding = 0;
            ge.buffer = push_ring_;
            ge.offset = 0;
            ge.size = push_slot_stride_; // one slot window; dynamic offset slides it
            WGPUBindGroupDescriptor gd{};
            gd.layout = bgl;
            gd.entryCount = 1;
            gd.entries = &ge;
            push_bg_ = wgpuDeviceCreateBindGroup(device_, &gd);
            push_ring_cursor_ = 0;
            return push_bg_;
        }

        void WebGPUDevice::resetPushRing()
        {
            // Only reset once the ring exists; creation happens on first push.
            if (push_ring_) push_ring_cursor_ = 0;
        }

        uint32_t WebGPUDevice::writePushConstants(const void *data, uint32_t size)
        {
            if (!data || size == 0 || !queue_) return 0;
            if (!pushUboBindGroup() || !push_ring_) return 0;

            uint32_t copy_size = (size + 3u) & ~3u;
            if (copy_size > push_slot_stride_) copy_size = push_slot_stride_;

            uint64_t offset = 0;
            if (push_ring_cursor_ + push_slot_stride_ > push_ring_size_)
            {
                static bool s_warned_ring = false;
                if (!s_warned_ring)
                {
                    GEN_LOG_WARN("[WebGPU] push-constant ring exhausted in one frame; "
                                 "aliasing the final slot (unusually high draw count)");
                    s_warned_ring = true;
                }
                offset = push_ring_size_ - push_slot_stride_;
            }
            else
            {
                offset = push_ring_cursor_;
                push_ring_cursor_ += push_slot_stride_;
            }
            wgpuQueueWriteBuffer(queue_, push_ring_, offset, data, copy_size);
            return static_cast<uint32_t>(offset);
        }

        //==================================================================
        // Shader resolution / SPIR-V splitting
        //==================================================================
        bool WebGPUDevice::resolveSpirv(const ShaderStageDesc &sd, std::vector<uint32_t> &words,
                                         std::vector<WebGpuImageBindingInfo> &images)
        {
            const uint32_t *src = nullptr;
            size_t count = 0;

            if (sd.code_type == ShaderCodeType::Spirv && sd.code && sd.code_size >= 20)
            {
                src = static_cast<const uint32_t *>(sd.code);
                count = sd.code_size / 4;
            }
            else
            {
                // The renderer hands WebGPU the GLSL 410 variant by default;
                // the baked binary always carries SPIR-V, look it up by name.
                const Shaders::ShaderBinary *bin = Shaders::findShader(sd.name.c_str());
                if (bin && bin->spirv && bin->spirv_words > 0)
                {
                    src = bin->spirv;
                    count = bin->spirv_words;
                }
                else if (sd.code_type == ShaderCodeType::Spirv && sd.code)
                {
                    src = static_cast<const uint32_t *>(sd.code);
                    count = sd.code_size / 4;
                }
            }

            if (!src || count == 0)
            {
                GEN_LOG_ERROR("[WebGPU] no SPIR-V binary for shader '%s' (type %d)", sd.name.c_str(),
                              (int)sd.code_type);
                return false;
            }

            WebGpuSpirvResult r = webgpuSplitCombinedSamplers(src, count);
            words = std::move(r.words);
            images = std::move(r.images);

            // Align clip-space Y with the Vulkan convention the renderer's 2D
            // orientation math targets (WebGPU NDC Y points up by default).
            if (sd.stage == ShaderStageFlagBits::Vertex)
            {
                std::vector<uint32_t> flipped = webgpuFlipClipY(words.data(), words.size());
                if (!flipped.empty()) words = std::move(flipped);
            }
            return true;
        }

        WGPUShaderModule WebGPUDevice::createSpirvModule(const std::vector<uint32_t> &words)
        {
#if GS_WGPU_NATIVE
            WGPUShaderSourceSPIRV spirv{};
            spirv.chain.sType = WGPUSType_ShaderSourceSPIRV;
            spirv.codeSize = (uint32_t)words.size();
            spirv.code = words.data();
            WGPUShaderModuleDescriptor md{};
            md.nextInChain = reinterpret_cast<WGPUChainedStruct *>(&spirv);
            WGPUShaderModule mod = wgpuDeviceCreateShaderModule(device_, &md);
            return mod;
#else
            // Dawn / browser accept WGSL only.  Callers branch to
            // createWgslModule(); this stub exists so the translation unit
            // compiles without the SPIR-V source struct.
            (void)words;
            return nullptr;
#endif
        }

        WGPUShaderModule WebGPUDevice::createWgslModule(const char *code, size_t code_size)
        {
            if (!device_ || !code || code_size == 0) return nullptr;
            WGPUShaderSourceWGSL wgsl{};
            wgsl.chain.sType = WGPUSType_ShaderSourceWGSL;
            // Baked source is NUL-terminated; strlen matches wgsl_size (excl NUL).
            (void)code_size;
            wgsl.code = wgStr(code);
            WGPUShaderModuleDescriptor md{};
            md.nextInChain = reinterpret_cast<WGPUChainedStruct *>(&wgsl);
            return wgpuDeviceCreateShaderModule(device_, &md);
        }

        RHIShader *WebGPUDevice::createShader(const ShaderStageDesc &desc)
        {
            GS_PROFILE_SCOPE(Shader);
            WGPUShaderModule mod = nullptr;
            if (gsWgpuHasNativeSpirv())
            {
                std::vector<uint32_t> words;
                std::vector<WebGpuImageBindingInfo> images;
                if (!resolveSpirv(desc, words, images)) return nullptr;
                mod = createSpirvModule(words);
            }
            else
            {
                const char *code = nullptr;
                size_t size = 0;
                if (desc.code_type == ShaderCodeType::WgslSource && desc.code)
                {
                    code = static_cast<const char *>(desc.code);
                    size = desc.code_size;
                }
                else if (const Shaders::ShaderBinary *bin = Shaders::findShader(desc.name.c_str()))
                {
                    code = bin->wgsl;
                    size = bin->wgsl_size;
                }
                if (code && size)
                {
                    ingestWgslReflection(parseWgslBindings(std::string(code, size)));
                    mod = createWgslModule(code, size);
                }
            }
            if (!mod) return nullptr;
            WebGPUShader *s = new WebGPUShader();
            s->module = mod;
            s->stage_flag = desc.stage;
            s->shader_name = desc.name;
            shaders_.push_back(s);
            return s;
        }

        //==================================================================
        // Buffers
        //==================================================================
        RHIBuffer *WebGPUDevice::createBuffer(const BufferDesc &desc)
        {
            WGPUBufferUsage usage = WGPUBufferUsage_CopySrc | WGPUBufferUsage_CopyDst;
            uint32_t u = desc.usage;
            if (u & (uint32_t)BufferUsageFlagBits::Vertex) usage |= WGPUBufferUsage_Vertex;
            if (u & (uint32_t)BufferUsageFlagBits::Index) usage |= WGPUBufferUsage_Index;
            if (u & (uint32_t)BufferUsageFlagBits::Uniform) usage |= WGPUBufferUsage_Uniform;
            if (u & (uint32_t)BufferUsageFlagBits::Storage) usage |= WGPUBufferUsage_Storage;
            if (u & (uint32_t)BufferUsageFlagBits::Indirect) usage |= WGPUBufferUsage_Indirect;
            if (u & (uint32_t)BufferUsageFlagBits::TransferSrc) usage |= WGPUBufferUsage_CopySrc;
            if (u & (uint32_t)BufferUsageFlagBits::TransferDst) usage |= WGPUBufferUsage_CopyDst;

            WGPUBufferDescriptor bd{};
            bd.usage = usage;
            // Round the allocation up to the queue/copy alignment (4).  The
            // logical desc_.size is retained for ranges and readback; the
            // extra <=3 padding bytes absorb unaligned vertex/index uploads.
            constexpr uint64_t kBufferCopyAlignment = 4; // WebGPU COPY_BUFFER_ALIGNMENT
            bd.size = alignUp64(std::max<uint64_t>(desc.size, 4), kBufferCopyAlignment);
            bd.mappedAtCreation = WGPU_FALSE;
            WebGPUBuffer *b = new WebGPUBuffer();
            b->device_owner = this;
            b->desc_ = desc;
            b->buffer = wgpuDeviceCreateBuffer(device_, &bd);
            if (!b->buffer)
            {
                GEN_LOG_ERROR("[WebGPU] createBuffer '%s' size=%llu failed", desc.name.c_str(),
                              (unsigned long long)desc.size);
                delete b;
                return nullptr;
            }
            if (desc.initial_data && desc.initial_data_size > 0)
                writeBuffer(b, desc.initial_data,
                            std::min<uint64_t>(desc.initial_data_size, desc.size ? desc.size : desc.initial_data_size), 0);
            buffers_.push_back(b);
            return b;
        }

        void WebGPUDevice::writeBuffer(RHIBuffer *buffer, const void *data, uint64_t size, uint64_t offset)
        {
            Profile::Scope timing(GS_PROFILE_SITE(Upload), size);
            WebGPUBuffer *b = static_cast<WebGPUBuffer *>(buffer);
            if (!b || !b->buffer || !data || size == 0) return;

            // Fast path: both offset and size meet COPY_BUFFER_ALIGNMENT (4).
            if ((size & 3u) == 0 && (offset & 3u) == 0)
            {
                wgpuQueueWriteBuffer(queue_, b->buffer, offset, data, (size_t)size);
                return;
            }

            // General path: expand the written range to 4-aligned boundaries on
            // both ends and pad with zeros.  WGPUBuffer sizes are rounded up at
            // creation so the tail padding stays in bounds; leading padding
            // handles a (rare) misaligned offset.
            const uint8_t *src = static_cast<const uint8_t *>(data);
            const uint64_t aligned_offset = offset & ~uint64_t(3);
            const uint64_t lead = offset - aligned_offset;
            const uint64_t aligned_end = (offset + size + 3u) & ~uint64_t(3);
            const uint64_t total = aligned_end - aligned_offset;

            std::vector<uint8_t> padded((size_t)total, 0);
            memcpy(padded.data() + lead, src, (size_t)size);

            if (aligned_end > b->desc_.size)
                GEN_LOG_WARN("[WebGPU] writeBuffer range %llu..%llu exceeds logical size %llu ('%s')",
                             (unsigned long long)offset, (unsigned long long)(offset + size),
                             (unsigned long long)b->desc_.size, b->desc_.name.c_str());
            wgpuQueueWriteBuffer(queue_, b->buffer, aligned_offset, padded.data(), (size_t)total);
        }

        namespace
        {
            struct MapCtx
            {
                bool done = false;
                bool ok = false;
            };
            static void onMapBuffer(WGPUMapAsyncStatus status, WGPUStringView, void *u1, void *)
            {
                MapCtx *c = static_cast<MapCtx *>(u1);
                c->done = true;
                c->ok = (status == WGPUMapAsyncStatus_Success);
            }
        } // namespace

        void *WebGPUBuffer::map(uint64_t offset, uint64_t size)
        {
            if (!buffer || !device_owner || !device_owner->wgDevice()) return nullptr;
            if (map_ptr) return map_ptr;
            if (size == ~0ull) size = desc_.size > offset ? desc_.size - offset : desc_.size;
            map_offset = offset;
            map_size = size;

            // Always read back through a MapRead staging buffer: primary
            // buffers never carry MAP_READ usage (it is incompatible with
            // Uniform/Vertex/Storage usages).  The range starting at `offset`
            // is copied to staging offset 0, so the returned pointer already
            // points at the requested offset.
            const uint64_t copy_size = alignUp64(size, 4);
            WGPUBufferDescriptor sd{};
            sd.usage = WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead;
            sd.size = copy_size;
            map_staging = wgpuDeviceCreateBuffer(device_owner->wgDevice(), &sd);
            if (!map_staging) return nullptr;

            WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(device_owner->wgDevice(), nullptr);
            wgpuCommandEncoderCopyBufferToBuffer(enc, buffer, offset, map_staging, 0, copy_size);
            device_owner->submitEncoderAndWait(enc);

            MapCtx ctx;
            WGPUBufferMapCallbackInfo mi{};
            mi.mode = GS_WGPU_CALLBACK_MODE;
            mi.callback = onMapBuffer;
            mi.userdata1 = &ctx;
            wgpuBufferMapAsync(map_staging, WGPUMapMode_Read, 0, copy_size, mi);
            wgPumpUntil(device_owner->instance(), [&] { return ctx.done; });
            if (!ctx.ok)
            {
                GEN_LOG_ERROR("[WebGPU] buffer mapAsync failed (offset %llu size %llu)",
                              (unsigned long long)offset, (unsigned long long)size);
                wgpuBufferRelease(map_staging);
                map_staging = nullptr;
                return nullptr;
            }
            map_ptr = wgpuBufferGetMappedRange(map_staging, 0, copy_size);
            return map_ptr;
        }

        void WebGPUBuffer::unmap()
        {
            if (map_staging)
            {
                wgpuBufferUnmap(map_staging);
                wgpuBufferRelease(map_staging);
            }
            if (map_ptr)
            {
                // GetMappedRange pointer is owned by wgpu; nothing to free.
            }
            map_staging = nullptr;
            map_ptr = nullptr;
        }

        //==================================================================
        // Textures / samplers / views
        //==================================================================
        WGPUTextureView WebGPUDevice::createSampledView(WebGPUTexture *tex, uint32_t mip, uint32_t base_layer,
                                                        uint32_t layer_count, WGPUTextureViewDimension *out_dim)
        {
            if (!tex || !tex->texture) return nullptr;
            const TextureDesc &td = tex->desc_;
            const uint32_t total_layers = td.layerCount();

            WGPUTextureViewDimension dim;
            uint32_t array_count = 1;
            uint32_t base_array = base_layer;

            const bool whole_cube =
                td.type == TextureType::TexCube &&
                (base_layer == 0) &&
                (layer_count == 0 || layer_count == 6 || layer_count == 6u * td.array_layers);

            if (whole_cube)
            {
                dim = td.array_layers > 1 ? WGPUTextureViewDimension_CubeArray : WGPUTextureViewDimension_Cube;
                array_count = total_layers;
                base_array = 0;
            }
            else if (td.type == TextureType::TexCube || (td.array_layers > 1 && layer_count <= 1))
            {
                // Single face / layer sampled as 2D.
                dim = WGPUTextureViewDimension_2D;
                array_count = 1;
            }
            else if (td.type == TextureType::Tex3D)
            {
                dim = WGPUTextureViewDimension_3D;
                array_count = 1;
            }
            else if (layer_count > 1 || (td.type == TextureType::Tex2D && td.array_layers > 1 && layer_count != 1))
            {
                dim = WGPUTextureViewDimension_2DArray;
                array_count = layer_count > 0 ? layer_count : td.array_layers;
            }
            else
            {
                dim = WGPUTextureViewDimension_2D;
                array_count = 1;
            }
            if (out_dim) *out_dim = dim;

            WGPUTextureViewDescriptor vd{};
            vd.dimension = dim;
            vd.baseMipLevel = std::min(mip, td.mip_levels - 1);
            vd.mipLevelCount = td.mip_levels - vd.baseMipLevel; // whole mip chain for sampling
            vd.baseArrayLayer = base_array;
            vd.arrayLayerCount = array_count;
            vd.aspect = pixelFormatIsDepth(td.format) ? WGPUTextureAspect_DepthOnly : WGPUTextureAspect_All;
            return wgpuTextureCreateView(tex->texture, &vd);
        }

        RHITexture *WebGPUDevice::createTexture(const TextureDesc &desc)
        {
            PixelFormat native_fmt = wgResolveDepthFormat(desc.format, has_d32s8_);
            WGPUTextureFormat fmt = wgTextureFormat(native_fmt);
            if (fmt == WGPUTextureFormat_Undefined)
            {
                GEN_LOG_ERROR("[WebGPU] unsupported texture format %d for '%s'", (int)desc.format, desc.name.c_str());
                return nullptr;
            }

            // TextureBinding is always enabled: internal mip/blit passes and
            // depth sampling need it, and it combines freely with the other
            // non-map texture usages in WebGPU.
            WGPUTextureUsage usage = WGPUTextureUsage_CopySrc | WGPUTextureUsage_CopyDst |
                                     WGPUTextureUsage_TextureBinding;
            uint32_t u = desc.usage;
            if (u & (uint32_t)TextureUsageFlagBits::Sampled) usage |= WGPUTextureUsage_TextureBinding;
            if (u & (uint32_t)TextureUsageFlagBits::RenderTarget) usage |= WGPUTextureUsage_RenderAttachment;
            if (u & (uint32_t)TextureUsageFlagBits::DepthStencil) usage |= WGPUTextureUsage_RenderAttachment;
            if (u & (uint32_t)TextureUsageFlagBits::Storage) usage |= WGPUTextureUsage_StorageBinding;
            if (u & (uint32_t)TextureUsageFlagBits::TransferSrc) usage |= WGPUTextureUsage_CopySrc;
            if (u & (uint32_t)TextureUsageFlagBits::TransferDst) usage |= WGPUTextureUsage_CopyDst;
            // Our mipmap downsample renders into lower mip levels via a
            // fullscreen pass, so auto-mipmapped sampled textures need the
            // render-attachment usage at creation time.
            if (desc.generate_mipmaps || desc.mip_levels > 1)
                usage |= WGPUTextureUsage_RenderAttachment;

            WGPUExtent3D extent{std::max(1u, desc.width), std::max(1u, desc.height), 1};
            WGPUTextureDimension dimension = WGPUTextureDimension_2D;
            if (desc.type == TextureType::Tex3D)
            {
                dimension = WGPUTextureDimension_3D;
                extent.depthOrArrayLayers = std::max(1u, desc.depth);
            }
            else
            {
                extent.depthOrArrayLayers = desc.layerCount();
            }

            WGPUTextureDescriptor td{};
            td.usage = usage;
            td.dimension = dimension;
            td.size = extent;
            td.format = fmt;
            td.mipLevelCount = std::max(1u, desc.mip_levels);
            td.sampleCount = 1;

            WebGPUTexture *tex = new WebGPUTexture();
            tex->desc_ = desc;
            tex->texture = wgpuDeviceCreateTexture(device_, &td);
            if (!tex->texture)
            {
                GEN_LOG_ERROR("[WebGPU] createTexture '%s' %ux%u fmt=%d failed", desc.name.c_str(), desc.width,
                              desc.height, (int)desc.format);
                delete tex;
                return nullptr;
            }

            // Default full-resource sampling view.
            WGPUTextureViewDimension dim = WGPUTextureViewDimension_2D;
            if (desc.type == TextureType::TexCube)
                dim = desc.array_layers > 1 ? WGPUTextureViewDimension_CubeArray : WGPUTextureViewDimension_Cube;
            else if (desc.type == TextureType::Tex3D)
                dim = WGPUTextureViewDimension_3D;
            else if (desc.layerCount() > 1)
                dim = WGPUTextureViewDimension_2DArray;

            WGPUTextureViewDescriptor vd{};
            // format Undefined -> inherits the texture format (an explicit
            // format must additionally be listed in texture viewFormats).
            vd.dimension = dim;
            vd.baseMipLevel = 0;
            vd.mipLevelCount = desc.mip_levels;
            vd.baseArrayLayer = 0;
            vd.arrayLayerCount = desc.layerCount();
            vd.aspect = pixelFormatIsDepth(desc.format) ? WGPUTextureAspect_DepthOnly : WGPUTextureAspect_All;
            tex->default_view = wgpuTextureCreateView(tex->texture, &vd);

            textures_.push_back(tex);
            return tex;
        }

        RHISampler *WebGPUDevice::createSampler(const SamplerDesc &desc)
        {
            WGPUSamplerDescriptor sd{};
            sd.addressModeU = wgAddress(desc.address_u, has_border_clamp_);
            sd.addressModeV = wgAddress(desc.address_v, has_border_clamp_);
            sd.addressModeW = wgAddress(desc.address_w, has_border_clamp_);
            sd.magFilter = wgFilter(desc.mag_filter);
            sd.minFilter = wgFilter(desc.min_filter);
            sd.mipmapFilter = wgMipFilter(desc.mipmap_mode);
            sd.lodMinClamp = desc.min_lod;
            sd.lodMaxClamp = desc.max_lod > 0.0f ? desc.max_lod : 16.0f;
            sd.compare = desc.compare_enable ? wgCompare(desc.compare_op) : WGPUCompareFunction_Undefined;
            sd.maxAnisotropy = (uint16_t)std::max(1.0f, std::min(16.0f, desc.max_anisotropy));
            if (desc.max_anisotropy <= 1.0f) sd.maxAnisotropy = 1;

            WebGPUSampler *s = new WebGPUSampler();
            s->desc_ = desc;
            s->sampler = wgpuDeviceCreateSampler(device_, &sd);
            if (!s->sampler)
            {
                delete s;
                return nullptr;
            }
            samplers_.push_back(s);
            return s;
        }

    } // namespace RHI
} // namespace Genesis
