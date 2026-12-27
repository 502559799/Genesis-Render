/*
 * Genesis Render - WebGPU backend: descriptor sets (bind groups), texture
 * uploads and immediate command submission.
 */
#include "debug/frame_profile.hpp"
#include "rhi/webgpu/webgpu_device.hpp"
#include "rhi/webgpu/webgpu_util.hpp"
#include "foundation_layer/genesis_log.hpp"

#include <algorithm>
#include <cstring>

namespace Genesis
{
    namespace RHI
    {
        namespace
        {
            constexpr uint32_t TEX_ROW_ALIGNMENT = 256;

            uint64_t wgAlignUp(uint64_t v, uint64_t a) { return a ? (v + a - 1) & ~(a - 1) : v; }
        } // namespace

        WebGPUDescriptorSet::~WebGPUDescriptorSet()
        {
            // Image views currently alias the texture-owned default view, so
            // the descriptor set does NOT own them and must not release them
            // here: the engine may destroy a texture before its descriptor set,
            // and dereferencing the stored texture pointer would be a UAF.
            // wgpu bind groups internally ref the underlying view objects.
            image_writes.clear();
            buffer_writes.clear();
            if (bind_group) wgpuBindGroupRelease(bind_group);
            bind_group = nullptr;
        }

        void WebGPUDescriptorSet::releaseView(ImageWrite &iw)
        {
            // No per-write owned views are created today (they alias the
            // texture default view released by destroyTexture()).
            iw.view = nullptr;
        }

        void WebGPUDescriptorSet::write(const WriteDescriptorSet *writes, uint32_t count)
        {
            if (!device || !layout_obj || !writes) return;

            for (uint32_t i = 0; i < count; ++i)
            {
                const WriteDescriptorSet &w = writes[i];

                if (resourceTypeIsBuffer(w.type))
                {
                    if (!w.buffer_info) continue;
                    for (uint32_t e = 0; e < std::max(1u, w.count); ++e)
                    {
                        const DescriptorBufferInfo &bi = w.buffer_info[e];
                        WebGPUBuffer *buf = static_cast<WebGPUBuffer *>(bi.buffer);
                        if (!buf) continue;
                        BufferWrite bw;
                        bw.buffer = buf;
                        bw.offset = bi.offset;
                        bw.range = bi.range;
                        bw.type = w.type;
                        buffer_writes[w.binding + e] = bw;
                    }
                }
                else
                {
                    if (!w.image_info) continue;
                    for (uint32_t e = 0; e < std::max(1u, w.count); ++e)
                    {
                        const DescriptorImageInfo &ii = w.image_info[e];
                        WebGPUTexture *tex = static_cast<WebGPUTexture *>(ii.texture);
                        WebGPUSampler *smp = static_cast<WebGPUSampler *>(ii.sampler);
                        if (!tex) continue;

                        const uint32_t key = w.binding + e;
                        auto old = image_writes.find(key);
                        if (old != image_writes.end()) releaseView(old->second);

                        ImageWrite iw;
                        iw.texture = tex;
                        iw.sampler = smp;
                        iw.mip = ii.mip_level;
                        iw.base_layer = ii.base_array_layer;
                        iw.layer_count = ii.layer_count;
                        // Sampling uses the texture's full default view (cube
                        // dimension / array layers / complete mip chain).
                        iw.view = tex->default_view;
                        iw.view_dim = WGPUTextureViewDimension_Undefined;
                        image_writes[key] = iw;
                    }
                }
            }
            rebuild();
        }

