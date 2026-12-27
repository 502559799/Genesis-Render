/*
 * Genesis Render - WebGPU backend: command recording, render/compute passes,
 * dynamic offset splitting and synchronous pixel readback.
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
            constexpr uint32_t ROW_ALIGNMENT = 256;
            uint64_t wgAlignUp(uint64_t v, uint64_t a) { return a ? (v + a - 1) & ~(a - 1) : v; }

            struct MapCtx
            {
                bool done = false;
                bool ok = false;
            };
            static void onMap(WGPUMapAsyncStatus s, WGPUStringView, void *u1, void *)
            {
                MapCtx *c = static_cast<MapCtx *>(u1);
                c->done = true;
                c->ok = (s == WGPUMapAsyncStatus_Success);
            }

            // Number of dynamic buffer bindings in one group, in ascending
            // binding order (the engine's flat offset array follows that).
            uint32_t countDynamic(const ResourceLayoutDesc &layout, uint32_t group)
            {
                uint32_t n = 0;
                for (const auto &b : layout.bindings)
                {
                    if (b.set != group) continue;
                    if (b.type == ResourceType::UniformBufferDynamic ||
                        b.type == ResourceType::StorageBufferDynamic)
                        ++n;
                }
                return n;
            }
        } // namespace

        WebGPUCommandBuffer::~WebGPUCommandBuffer()
        {
            if (render_pass) wgpuRenderPassEncoderRelease(render_pass);
            if (compute_pass) wgpuComputePassEncoderRelease(compute_pass);
            if (finished) wgpuCommandBufferRelease(finished);
            if (encoder) wgpuCommandEncoderRelease(encoder);
            for (WebGPUBuffer *buffer : temporary_buffers) device->destroyBuffer(buffer);
            temporary_buffers.clear();
        }

        void WebGPUCommandBuffer::begin(CommandBufferUsage usage)
        {
            usage_ = usage;
            // Defensive cleanup if a buffer is re-recorded without submit.
            if (render_pass) { wgpuRenderPassEncoderRelease(render_pass); render_pass = nullptr; }
            if (compute_pass) { wgpuComputePassEncoderRelease(compute_pass); compute_pass = nullptr; }
            if (finished) { wgpuCommandBufferRelease(finished); finished = nullptr; }
            if (encoder) { wgpuCommandEncoderRelease(encoder); encoder = nullptr; }
            for (WebGPUBuffer *buffer : temporary_buffers) device->destroyBuffer(buffer);
            temporary_buffers.clear();

            WGPUCommandEncoderDescriptor ed{};
            encoder = wgpuDeviceCreateCommandEncoder(device->wgDevice(), &ed);
            inside_render_pass = false;
            current_pipeline = nullptr;
            immediate_size = 0;
            immediate_dirty = false;
            push_dynamic_offset = 0;
            push_group_bound = false;
        }

        void WebGPUCommandBuffer::closeComputePass()
        {
            if (compute_pass)
            {
                wgpuComputePassEncoderEnd(compute_pass);
                wgpuComputePassEncoderRelease(compute_pass);
                compute_pass = nullptr;
            }
        }

        void WebGPUCommandBuffer::end()
        {
            if (inside_render_pass) endRenderPass();
            closeComputePass();
            if (encoder && !finished)
            {
                WGPUCommandBufferDescriptor cbd{};
                finished = wgpuCommandEncoderFinish(encoder, &cbd);
                wgpuCommandEncoderRelease(encoder);
                encoder = nullptr;
            }
        }

        //==================================================================
        // Render pass
        //==================================================================
        void WebGPUCommandBuffer::beginRenderPass(RHIRenderPass *pass, RHIFramebuffer *fb,
                                                  const RenderPassBeginInfo &info)
        {
            closeComputePass();
            WebGPURenderPass *rp = static_cast<WebGPURenderPass *>(pass);
            WebGPUFramebuffer *fbo = static_cast<WebGPUFramebuffer *>(fb);
            if (!rp || !fbo || !encoder) return;

            const RenderPassDesc &rpd = rp->desc_;
            pass_width = fbo->w;
            pass_height = fbo->h;

            std::vector<WGPURenderPassColorAttachment> colors;
            WGPURenderPassDepthStencilAttachment depth{};
            bool has_depth = false;
            uint32_t color_index = 0;

            for (uint32_t i = 0; i < rpd.attachment_count; ++i)
            {
                const AttachmentDesc &ad = rpd.attachments[i];
                WGPUTextureView view = i < fbo->views.size() ? fbo->views[i] : nullptr;
                RenderPassBeginInfo::ClearValue cv;
                if (i < info.clear_count) cv = info.clears[i];

                if (ad.is_depth_stencil)
                {
                    if (!view) continue;
                    has_depth = true;
                    depth.view = view;
                    depth.depthLoadOp = wgLoadOp(ad.load_op);
                    depth.depthStoreOp = wgStoreOp(ad.store_op);
                    depth.depthClearValue = cv.depth;
                    depth.depthReadOnly = WGPU_FALSE;
                    if (wgFormatHasStencil(ad.format))
                    {
                        depth.stencilLoadOp = wgLoadOp(ad.stencil_load_op);
                        depth.stencilStoreOp = wgStoreOp(ad.stencil_store_op);
                        depth.stencilClearValue = cv.stencil;
                        depth.stencilReadOnly = WGPU_FALSE;
                    }
                    else
                    {
                        depth.stencilLoadOp = WGPULoadOp_Undefined;
                        depth.stencilStoreOp = WGPUStoreOp_Undefined;
                    }
                }
                else
                {
                    WGPURenderPassColorAttachment ca{};
                    ca.view = view;
                    ca.depthSlice = WGPU_DEPTH_SLICE_UNDEFINED;
                    ca.loadOp = wgLoadOp(ad.load_op);
                    ca.storeOp = wgStoreOp(ad.store_op);
                    ca.clearValue = WGPUColor{cv.color[0], cv.color[1], cv.color[2], cv.color[3]};
                    colors.push_back(ca);
                    ++color_index;
                }
            }

            WGPURenderPassDescriptor desc{};
            desc.colorAttachmentCount = colors.size();
            desc.colorAttachments = colors.data();
            if (has_depth) desc.depthStencilAttachment = &depth;

#if GS_WGPU_NATIVE
            WGPUPassTimestampWrites writes{};
            auto *slot = device->recording_.get();
            if (slot && this == device->frame_command_buffer_ && Profile::current &&
                Profile::current->raster && Profile::current->active_pass >= 0 && slot->count < Profile::maxPasses)
            {
                writes.querySet = slot->queries;
                writes.beginningOfPassWriteIndex = slot->count * 2;
                writes.endOfPassWriteIndex = slot->count * 2 + 1;
                slot->indices[slot->count++] = Profile::current->active_pass;
                desc.timestampWrites = &writes;
            }
#endif
            render_pass = wgpuCommandEncoderBeginRenderPass(encoder, &desc);
            inside_render_pass = true;
        }

        void WebGPUCommandBuffer::endRenderPass()
        {
            if (!inside_render_pass || !render_pass)
            {
                inside_render_pass = false;
                return;
            }
            wgpuRenderPassEncoderEnd(render_pass);
            wgpuRenderPassEncoderRelease(render_pass);
            render_pass = nullptr;
            inside_render_pass = false;
        }

        //==================================================================
        // Pipeline / vertex / descriptors
        //==================================================================
        void WebGPUCommandBuffer::bindPipeline(RHIPipeline *pipeline)
        {
            WebGPUPipeline *p = static_cast<WebGPUPipeline *>(pipeline);
            if (!p) return;
            current_pipeline = p;
            if (p->compute_)
            {
                if (render_pass) endRenderPass();
                if (!compute_pass && encoder)
                {
                    WGPUComputePassDescriptor cpd{};
                    compute_pass = wgpuCommandEncoderBeginComputePass(encoder, &cpd);
                }
                if (compute_pass && p->compute_pipeline)
                    wgpuComputePassEncoderSetPipeline(compute_pass, p->compute_pipeline);
            }
            else if (render_pass && p->render_pipeline)
            {
                wgpuRenderPassEncoderSetPipeline(render_pass, p->render_pipeline);
            }
        }

        void WebGPUCommandBuffer::bindVertexBuffer(RHIBuffer *buffer, uint64_t offset)
        {
            WebGPUBuffer *b = static_cast<WebGPUBuffer *>(buffer);
            if (!b || !b->buffer || !render_pass) return;
            const uint64_t avail = b->desc_.size > offset ? b->desc_.size - offset : 0;
            wgpuRenderPassEncoderSetVertexBuffer(render_pass, 0, b->buffer, offset, avail);
        }

        void WebGPUCommandBuffer::bindIndexBuffer(RHIBuffer *buffer, IndexType type, uint64_t offset)
        {
            WebGPUBuffer *b = static_cast<WebGPUBuffer *>(buffer);
            if (!b || !b->buffer || !render_pass) return;
            const uint64_t avail = b->desc_.size > offset ? b->desc_.size - offset : 0;
            wgpuRenderPassEncoderSetIndexBuffer(render_pass, b->buffer, wgIndexFormat(type), offset, avail);
        }

        void WebGPUCommandBuffer::bindDescriptorSets(RHIPipeline *pipeline, RHIDescriptorSet *const *sets,
                                                     uint32_t set_count, const uint32_t *dynamic_offsets,
                                                     uint32_t offset_count)
        {
            (void)pipeline;
            if (!device || set_count == 0 || !sets) return;

            uint32_t offset_cursor = 0;
            for (uint32_t i = 0; i < set_count; ++i)
            {
                WebGPUDescriptorSet *s = static_cast<WebGPUDescriptorSet *>(sets[i]);
                if (!s || !s->bind_group || !s->layout_obj)
                {
                    // Still consume the offsets belonging to this group.
                    if (s && s->layout_obj)
                        offset_cursor += countDynamic(s->layout_obj->desc_, s->group_index);
                    continue;
                }
                const uint32_t group = s->group_index;
                uint32_t dynamic_count = countDynamic(s->layout_obj->desc_, group);
                // Defensive: never read past the supplied flat array.
                if (offset_cursor + dynamic_count > offset_count)
                    dynamic_count = (offset_count > offset_cursor) ? (offset_count - offset_cursor) : 0;
                const uint32_t *offsets = dynamic_count ? dynamic_offsets + offset_cursor : nullptr;

                if (render_pass)
                    wgpuRenderPassEncoderSetBindGroup(render_pass, group, s->bind_group, dynamic_count, offsets);
                else if (compute_pass)
                    wgpuComputePassEncoderSetBindGroup(compute_pass, group, s->bind_group, dynamic_count, offsets);

                offset_cursor += dynamic_count;
            }
        }

        void WebGPUCommandBuffer::setPushConstants(const void *data, uint32_t size)
        {
            if (!data || size == 0) return;
            size = std::min<uint32_t>(size, (uint32_t)sizeof(immediate_data));
            memcpy(immediate_data, data, size);
            immediate_size = size;
            immediate_dirty = true;
            flushImmediates();
        }

        void WebGPUCommandBuffer::flushImmediates()
        {
            if (!current_pipeline || !device) return;
            WebGPUPipeline *p = current_pipeline;

            // ---- Portable group-3 dynamic UBO fallback (Dawn / browser) ----
            if (p->uses_push_ubo_)
            {
                if (immediate_dirty && immediate_size > 0)
                {
                    uint32_t n = immediate_size;
                    if (p->push_ubo_size_ > 0) n = std::min(n, p->push_ubo_size_);
                    push_dynamic_offset = device->writePushConstants(immediate_data, n);
                    immediate_dirty = false;
                    push_group_bound = true;
                }
                // (Re)bind every draw: setBindGroup for engine groups may have
                // happened after the last push, but group 3 uses a fixed index
                // and a single dynamic offset equal to the current ring slot.
                WGPUBindGroup bg = device->pushUboBindGroup();
                if (bg)
                {
                    const uint32_t off = push_dynamic_offset;
                    if (render_pass)
                        wgpuRenderPassEncoderSetBindGroup(render_pass, 3, bg, 1, &off);
                    else if (compute_pass)
                        wgpuComputePassEncoderSetBindGroup(compute_pass, 3, bg, 1, &off);
                }
                return;
            }

#if GS_WGPU_NATIVE
            // ---- wgpu-native Immediates extension --------------------------
            if (!immediate_dirty || immediate_size == 0) return;
            uint32_t n = std::min(immediate_size, p->immediate_size_);
            if (n == 0) return;
            if (render_pass)
            {
                wgpuRenderPassEncoderSetImmediates(render_pass, 0, immediate_data, n);
                immediate_dirty = false;
            }
            else if (compute_pass)
            {
                wgpuComputePassEncoderSetImmediates(compute_pass, 0, immediate_data, n);
                immediate_dirty = false;
            }
#else
            // No immediates and this pipeline did not request the UBO fallback
            // (zero push size): nothing to do.
#endif
        }

        void WebGPUCommandBuffer::setViewport(const Viewport &vp)
        {
            if (!render_pass) return;
            wgpuRenderPassEncoderSetViewport(render_pass, vp.x, vp.y, std::max(1.0f, vp.width),
                                            std::max(1.0f, vp.height), vp.min_depth, vp.max_depth);
        }

        void WebGPUCommandBuffer::setScissor(const Rect2D &r)
        {
            if (!render_pass) return;
            uint32_t x = r.x > 0 ? (uint32_t)r.x : 0u;
            uint32_t y = r.y > 0 ? (uint32_t)r.y : 0u;
            uint32_t w = r.width;
            uint32_t h = r.height;
            // Clamp to pass dimensions when known (WebGPU validates strictly).
            if (pass_width && x < pass_width) w = std::min(w, pass_width - x);
            if (pass_height && y < pass_height) h = std::min(h, pass_height - y);
            if (w == 0 || h == 0) return;
            wgpuRenderPassEncoderSetScissorRect(render_pass, x, y, w, h);
        }

        void WebGPUCommandBuffer::draw(uint32_t vc, uint32_t first_v, uint32_t ic, uint32_t first_i)
        {
            if (!render_pass) return;
            flushImmediates();
            wgpuRenderPassEncoderDraw(render_pass, vc, ic, first_v, first_i);
        }

        void WebGPUCommandBuffer::drawIndexed(uint32_t index_count, uint32_t first_index, int32_t vertex_offset,
                                              uint32_t instance_count, uint32_t first_instance)
        {
            if (!render_pass) return;
            flushImmediates();
            wgpuRenderPassEncoderDrawIndexed(render_pass, index_count, instance_count, first_index,
                                             vertex_offset, first_instance);
        }

        void WebGPUCommandBuffer::drawIndirect(RHIBuffer *indirect_buffer, uint64_t offset, uint32_t draw_count,
                                               uint32_t stride)
        {
            WebGPUBuffer *b = static_cast<WebGPUBuffer *>(indirect_buffer);
            if (!render_pass || !b || !b->buffer || !draw_count) return;
            flushImmediates();
            const uint32_t step = stride ? stride : (uint32_t)sizeof(DrawIndirectCommand);
            for (uint32_t i = 0; i < draw_count; ++i)
                wgpuRenderPassEncoderDrawIndirect(render_pass, b->buffer, offset + (uint64_t)i * step);
        }

        void WebGPUCommandBuffer::drawIndexedIndirect(RHIBuffer *indirect_buffer, uint64_t offset, uint32_t draw_count,
                                                      uint32_t stride)
        {
            WebGPUBuffer *b = static_cast<WebGPUBuffer *>(indirect_buffer);
            if (!render_pass || !b || !b->buffer || !draw_count) return;
            flushImmediates();
            const uint32_t step = stride ? stride : (uint32_t)sizeof(DrawIndexedIndirectCommand);
            for (uint32_t i = 0; i < draw_count; ++i)
                wgpuRenderPassEncoderDrawIndexedIndirect(render_pass, b->buffer, offset + (uint64_t)i * step);
        }

        void WebGPUCommandBuffer::drawMeshTasks(uint32_t group_x, uint32_t group_y, uint32_t group_z)
        {
            (void)group_x; (void)group_y; (void)group_z;
            GEN_LOG_WARN("[WebGPU] drawMeshTasks is not supported in WebGPU core; use Meshlet fallback");
        }

        void WebGPUCommandBuffer::drawMeshTasksIndirect(RHIBuffer *indirect_buffer, uint64_t offset,
                                                        uint32_t draw_count, uint32_t stride)
        {
            (void)indirect_buffer; (void)offset; (void)draw_count; (void)stride;
            GEN_LOG_WARN("[WebGPU] drawMeshTasksIndirect is not supported in WebGPU core; use Meshlet fallback");
        }

        //==================================================================
        // Compute / barriers / copies
        //==================================================================
        bool WebGPUCommandBuffer::dispatchIndirect(RHIBuffer *args, uint64_t offset)
        {
            if (!validDispatchArgs(args, offset)) return false;
            if (!compute_pass) return false;
            flushImmediates();
            wgpuComputePassEncoderDispatchWorkgroupsIndirect(compute_pass, static_cast<WebGPUBuffer *>(args)->buffer, offset);
            return true;
        }

        void WebGPUCommandBuffer::dispatch(uint32_t x, uint32_t y, uint32_t z)
        {
            if (!compute_pass) return;
            flushImmediates();
            wgpuComputePassEncoderDispatchWorkgroups(compute_pass, x, y, z);
        }

        void WebGPUCommandBuffer::bufferBarrier(RHIBuffer *, BufferAccess, BufferAccess)
        {
            // WebGPU synchronises buffer access implicitly between dispatches
            // and queue submissions; no explicit barrier exists in a pass.
        }

        void WebGPUCommandBuffer::copyBufferToBuffer(RHIBuffer *src, uint64_t so, RHIBuffer *dst, uint64_t doff,
                                                     uint64_t size)
        {
            closeComputePass();
            WebGPUBuffer *s = static_cast<WebGPUBuffer *>(src);
            WebGPUBuffer *d = static_cast<WebGPUBuffer *>(dst);
            if (!s || !d || !encoder || size == 0) return;
            // copyBufferToBuffer requires 4-byte aligned size (offsets are
            // already aligned by the engine ring / static uploads).  Buffer
            // allocations are rounded up so the <=3 padding bytes are in bounds.
            const uint64_t copy_size = (size + 3ull) & ~3ull;
            wgpuCommandEncoderCopyBufferToBuffer(encoder, s->buffer, so, d->buffer, doff, copy_size);
        }

        void WebGPUCommandBuffer::copyBufferToImage(RHIBuffer *src, RHITexture *dst, const BufferImageCopy &r)
        {
            closeComputePass();
            WebGPUBuffer *s = static_cast<WebGPUBuffer *>(src);
            WebGPUTexture *t = static_cast<WebGPUTexture *>(dst);
            if (!s || !t || !encoder) return;

            const auto side = pixelBlock(t->format()).side;
            const uint32_t tight_row = uint32_t(textureLevelBytes(t->format(), r.buffer_row_length ? r.buffer_row_length : r.width, 1));
            const auto rows = (r.height + side - 1) / side;
            const auto rows_per_image = r.buffer_image_height ? (r.buffer_image_height + side - 1) / side : rows;
            uint32_t bpr = (uint32_t)wgAlignUp(tight_row, ROW_ALIGNMENT);

            WGPUTexelCopyBufferInfo source{};
            source.buffer = s->buffer;
            source.layout.offset = r.buffer_offset;
            source.layout.bytesPerRow = bpr;
            source.layout.rowsPerImage = rows_per_image;

            // WebGPU requires a 256-byte row pitch while the common RHI accepts
            // tightly packed GPU storage buffers. Repack on the GPU instead of
            // mapping the source or exposing this backend detail to callers.
            if (bpr != tight_row)
            {
                if ((r.buffer_offset & 3u) || (tight_row & 3u))
                {
                    GEN_LOG_ERROR("[WebGPU] copyBufferToImage repack requires 4-byte aligned rows/offset");
                    return;
                }
                const uint32_t image_count = std::max(1u, r.layer_count);
                BufferDesc staging_desc;
                staging_desc.size = (uint64_t)bpr * rows_per_image * image_count;
                staging_desc.usage = (uint32_t)BufferUsageFlagBits::TransferSrc |
                                     (uint32_t)BufferUsageFlagBits::TransferDst;
                staging_desc.memory_usage = MemoryUsage::GpuOnly;
                staging_desc.name = "webgpu.buffer_image_row_repack";
                auto *staging = static_cast<WebGPUBuffer *>(device->createBuffer(staging_desc));
                if (!staging)
                {
                    GEN_LOG_ERROR("[WebGPU] copyBufferToImage cannot allocate row-repack buffer");
                    return;
                }
                for (uint32_t image = 0; image < image_count; ++image)
                {
                    for (uint32_t row = 0; row < rows; ++row)
                    {
                        const uint64_t linear_row = (uint64_t)image * rows_per_image + row;
                        const uint64_t src_offset = r.buffer_offset + linear_row * tight_row;
                        const uint64_t dst_offset = linear_row * bpr;
                        wgpuCommandEncoderCopyBufferToBuffer(encoder, s->buffer, src_offset,
                                                             staging->buffer, dst_offset, tight_row);
                    }
                }
                source.buffer = staging->buffer;
                source.layout.offset = 0;
                // Retain the RHI owning reference until this command buffer is
                // destroyed; wgpu-native does not keep an unreferenced buffer
                // alive merely because later encoding will use its id.
                temporary_buffers.push_back(staging);
            }

            WGPUTexelCopyTextureInfo dest{};
            dest.texture = t->texture;
            dest.mipLevel = r.mip_level;
            dest.origin = WGPUOrigin3D{(uint32_t)r.offset_x, (uint32_t)r.offset_y, r.base_layer};
            dest.aspect = pixelFormatIsDepth(t->format()) ? WGPUTextureAspect_DepthOnly : WGPUTextureAspect_All;

            WGPUExtent3D extent{(r.width + side - 1) / side * side, rows * side, std::max(1u, r.layer_count)};
            wgpuCommandEncoderCopyBufferToTexture(encoder, &source, &dest, &extent);
        }

        void WebGPUCommandBuffer::copyImageToBuffer(RHITexture *src, RHIBuffer *dst, const BufferImageCopy &r)
        {
            closeComputePass();
            WebGPUTexture *t = static_cast<WebGPUTexture *>(src);
            WebGPUBuffer *b = static_cast<WebGPUBuffer *>(dst);
            if (!t || !b || !encoder) return;

            const auto side = pixelBlock(t->format()).side;
            const uint32_t tight_row = uint32_t(textureLevelBytes(t->format(), r.buffer_row_length ? r.buffer_row_length : r.width, 1));
            const auto rows = (r.height + side - 1) / side;
            uint32_t bpr = (uint32_t)wgAlignUp(tight_row, ROW_ALIGNMENT);

            WGPUTexelCopyTextureInfo source{};
            source.texture = t->texture;
            source.mipLevel = r.mip_level;
            source.origin = WGPUOrigin3D{(uint32_t)r.offset_x, (uint32_t)r.offset_y, r.base_layer};
            source.aspect = pixelFormatIsDepth(t->format()) ? WGPUTextureAspect_DepthOnly : WGPUTextureAspect_All;

            WGPUTexelCopyBufferInfo dest{};
            dest.buffer = b->buffer;
            dest.layout.offset = r.buffer_offset;
            dest.layout.bytesPerRow = bpr;
            dest.layout.rowsPerImage = r.buffer_image_height ? (r.buffer_image_height + side - 1) / side : rows;

            WGPUExtent3D extent{(r.width + side - 1) / side * side, rows * side, std::max(1u, r.layer_count)};
            wgpuCommandEncoderCopyTextureToBuffer(encoder, &source, &dest, &extent);
        }

        void WebGPUCommandBuffer::pipelineBarrier(const TextureBarrier *barriers, uint32_t count)
        {
            // WebGPU tracks texture state internally; just keep RHI layout
            // bookkeeping in sync (the Vulkan backend relies on it elsewhere).
            for (uint32_t i = 0; i < count; ++i)
            {
                if (WebGPUTexture *t = static_cast<WebGPUTexture *>(barriers[i].texture))
                    t->setCurrentLayout(barriers[i].new_layout);
            }
        }

        void WebGPUCommandBuffer::generateMipmaps(RHITexture *texture)
        {
            closeComputePass();
            WebGPUTexture *t = static_cast<WebGPUTexture *>(texture);
            if (!t || !encoder || !device) return;
            device->recordGenerateMipmaps(encoder, t);
        }

        void WebGPUCommandBuffer::blitImage(RHITexture *src, uint32_t src_mip, RHITexture *dst, uint32_t dst_mip,
                                            uint32_t src_layer, uint32_t dst_layer, uint32_t layer_count,
                                            bool linear_filter)
        {
            closeComputePass();
            WebGPUTexture *s = static_cast<WebGPUTexture *>(src);
            WebGPUTexture *d = static_cast<WebGPUTexture *>(dst);
            if (!s || !d || !encoder || !device) return;
            device->recordBlitImage(encoder, s, src_mip, d, dst_mip, src_layer, dst_layer, layer_count,
                                    linear_filter);
        }

        //==================================================================
        // Synchronous readback (own encoder + map staging)
        //==================================================================
        bool WebGPUCommandBuffer::readImagePixels(RHITexture *src, uint32_t mip, uint32_t layer, void *dst,
                                                  uint32_t dst_size_bytes)
        {
            GS_PROFILE_SCOPE(Readback);
            WebGPUTexture *t = static_cast<WebGPUTexture *>(src);
            if (!t || pixelFormatIsCompressed(t->format()) || !dst || !device || !device->wgDevice()) return false;
            if (inside_render_pass || compute_pass)
            {
                GEN_LOG_ERROR("[WebGPU] readImagePixels called while a pass is open");
                return false;
            }

            const uint32_t w = std::max(1u, t->width() >> mip);
            const uint32_t h = std::max(1u, t->height() >> mip);
            const uint32_t bpp = pixelFormatBytesPerPixel(t->format());
            const uint32_t tight_row = w * bpp;
            const uint32_t row_pitch = (uint32_t)wgAlignUp(tight_row, ROW_ALIGNMENT);
            const uint64_t staging_size = uint64_t(row_pitch) * h;
            if (uint64_t(dst_size_bytes) < uint64_t(tight_row) * h)
            {
                GEN_LOG_ERROR("[WebGPU] readImagePixels dst too small: %u < %u", dst_size_bytes,
                              tight_row * h);
                return false;
            }

            WGPUBufferDescriptor bd{};
            bd.usage = WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead;
            bd.size = staging_size;
            WGPUBuffer staging = wgpuDeviceCreateBuffer(device->wgDevice(), &bd);
            if (!staging) return false;

            WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(device->wgDevice(), nullptr);
            WGPUTexelCopyTextureInfo source{};
            source.texture = t->texture;
            source.mipLevel = mip;
            source.origin = WGPUOrigin3D{0, 0, layer};
            source.aspect = pixelFormatIsDepth(t->format()) ? WGPUTextureAspect_DepthOnly
                                                            : WGPUTextureAspect_All;
            WGPUTexelCopyBufferInfo dest{};
            dest.buffer = staging;
            dest.layout.offset = 0;
            dest.layout.bytesPerRow = row_pitch;
            dest.layout.rowsPerImage = h;
            WGPUExtent3D extent{w, h, 1};
            wgpuCommandEncoderCopyTextureToBuffer(enc, &source, &dest, &extent);
            device->submitEncoderAndWait(enc);

            MapCtx ctx;
            WGPUBufferMapCallbackInfo mi{};
            mi.mode = GS_WGPU_CALLBACK_MODE;
            mi.callback = onMap;
            mi.userdata1 = &ctx;
            wgpuBufferMapAsync(staging, WGPUMapMode_Read, 0, staging_size, mi);
            wgPumpUntil(device->instance(), [&] { return ctx.done; });
            if (!ctx.ok)
            {
                GEN_LOG_ERROR("[WebGPU] readback mapAsync failed");
                wgpuBufferRelease(staging);
                return false;
            }

            const uint8_t *mapped = static_cast<const uint8_t *>(
                wgpuBufferGetConstMappedRange(staging, 0, staging_size));
            bool ok = mapped != nullptr;
            if (ok)
            {
                uint8_t *out = static_cast<uint8_t *>(dst);
                for (uint32_t y = 0; y < h; ++y)
                    memcpy(out + size_t(y) * tight_row, mapped + size_t(y) * row_pitch, tight_row);
            }
            wgpuBufferUnmap(staging);
            wgpuBufferRelease(staging);
            return ok;
        }

    } // namespace RHI
} // namespace Genesis