        void WebGPUDescriptorSet::rebuild()
        {
            if (!device || !layout_obj) return;

            std::vector<WgBglEntry> neutral = device->setBglEntries(this, group_index);
            group_layout = device->internBindGroupLayout(neutral);
            if (!group_layout) return;

            const ResourceLayoutDesc &layout = layout_obj->desc_;
            std::vector<const ResourceBinding *> bs;
            for (const auto &b : layout.bindings)
                if (b.set == group_index) bs.push_back(&b);
            std::sort(bs.begin(), bs.end(), [](const ResourceBinding *a, const ResourceBinding *b) {
                return a->binding < b->binding;
            });

            std::vector<WGPUBindGroupEntry> entries;
            entries.reserve(bs.size() * 2);
            // Indices of entries carrying texture views (for safe fallback).
            struct ImageEntryRef { size_t index; bool cube; };
            std::vector<ImageEntryRef> image_entries;

            auto addBuffer = [&](const ResourceBinding &b, bool dynamic) {
                WGPUBindGroupEntry e{};
                e.binding = b.binding;
                uint64_t base_offset = 0;
                uint64_t range = 0;
                WebGPUBuffer *buf = nullptr;
                auto it = buffer_writes.find(b.binding);
                if (it != buffer_writes.end() && it->second.buffer)
                {
                    const BufferWrite &bw = it->second;
                    buf = bw.buffer;
                    base_offset = bw.offset;
                    range = bw.range;
                }
                const bool storage = b.type == ResourceType::StorageBuffer ||
                                      b.type == ResourceType::StorageBufferDynamic;
                if (!buf || !buf->buffer)
                {
                    e.buffer = storage ? device->defaultStorageBuffer() : device->defaultUniformBuffer();
                    e.offset = 0;
                    e.size = 256;
                }
                else
                {
                    e.buffer = buf->buffer;
                    e.offset = base_offset;
                    uint64_t size;
                    if (dynamic)
                        size = range > 0 ? range : 256;
                    else
                        size = range > 0 ? range : WGPU_WHOLE_SIZE;
                    if (size != WGPU_WHOLE_SIZE && base_offset + size > buf->desc_.size)
                        size = buf->desc_.size > base_offset ? buf->desc_.size - base_offset : 0;
                    e.size = size;
                }
                entries.push_back(e);
            };

            for (const ResourceBinding *pb : bs)
            {
                const ResourceBinding &b = *pb;
                bool dynamic = false;
                switch (b.type)
                {
                case ResourceType::UniformBufferDynamic:
                case ResourceType::StorageBufferDynamic: dynamic = true; [[fallthrough]];
                case ResourceType::UniformBuffer:
                case ResourceType::StorageBuffer:
                    addBuffer(b, dynamic);
                    break;

                case ResourceType::CombinedImageSampler:
                {
                    WGPUTextureView view = device->defaultView2D();
                    WGPUSampler sampler = b.unfilterable_float ? device->blitSampler(false) : device->defaultSampler();
                    bool want_cube = false;
                    bool depth_as_float = false;
                    auto it = image_writes.find(b.binding);
                    if (it != image_writes.end())
                    {
                        WebGPUTexture *tex = it->second.texture;
                        if (tex && tex->desc_.type == TextureType::TexCube) want_cube = true;
                        const bool comparison =
                            it->second.sampler && it->second.sampler->desc_.compare_enable;
                        // Raw depth supports unfilterable-float + nearest, and
                        // depth comparisons use a comparison sampler.
                        if (tex && pixelFormatIsDepth(tex->format()) && !comparison && !b.unfilterable_float)
                            depth_as_float = true;
                        else if (it->second.view)
                            view = it->second.view;
                        if (it->second.sampler && it->second.sampler->sampler)
                            sampler = it->second.sampler->sampler;
                        if (!depth_as_float && tex && tex->desc_.type == TextureType::TexCube &&
                            tex->default_view)
                            view = tex->default_view;
                    }
                    if (depth_as_float)
                        view = want_cube ? device->defaultViewCube() : device->defaultView2D();
                    {
                        WGPUBindGroupEntry te{};
                        te.binding = b.binding;
                        te.textureView = view;
                        image_entries.push_back({entries.size(), want_cube});
                        entries.push_back(te);
                    }
                    {
                        WGPUBindGroupEntry se{};
                        // Reflected sampler binding (== texture+32 for the
                        // offline-split WGSL and the native SPIR-V convention).
                        se.binding = device->resolveSamplerBinding(group_index, b.binding);
                        se.sampler = sampler;
                        entries.push_back(se);
                    }
                    break;
                }
                case ResourceType::SampledImage:
                {
                    WGPUTextureView view = device->defaultView2D();
                    bool cube = false;
                    auto it = image_writes.find(b.binding);
                    if (it != image_writes.end() && it->second.view)
                    {
                        view = it->second.view;
                        cube = it->second.texture && it->second.texture->desc_.type == TextureType::TexCube;
                    }
                    WGPUBindGroupEntry te{};
                    te.binding = b.binding;
                    te.textureView = view;
                    image_entries.push_back({entries.size(), cube});
                    entries.push_back(te);
                    break;
                }
                case ResourceType::Sampler:
                {
                    WGPUSampler sampler = device->defaultSampler();
                    auto it = image_writes.find(b.binding);
                    if (it != image_writes.end() && it->second.sampler)
                        sampler = it->second.sampler->sampler;
                    WGPUBindGroupEntry se{};
                    se.binding = b.binding;
                    se.sampler = sampler;
                    entries.push_back(se);
                    break;
                }
                case ResourceType::StorageImage:
                {
                    // Storage images are not used by the current renderer; bind
                    // the default view so group creation stays valid.
                    WGPUBindGroupEntry te{};
                    te.binding = b.binding;
                    te.textureView = device->defaultView2D();
                    entries.push_back(te);
                    break;
                }
                }
            }

            if (bind_group)
            {
                wgpuBindGroupRelease(bind_group);
                bind_group = nullptr;
            }

            auto createGroup = [&]() -> WGPUBindGroup {
                WGPUBindGroupDescriptor bgd{};
                bgd.layout = group_layout;
                bgd.entryCount = entries.size();
                bgd.entries = entries.data();
                return wgpuDeviceCreateBindGroup(device->wgDevice(), &bgd);
            };

            // Validate creation in an error scope so an incompatible view never
            // produces a half-valid group that later aborts queue submission.
            device->pushValidationScope();
            WGPUBindGroup created = createGroup();
            if (device->popValidationScope(nullptr) && created)
            {
                bind_group = created;
                return;
            }
            if (created) wgpuBindGroupRelease(created);

            // Generic safe retry: neutralise every sampled/storage view.
            GEN_LOG_WARN("[WebGPU] bind group set %u ('%s') incompatible; using default views",
                         group_index, layout.name.c_str());
            for (const auto &ref : image_entries)
            {
                if (ref.index < entries.size())
                    entries[ref.index].textureView =
                        ref.cube ? device->defaultViewCube() : device->defaultView2D();
            }
            device->pushValidationScope();
            created = createGroup();
            if (device->popValidationScope("fallback bind group") && created)
                bind_group = created;
            else if (created)
                wgpuBindGroupRelease(created);
        }

        RHIDescriptorSet *WebGPUDevice::createDescriptorSet(RHIResourceLayout *layout, uint32_t set_index)
        {
            WebGPUResourceLayout *l = static_cast<WebGPUResourceLayout *>(layout);
            if (!l) return nullptr;
            uint32_t max_set = 0;
            bool any = false;
            for (const auto &b : l->desc_.bindings)
            {
                any = true;
                max_set = std::max(max_set, b.set);
            }
            if (!any || set_index > max_set)
            {
                // Push-constant-only layouts have no descriptor groups; the
                // engine never allocates sets for them.
                if (!any) return nullptr;
                GEN_LOG_ERROR("[WebGPU] descriptor set index %u out of range (max %u)", set_index, max_set);
                return nullptr;
            }
            WebGPUDescriptorSet *s = new WebGPUDescriptorSet();
            s->device = this;
            s->layout_obj = l;
            s->group_index = set_index;
            descriptor_sets_.push_back(s);
            // Build a valid all-default group immediately; real writes rebuild.
            s->rebuild();
            return s;
        }

        //==================================================================
        // Texture upload (rows repacked to the WebGPU 256-byte pitch)
        //==================================================================
        void WebGPUDevice::writeTexture(RHITexture *texture, const void *data, uint64_t size, uint32_t width,
                                        uint32_t height, uint32_t mip, uint32_t base_layer, uint32_t layer_count)
        {
            Profile::Scope timing(GS_PROFILE_SITE(Upload), size);
            WebGPUTexture *tex = static_cast<WebGPUTexture *>(texture);
            if (!tex || !tex->texture || !data || size == 0 || width == 0 || height == 0) return;

            if (pixelFormatIsCompressed(tex->format()))
            {
                // Queue writes take tightly packed block rows. WebGPU's copy
                // extent uses physical texels, including partial final blocks.
                const auto b = pixelBlock(tex->format());
                const uint32_t cols = (width + b.side - 1) / b.side;
                const uint32_t rows = (height + b.side - 1) / b.side;
                if (size != uint64_t(cols) * b.bytes * rows * layer_count) return;
                WGPUTexelCopyTextureInfo dest{};
                dest.texture = tex->texture;
                dest.mipLevel = mip;
                dest.origin = WGPUOrigin3D{0, 0, base_layer};
                dest.aspect = WGPUTextureAspect_All;
                WGPUTexelCopyBufferLayout layout{};
                layout.bytesPerRow = cols * b.bytes;
                layout.rowsPerImage = rows;
                WGPUExtent3D extent{cols * b.side, rows * b.side, layer_count};
                wgpuQueueWriteTexture(queue_, &dest, data, size, &layout, &extent);
                tex->setCurrentLayout(TextureLayout::ShaderReadOnlyOptimal);
                return;
            }

            const uint32_t bpp = pixelFormatBytesPerPixel(tex->format());
            const uint32_t src_row = width * bpp;
            const uint32_t dst_row = (uint32_t)wgAlignUp(src_row, TEX_ROW_ALIGNMENT);
            const uint32_t layers = std::max(1u, layer_count);

            const uint8_t *src = static_cast<const uint8_t *>(data);
            std::vector<uint8_t> padded((size_t)dst_row * height * layers, 0);
            for (uint32_t l = 0; l < layers; ++l)
            {
                for (uint32_t y = 0; y < height; ++y)
                {
                    const size_t src_off = ((size_t)l * height + y) * src_row;
                    const size_t dst_off = ((size_t)l * height + y) * dst_row;
                    if (src_off + src_row <= size)
                        memcpy(padded.data() + dst_off, src + src_off, src_row);
                }
            }

            WGPUTexelCopyTextureInfo dest{};
            dest.texture = tex->texture;
            dest.mipLevel = mip;
            dest.origin = WGPUOrigin3D{0, 0, base_layer};
            dest.aspect = pixelFormatIsDepth(tex->format()) ? WGPUTextureAspect_DepthOnly : WGPUTextureAspect_All;

            WGPUTexelCopyBufferLayout layout{};
            layout.offset = 0;
            layout.bytesPerRow = dst_row;
            layout.rowsPerImage = height;

            WGPUExtent3D extent{width, height, layers};
            wgpuQueueWriteTexture(queue_, &dest, padded.data(), padded.size(), &layout, &extent);

            tex->setCurrentLayout(TextureLayout::ShaderReadOnlyOptimal);
        }

        //==================================================================
        // Immediate command buffer helper
        //==================================================================
        void WebGPUDevice::submitImmediate(void (*record_fn)(RHICommandBuffer *, void *), void *user_data)
        {
            if (!record_fn) return;
            RHICommandBuffer *cb = createCommandBuffer(CommandBufferUsage::OneTimeSubmit);
            if (!cb) return;
            cb->begin(CommandBufferUsage::OneTimeSubmit);
            record_fn(cb, user_data);
            cb->end();
            submitAndWait(cb);
            destroyCommandBuffer(cb);
        }

    } // namespace RHI
} // namespace Genesis
