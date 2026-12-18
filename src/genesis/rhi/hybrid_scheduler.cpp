/*
 * Genesis Render - platform-independent hybrid pass scheduling
 */
#include "rhi/hybrid_scheduler.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <queue>
#include <set>
#include <unordered_map>
#include <utility>

namespace Genesis
{
    namespace RHI
    {
        namespace
        {
            std::vector<uint8_t> copyBytes(const void *data, uint32_t size)
            {
                std::vector<uint8_t> result(size);
                if (size) std::memcpy(result.data(), data, size);
                return result;
            }

            uint32_t accessBit(BufferAccess access)
            {
                return 1u << static_cast<uint32_t>(access);
            }

            uint64_t subresourceKey(uint32_t mip, uint32_t layer)
            {
                return (static_cast<uint64_t>(mip) << 32) | layer;
            }

            bool resolveRange(uint32_t base, uint32_t count, uint32_t limit, uint32_t &resolved)
            {
                if (base >= limit) return false;
                resolved = count == ~0u ? limit - base : count;
                return resolved != 0 && resolved <= limit - base;
            }
        } // namespace

        //==================================================================
        // Deferred command buffer
        //==================================================================
        DeferredRHICommandBuffer::DeferredRHICommandBuffer(IRHIRayTracing *ray_tracing)
            : ray_tracing_(ray_tracing)
        {
        }

        DeferredRHICommandBuffer::~DeferredRHICommandBuffer() {}

        bool DeferredRHICommandBuffer::fail(const std::string &message)
        {
            if (error_.empty()) error_ = message;
            return false;
        }

        bool DeferredRHICommandBuffer::failPlayback(const std::string &message)
        {
            playback_error_ = message;
            return false;
        }

        bool DeferredRHICommandBuffer::canRecord()
        {
            if (!recording_) return fail("deferred command buffer is not recording");
            return error_.empty();
        }

        bool DeferredRHICommandBuffer::append(DeferredCommand command, bool compute_compatible)
        {
            if (!canRecord()) return false;
            compute_only_ &= compute_compatible;
            commands_.emplace_back(std::move(command));
            return true;
        }

        void DeferredRHICommandBuffer::begin(CommandBufferUsage usage)
        {
            (void)usage;
            if (recording_)
            {
                fail("deferred command buffer begin called while already recording");
                return;
            }
            commands_.clear();
            compute_only_ = true;
            bound_compute_ = false;
            has_compute_pipeline_ = false;
            dispatches_ = 0;
            error_.clear();
            playback_error_.clear();
            inside_render_pass_ = false;
            ended_ = false;
            recording_ = true;
        }

        void DeferredRHICommandBuffer::end()
        {
            if (!recording_)
            {
                fail("deferred command buffer end called without begin");
                return;
            }
            if (inside_render_pass_)
                fail("deferred command buffer ended with an open render pass");
            recording_ = false;
            ended_ = true;
        }

        void DeferredRHICommandBuffer::beginRenderPass(RHIRenderPass *pass, RHIFramebuffer *fb,
                                                       const RenderPassBeginInfo &info)
        {
            if (!canRecord()) return;
            if (!pass || !fb)
            {
                fail("beginRenderPass requires a render pass and framebuffer");
                return;
            }
            if (inside_render_pass_)
            {
                fail("nested render passes are not supported");
                return;
            }
            if (append([pass, fb, info](RHICommandBuffer *cmd)
                       {
                           cmd->beginRenderPass(pass, fb, info);
                           return true;
                       }))
                inside_render_pass_ = true;
        }

        void DeferredRHICommandBuffer::endRenderPass()
        {
            if (!canRecord()) return;
            if (!inside_render_pass_)
            {
                fail("endRenderPass called without a deferred beginRenderPass");
                return;
            }
            if (append([](RHICommandBuffer *cmd)
                       {
                           cmd->endRenderPass();
                           return true;
                       }))
                inside_render_pass_ = false;
        }

        void DeferredRHICommandBuffer::bindPipeline(RHIPipeline *pipeline)
        {
            if (!canRecord()) return;
            if (!pipeline)
            {
                fail("bindPipeline requires a pipeline");
                return;
            }
            const auto &layout = pipeline->resourceLayout();
            has_compute_pipeline_ = pipeline->isCompute();
            bound_compute_ = has_compute_pipeline_ &&
                (!layout.push_constant_size || layout.push_constant_stages == uint32_t(ShaderStageFlagBits::Compute)) &&
                std::all_of(layout.bindings.begin(), layout.bindings.end(),
                            [](const ResourceBinding &b) { return resourceTypeIsBuffer(b.type); });
            append([pipeline](RHICommandBuffer *cmd)
                   {
                       cmd->bindPipeline(pipeline);
                       return true;
                   }, bound_compute_);
        }

        void DeferredRHICommandBuffer::bindVertexBuffer(RHIBuffer *buffer, uint64_t offset)
        {
            if (!canRecord()) return;
            if (!buffer)
            {
                fail("bindVertexBuffer requires a buffer");
                return;
            }
            append([buffer, offset](RHICommandBuffer *cmd)
                   {
                       cmd->bindVertexBuffer(buffer, offset);
                       return true;
                   });
        }

        void DeferredRHICommandBuffer::bindIndexBuffer(RHIBuffer *buffer, IndexType type, uint64_t offset)
        {
            if (!canRecord()) return;
            if (!buffer)
            {
                fail("bindIndexBuffer requires a buffer");
                return;
            }
            append([buffer, type, offset](RHICommandBuffer *cmd)
                   {
                       cmd->bindIndexBuffer(buffer, type, offset);
                       return true;
                   });
        }

        void DeferredRHICommandBuffer::bindDescriptorSets(RHIPipeline *pipeline,
                                                          RHIDescriptorSet *const *sets, uint32_t set_count,
                                                          const uint32_t *dynamic_offsets, uint32_t offset_count)
        {
            if (!canRecord()) return;
            if (!pipeline || (set_count && !sets) || (offset_count && !dynamic_offsets))
            {
                fail("bindDescriptorSets has a null pipeline or non-empty null array");
                return;
            }

            std::vector<RHIDescriptorSet *> set_copy;
            std::vector<uint32_t> offset_copy;
            if (set_count) set_copy.assign(sets, sets + set_count);
            if (offset_count) offset_copy.assign(dynamic_offsets, dynamic_offsets + offset_count);
            const uint32_t copied_set_count = set_count;
            const uint32_t copied_offset_count = offset_count;

            append([pipeline, sets = std::move(set_copy), offsets = std::move(offset_copy),
                    copied_set_count, copied_offset_count](RHICommandBuffer *cmd)
                   {
                       cmd->bindDescriptorSets(pipeline,
                                               sets.empty() ? nullptr : sets.data(), copied_set_count,
                                               offsets.empty() ? nullptr : offsets.data(), copied_offset_count);
                       return true;
                   }, pipeline->isCompute());
        }

        void DeferredRHICommandBuffer::setPushConstants(const void *data, uint32_t size)
        {
            if (!canRecord()) return;
            if (size && !data)
            {
                fail("setPushConstants requires data when size is non-zero");
                return;
            }
            append([bytes = copyBytes(data, size), size](RHICommandBuffer *cmd)
                   {
                       cmd->setPushConstants(bytes.empty() ? nullptr : bytes.data(), size);
                       return true;
                   }, bound_compute_);
        }

        void DeferredRHICommandBuffer::setViewport(const Viewport &vp)
        {
            append([vp](RHICommandBuffer *cmd)
                   {
                       cmd->setViewport(vp);
                       return true;
                   });
        }

        void DeferredRHICommandBuffer::setScissor(const Rect2D &rect)
        {
            append([rect](RHICommandBuffer *cmd)
                   {
                       cmd->setScissor(rect);
                       return true;
                   });
        }

        void DeferredRHICommandBuffer::draw(uint32_t vertex_count, uint32_t first_vertex,
                                            uint32_t instance_count, uint32_t first_instance)
        {
            append([vertex_count, first_vertex, instance_count, first_instance](RHICommandBuffer *cmd)
                   {
                       cmd->draw(vertex_count, first_vertex, instance_count, first_instance);
                       return true;
                   });
        }

        void DeferredRHICommandBuffer::drawIndexed(uint32_t index_count, uint32_t first_index,
                                                   int32_t vertex_offset, uint32_t instance_count,
                                                   uint32_t first_instance)
        {
            append([index_count, first_index, vertex_offset, instance_count, first_instance](RHICommandBuffer *cmd)
                   {
                       cmd->drawIndexed(index_count, first_index, vertex_offset, instance_count, first_instance);
                       return true;
                   });
        }

        void DeferredRHICommandBuffer::drawIndirect(RHIBuffer *indirect_buffer, uint64_t offset,
                                                    uint32_t draw_count, uint32_t stride)
        {
            if (!canRecord()) return;
            if (!indirect_buffer)
            {
                fail("drawIndirect requires an indirect buffer");
                return;
            }
            append([indirect_buffer, offset, draw_count, stride](RHICommandBuffer *cmd)
                   {
                       cmd->drawIndirect(indirect_buffer, offset, draw_count, stride);
                       return true;
                   });
        }

        void DeferredRHICommandBuffer::drawIndexedIndirect(RHIBuffer *indirect_buffer, uint64_t offset,
                                                           uint32_t draw_count, uint32_t stride)
        {
            if (!canRecord()) return;
            if (!indirect_buffer)
            {
                fail("drawIndexedIndirect requires an indirect buffer");
                return;
            }
            append([indirect_buffer, offset, draw_count, stride](RHICommandBuffer *cmd)
                   {
                       cmd->drawIndexedIndirect(indirect_buffer, offset, draw_count, stride);
                       return true;
                   });
        }

        void DeferredRHICommandBuffer::drawMeshTasks(uint32_t group_x, uint32_t group_y, uint32_t group_z)
        {
            append([group_x, group_y, group_z](RHICommandBuffer *cmd)
                   {
                       cmd->drawMeshTasks(group_x, group_y, group_z);
                       return true;
                   });
        }

        void DeferredRHICommandBuffer::drawMeshTasksIndirect(RHIBuffer *indirect_buffer, uint64_t offset,
                                                             uint32_t draw_count, uint32_t stride)
        {
            if (!canRecord()) return;
            if (!indirect_buffer)
            {
                fail("drawMeshTasksIndirect requires an indirect buffer");
                return;
            }
            append([indirect_buffer, offset, draw_count, stride](RHICommandBuffer *cmd)
                   {
                       cmd->drawMeshTasksIndirect(indirect_buffer, offset, draw_count, stride);
                       return true;
                   });
        }

        bool DeferredRHICommandBuffer::dispatchIndirect(RHIBuffer *args, uint64_t offset)
        {
            if (!canRecord()) return false;
            if (!has_compute_pipeline_ || inside_render_pass_) return fail("dispatchIndirect requires a compute pipeline outside a render pass");
            if (!validDispatchArgs(args, offset)) return fail("dispatchIndirect requires aligned indirect arguments");
            ++dispatches_;
            return append([args, offset](RHICommandBuffer *cmd) { return cmd->dispatchIndirect(args, offset); });
        }

        void DeferredRHICommandBuffer::dispatch(uint32_t group_x, uint32_t group_y, uint32_t group_z)
        {
            ++dispatches_;
            append([group_x, group_y, group_z](RHICommandBuffer *cmd)
                   {
                       cmd->dispatch(group_x, group_y, group_z);
                       return true;
                   }, bound_compute_);
        }

        void DeferredRHICommandBuffer::bufferBarrier(RHIBuffer *buffer, BufferAccess before, BufferAccess after)
        {
            if (!canRecord()) return;
            if (!buffer)
            {
                fail("bufferBarrier requires a buffer");
                return;
            }
            append([buffer, before, after](RHICommandBuffer *cmd)
                   {
                       cmd->bufferBarrier(buffer, before, after);
                       return true;
                   });
        }

        void DeferredRHICommandBuffer::copyBufferToBuffer(RHIBuffer *src, uint64_t src_offset,
                                                          RHIBuffer *dst, uint64_t dst_offset, uint64_t size)
        {
            if (!canRecord()) return;
            if (!src || !dst)
            {
                fail("copyBufferToBuffer requires source and destination buffers");
                return;
            }
            append([src, src_offset, dst, dst_offset, size](RHICommandBuffer *cmd)
                   {
                       cmd->copyBufferToBuffer(src, src_offset, dst, dst_offset, size);
                       return true;
                   });
        }

        void DeferredRHICommandBuffer::copyBufferToImage(RHIBuffer *src, RHITexture *dst,
                                                         const BufferImageCopy &region)
        {
            if (!canRecord()) return;
            if (!src || !dst)
            {
                fail("copyBufferToImage requires a source buffer and destination texture");
                return;
            }
            append([src, dst, region](RHICommandBuffer *cmd)
                   {
                       cmd->copyBufferToImage(src, dst, region);
                       return true;
                   });
        }

        void DeferredRHICommandBuffer::copyImageToBuffer(RHITexture *src, RHIBuffer *dst,
                                                         const BufferImageCopy &region)
        {
            if (!canRecord()) return;
            if (!src || !dst)
            {
                fail("copyImageToBuffer requires a source texture and destination buffer");
                return;
            }
            append([src, dst, region](RHICommandBuffer *cmd)
                   {
                       cmd->copyImageToBuffer(src, dst, region);
                       return true;
                   });
        }

        void DeferredRHICommandBuffer::pipelineBarrier(const TextureBarrier *barriers, uint32_t count)
        {
            if (!canRecord()) return;
            if (count && !barriers)
            {
                fail("pipelineBarrier requires an array when count is non-zero");
                return;
            }
            std::vector<TextureBarrier> barrier_copy;
            if (count) barrier_copy.assign(barriers, barriers + count);
            const uint32_t copied_count = count;
            append([barriers = std::move(barrier_copy), copied_count](RHICommandBuffer *cmd)
                   {
                       cmd->pipelineBarrier(barriers.empty() ? nullptr : barriers.data(), copied_count);
                       return true;
                   });
        }

        void DeferredRHICommandBuffer::generateMipmaps(RHITexture *texture)
        {
            if (!canRecord()) return;
            if (!texture)
            {
                fail("generateMipmaps requires a texture");
                return;
            }
            append([texture](RHICommandBuffer *cmd)
                   {
                       cmd->generateMipmaps(texture);
                       return true;
                   });
        }

        void DeferredRHICommandBuffer::blitImage(RHITexture *src, uint32_t src_mip,
                                                 RHITexture *dst, uint32_t dst_mip,
                                                 uint32_t src_layer, uint32_t dst_layer,
                                                 uint32_t layer_count, bool linear_filter)
        {
            if (!canRecord()) return;
            if (!src || !dst)
            {
                fail("blitImage requires source and destination textures");
                return;
            }
            append([src, src_mip, dst, dst_mip, src_layer, dst_layer,
                    layer_count, linear_filter](RHICommandBuffer *cmd)
                   {
                       cmd->blitImage(src, src_mip, dst, dst_mip, src_layer, dst_layer,
                                      layer_count, linear_filter);
                       return true;
                   });
        }

        bool DeferredRHICommandBuffer::readImagePixels(RHITexture *src, uint32_t mip, uint32_t layer,
                                                       void *dst, uint32_t dst_size_bytes)
        {
            (void)src;
            (void)mip;
            (void)layer;
            (void)dst;
            (void)dst_size_bytes;
            return fail("readImagePixels is synchronous and cannot be deferred; use a real command buffer after playback");
        }

        void *DeferredRHICommandBuffer::nativeHandle() const
        {
            return nullptr;
        }

        bool DeferredRHICommandBuffer::rayTracingAvailable()
        {
            if (!ray_tracing_) return fail("deferred ray tracing requires a non-null IRHIRayTracing interface");
            return true;
        }

        bool DeferredRHICommandBuffer::buildAccelerationStructure(RHIAccelerationStructure *as,
                                                                  AccelerationStructureBuildMode mode)
        {
            if (!canRecord() || !rayTracingAvailable()) return false;
            if (!as) return fail("buildAccelerationStructure requires an acceleration structure");
            IRHIRayTracing *rt = ray_tracing_;
            return append([rt, as, mode](RHICommandBuffer *cmd)
                          { return rt->BuildAccelStructure(cmd, as, mode); });
        }

        bool DeferredRHICommandBuffer::compactAccelerationStructure(RHIAccelerationStructure *as)
        {
            if (!canRecord() || !rayTracingAvailable()) return false;
            if (!as) return fail("compactAccelerationStructure requires an acceleration structure");
            IRHIRayTracing *rt = ray_tracing_;
            return append([rt, as](RHICommandBuffer *cmd)
                          { return rt->CompactAccelStructure(cmd, as); });
        }

        bool DeferredRHICommandBuffer::updateTLAS(RHIAccelerationStructure *tlas,
                                                  const AccelerationStructureInstance *instances,
                                                  uint32_t instance_count,
                                                  AccelerationStructureBuildMode mode)
        {
            if (!canRecord() || !rayTracingAvailable()) return false;
            if (!tlas || (instance_count && !instances))
                return fail("updateTLAS requires a TLAS and a non-empty instance array to be valid");

            std::vector<AccelerationStructureInstance> instance_copy;
            if (instance_count) instance_copy.assign(instances, instances + instance_count);
            const uint32_t copied_count = instance_count;
            IRHIRayTracing *rt = ray_tracing_;
            return append([rt, tlas, instances = std::move(instance_copy), copied_count, mode](RHICommandBuffer *cmd)
                          {
                              return rt->UpdateTLAS(cmd, tlas, instances.empty() ? nullptr : instances.data(),
                                                    copied_count, mode);
                          });
        }

        bool DeferredRHICommandBuffer::copyRayDispatch(const RayDispatchDesc &dispatch,
                                                       std::vector<RHIDescriptorSet *> &sets,
                                                       std::vector<uint8_t> &push_constants)
        {
            if ((dispatch.set_count && !dispatch.sets) ||
                (dispatch.push_constant_size && !dispatch.push_constants))
                return fail("ray dispatch has a non-empty null descriptor or push-constant array");

            if (dispatch.set_count) sets.assign(dispatch.sets, dispatch.sets + dispatch.set_count);
            push_constants = copyBytes(dispatch.push_constants, dispatch.push_constant_size);
            return true;
        }

        bool DeferredRHICommandBuffer::traceRay(RHIRayTracingPipeline *pipeline,
                                                RHIShaderBindingTable *sbt,
                                                const RayDispatchDesc &dispatch)
        {
            if (!canRecord() || !rayTracingAvailable()) return false;
            if (!pipeline || !sbt) return fail("traceRay requires a pipeline and shader binding table");

            std::vector<RHIDescriptorSet *> sets;
            std::vector<uint8_t> push_constants;
            if (!copyRayDispatch(dispatch, sets, push_constants)) return false;
            RayDispatchDesc dispatch_copy = dispatch;
            dispatch_copy.sets = nullptr;
            dispatch_copy.push_constants = nullptr;
            IRHIRayTracing *rt = ray_tracing_;

            return append([rt, pipeline, sbt, dispatch_copy,
                           sets = std::move(sets), push_constants = std::move(push_constants)](RHICommandBuffer *cmd)
                          {
                              RayDispatchDesc playback = dispatch_copy;
                              playback.sets = sets.empty() ? nullptr : sets.data();
                              playback.push_constants = push_constants.empty() ? nullptr : push_constants.data();
                              return rt->TraceRay(cmd, pipeline, sbt, playback);
                          });
        }

        bool DeferredRHICommandBuffer::rayQueue(RHIRayTracingPipeline *pipeline,
                                                RHIShaderBindingTable *sbt,
                                                const RayDispatchDesc &dispatch)
        {
            if (!canRecord() || !rayTracingAvailable()) return false;
            if (!pipeline || !sbt) return fail("rayQueue requires a pipeline and shader binding table");
            if (inside_render_pass_ || !validDispatchArgs(dispatch.indirect_buffer, dispatch.indirect_offset))
                return fail("rayQueue requires aligned indirect arguments outside a render pass");

            std::vector<RHIDescriptorSet *> sets;
            std::vector<uint8_t> push_constants;
            if (!copyRayDispatch(dispatch, sets, push_constants)) return false;
            RayDispatchDesc dispatch_copy = dispatch;
            dispatch_copy.sets = nullptr;
            dispatch_copy.push_constants = nullptr;
            IRHIRayTracing *rt = ray_tracing_;

            return append([rt, pipeline, sbt, dispatch_copy,
                           sets = std::move(sets), push_constants = std::move(push_constants)](RHICommandBuffer *cmd)
                          {
                              RayDispatchDesc playback = dispatch_copy;
                              playback.sets = sets.empty() ? nullptr : sets.data();
                              playback.push_constants = push_constants.empty() ? nullptr : push_constants.data();
                              return rt->RayQueue(cmd, pipeline, sbt, playback);
                          });
        }

        bool DeferredRHICommandBuffer::playback(RHICommandBuffer *command_buffer)
        {
            playback_error_.clear();
            if (!command_buffer) return failPlayback("deferred playback requires a real command buffer");
            if (recording_ || !ended_)
                return failPlayback("deferred playback requires a successfully ended recording");
            if (!error_.empty()) return false;

            for (const DeferredCommand &command : commands_)
            {
                if (command(command_buffer)) continue;
                std::string message = "a deferred ray tracing command failed during playback";
                if (ray_tracing_ && ray_tracing_->lastError() && ray_tracing_->lastError()[0])
                    message += ": " + std::string(ray_tracing_->lastError());
                return failPlayback(message);
            }
            return true;
        }

        //==================================================================
        // Hybrid scheduler
        //==================================================================
        HybridScheduler::HybridScheduler(IRHIRayTracing *ray_tracing)
            : ray_tracing_(ray_tracing)
        {
        }

        HybridScheduler::~HybridScheduler() {}

        bool HybridScheduler::fail(const std::string &message)
        {
            if (error_.empty()) error_ = message;
            return false;
        }

        void HybridScheduler::resetExecutionStats()
        {
            const uint64_t successful_executions = stats_.successful_execution_count;
            stats_ = HybridSchedulerStats();
            stats_.successful_execution_count = successful_executions;
        }

        DeferredRHICommandBuffer *HybridScheduler::addPass(const PassDesc &desc)
        {
            error_.clear();
            if (desc.name.empty())
            {
                fail("hybrid pass name must not be empty");
                return nullptr;
            }
            for (const auto &pass : passes_)
            {
                if (pass->desc.name != desc.name) continue;
                fail("duplicate hybrid pass name '" + desc.name + "'");
                return nullptr;
            }

            std::unique_ptr<Pass> pass(new Pass());
            pass->desc = desc;
            auto snapshotTexture = [this](RHITexture *texture)
            {
                if (texture && texture_initial_layouts_.find(texture) == texture_initial_layouts_.end())
                    texture_initial_layouts_.emplace(texture, texture->currentLayout());
            };
            for (const PassTextureRead &read : desc.read_textures) snapshotTexture(read.texture);
            for (const PassTextureWrite &write : desc.write_textures) snapshotTexture(write.texture);
            pass->command_buffer.reset(new DeferredRHICommandBuffer(ray_tracing_));
            DeferredRHICommandBuffer *result = pass->command_buffer.get();
            passes_.emplace_back(std::move(pass));
            execution_order_.clear();
            return result;
        }

        DeferredRHICommandBuffer *HybridScheduler::commandBuffer(const std::string &pass_name)
        {
            for (const auto &pass : passes_)
                if (pass->desc.name == pass_name) return pass->command_buffer.get();
            fail("unknown hybrid pass '" + pass_name + "'");
            return nullptr;
        }

        bool HybridScheduler::normalizeResources(Pass &pass)
        {
            pass.buffers.clear();
            pass.textures.clear();

            auto findBuffer = [&pass](RHIBuffer *buffer) -> BufferUse *
            {
                for (BufferUse &use : pass.buffers)
                    if (use.buffer == buffer) return &use;
                return nullptr;
            };

            for (const PassBufferRead &read : pass.desc.read_buffers)
            {
                if (!read.buffer) return fail("pass '" + pass.desc.name + "' has a null read buffer");
                BufferUse *use = findBuffer(read.buffer);
                if (!use)
                {
                    pass.buffers.push_back(BufferUse());
                    use = &pass.buffers.back();
                    use->buffer = read.buffer;
                }
                use->read_accesses |= accessBit(read.access);
            }
            for (const PassBufferWrite &write : pass.desc.write_buffers)
            {
                if (!write.buffer) return fail("pass '" + pass.desc.name + "' has a null write buffer");
                BufferUse *use = findBuffer(write.buffer);
                if (!use)
                {
                    pass.buffers.push_back(BufferUse());
                    use = &pass.buffers.back();
                    use->buffer = write.buffer;
                }
                use->write_accesses |= accessBit(write.access);
            }

            auto addTextureUse = [&pass](RHITexture *texture, uint32_t mip, uint32_t layer,
                                         TextureLayout layout, bool write)
            {
                TextureUse *use = nullptr;
                for (TextureUse &candidate : pass.textures)
                {
                    if (candidate.texture == texture && candidate.mip == mip && candidate.layer == layer)
                    {
                        use = &candidate;
                        break;
                    }
                }
                if (!use)
                {
                    pass.textures.push_back(TextureUse());
                    use = &pass.textures.back();
                    use->texture = texture;
                    use->mip = mip;
                    use->layer = layer;
                }
                if (write)
                {
                    use->write = true;
                    use->layout = layout;
                }
                else
                {
                    use->read = true;
                    if (!use->write) use->layout = layout;
                }
            };

            for (const PassTextureRead &read : pass.desc.read_textures)
            {
                if (!read.texture) return fail("pass '" + pass.desc.name + "' has a null read texture");
                uint32_t mip_count = 0;
                uint32_t layer_count = 0;
                if (!resolveRange(read.base_mip, read.mip_count, read.texture->mipLevels(), mip_count) ||
                    !resolveRange(read.base_layer, read.layer_count, read.texture->layerCount(), layer_count))
                    return fail("pass '" + pass.desc.name + "' has an invalid read-texture subresource range");
                for (uint32_t mip = 0; mip < mip_count; ++mip)
                    for (uint32_t layer = 0; layer < layer_count; ++layer)
                        addTextureUse(read.texture, read.base_mip + mip, read.base_layer + layer,
                                      read.layout, false);
            }
            for (const PassTextureWrite &write : pass.desc.write_textures)
            {
                if (!write.texture) return fail("pass '" + pass.desc.name + "' has a null write texture");
                uint32_t mip_count = 0;
                uint32_t layer_count = 0;
                if (!resolveRange(write.base_mip, write.mip_count, write.texture->mipLevels(), mip_count) ||
                    !resolveRange(write.base_layer, write.layer_count, write.texture->layerCount(), layer_count))
                    return fail("pass '" + pass.desc.name + "' has an invalid write-texture subresource range");
                for (uint32_t mip = 0; mip < mip_count; ++mip)
                    for (uint32_t layer = 0; layer < layer_count; ++layer)
                        addTextureUse(write.texture, write.base_mip + mip, write.base_layer + layer,
                                      write.layout, true);
            }
            return true;
        }

        bool HybridScheduler::compile()
        {
            error_.clear();
            execution_order_.clear();
            resetExecutionStats();

            const size_t count = passes_.size();
            const size_t invalid_index = std::numeric_limits<size_t>::max();
            std::unordered_map<std::string, size_t> indices;
            for (size_t i = 0; i < count; ++i)
            {
                if (passes_[i]->desc.name.empty()) return fail("hybrid pass name must not be empty");
                if (!indices.emplace(passes_[i]->desc.name, i).second)
                    return fail("duplicate hybrid pass name '" + passes_[i]->desc.name + "'");
                if (!normalizeResources(*passes_[i])) return false;
            }

            using Edge = std::pair<size_t, size_t>;
            std::set<Edge> edges;
            for (size_t i = 0; i < count; ++i)
            {
                for (const std::string &dependency : passes_[i]->desc.dependencies)
                {
                    auto found = indices.find(dependency);
                    if (found == indices.end())
                        return fail("pass '" + passes_[i]->desc.name + "' has unknown dependency '" + dependency + "'");
                    edges.insert(Edge(found->second, i));
                }
            }

            std::vector<std::vector<size_t>> adjacency(count);
            std::vector<size_t> indegree(count, 0);
            for (const Edge &edge : edges)
            {
                adjacency[edge.first].push_back(edge.second);
                ++indegree[edge.second];
            }

            std::priority_queue<size_t, std::vector<size_t>, std::greater<size_t>> ready;
            for (size_t i = 0; i < count; ++i)
                if (indegree[i] == 0) ready.push(i);

            std::vector<size_t> ordered;
            ordered.reserve(count);
            while (!ready.empty())
            {
                const size_t current = ready.top();
                ready.pop();
                ordered.push_back(current);
                for (size_t next : adjacency[current])
                {
                    if (--indegree[next] == 0) ready.push(next);
                }
            }

            if (ordered.size() != count)
            {
                std::string message = "hybrid pass dependency cycle involving:";
                for (size_t i = 0; i < count; ++i)
                    if (indegree[i] != 0) message += " " + passes_[i]->desc.name;
                return fail(message);
            }

            auto addResourceEdge = [&edges, this](size_t from, size_t to)
            {
                if (from == to) return;
                if (edges.insert(Edge(from, to)).second) ++stats_.automatic_dependency_count;
            };

            struct History
            {
                size_t last_writer = std::numeric_limits<size_t>::max();
                std::vector<size_t> readers;
            };

            // Resource edges are derived in the stable explicit topological order,
            // so every inferred edge points forwards and cannot introduce a cycle.
            std::unordered_map<RHIBuffer *, History> buffer_history;
            std::unordered_map<RHITexture *, std::unordered_map<uint64_t, History>> texture_history;
            for (size_t current : ordered)
            {
                Pass &pass = *passes_[current];
                for (const BufferUse &use : pass.buffers)
                {
                    History &history = buffer_history[use.buffer];
                    if (use.read_accesses && history.last_writer != invalid_index)
                        addResourceEdge(history.last_writer, current);
                    if (use.write_accesses)
                    {
                        if (history.last_writer != invalid_index)
                            addResourceEdge(history.last_writer, current);
                        for (size_t reader : history.readers) addResourceEdge(reader, current);
                        history.readers.clear();
                        history.last_writer = current;
                    }
                    else if (use.read_accesses)
                    {
                        history.readers.push_back(current);
                    }
                }
                for (const TextureUse &use : pass.textures)
                {
                    History &history = texture_history[use.texture][subresourceKey(use.mip, use.layer)];
                    if (use.read && history.last_writer != invalid_index)
                        addResourceEdge(history.last_writer, current);
                    if (use.write)
                    {
                        if (history.last_writer != invalid_index)
                            addResourceEdge(history.last_writer, current);
                        for (size_t reader : history.readers) addResourceEdge(reader, current);
                        history.readers.clear();
                        history.last_writer = current;
                    }
                    else if (use.read)
                    {
                        history.readers.push_back(current);
                    }
                }
            }

            execution_order_.reserve(count);
            for (size_t index : ordered) execution_order_.push_back(passes_[index]->desc.name);
            stats_.pass_count = static_cast<uint32_t>(count);
            return true;
        }

        bool HybridScheduler::execute(RHICommandBuffer *cmd)
        {
            if (!compile()) return false;
            if (!cmd) return fail("hybrid execution requires a real command buffer");

            std::unordered_map<std::string, size_t> indices;
            for (size_t i = 0; i < passes_.size(); ++i) indices.emplace(passes_[i]->desc.name, i);

            // Recording errors are preflighted so they cannot cause partial playback.
            for (const std::string &name : execution_order_)
            {
                Pass &pass = *passes_[indices[name]];
                if (!pass.command_buffer->ended() || pass.command_buffer->recording())
                    return fail("pass '" + name + "' has not completed begin/end recording");
                if (!pass.command_buffer->valid())
                    return fail("pass '" + name + "' recording failed: " + pass.command_buffer->lastError());
            }

            // Snapshot every declared subresource before emitting any barrier.
            // currentLayout() is texture-wide in the RHI and may change as soon as
            // the first mip transitions, so it must not be read lazily below.
            for (const std::string &name : execution_order_)
            {
                Pass &pass = *passes_[indices[name]];
                for (const TextureUse &use : pass.textures)
                {
                    auto initial = texture_initial_layouts_.find(use.texture);
                    if (initial == texture_initial_layouts_.end())
                        return fail("pass '" + name + "' has no initial texture-layout snapshot");
                    TextureState state;
                    state.layout = initial->second;
                    texture_states_[use.texture].emplace(subresourceKey(use.mip, use.layer), state);
                }
            }

            auto buffer_states = buffer_states_;
            auto texture_states = texture_states_;
            RHIQueueClass previous_queue = RHIQueueClass::Graphics;
            bool has_previous_queue = false;

            for (const std::string &name : execution_order_)
            {
                Pass &pass = *passes_[indices[name]];
                if (has_previous_queue && previous_queue != pass.desc.queue) ++stats_.queue_switch_count;
                previous_queue = pass.desc.queue;
                has_previous_queue = true;

                auto &recording = *pass.command_buffer;
                bool independent = pass.desc.independent_compute && pass.desc.queue == RHIQueueClass::Compute &&
                    pass.desc.dependencies.empty() && pass.textures.empty() && !pass.desc.write_buffers.empty() &&
                    recording.compute_only_ && recording.dispatches_ != 0;
                for (const BufferUse &use : pass.buffers)
                {
                    // Require fresh buffers. In particular, never hoist a RAW,
                    // WAR or WAW dependency, including across execute() calls.
                    if (independent && (buffer_states.count(use.buffer) || !use.buffer->allowsAsyncCompute() ||
                        (use.read_accesses & ~accessBit(BufferAccess::ShaderRead)) ||
                        (use.write_accesses & ~accessBit(BufferAccess::ShaderWrite)))) independent = false;
                    BufferState &state = buffer_states[use.buffer];
                    const bool read_after_write = state.write_accesses && use.read_accesses;
                    const bool write_hazard = use.write_accesses &&
                                              (state.write_accesses || state.read_accesses);
                    uint32_t before_accesses = 0;
                    uint32_t after_accesses = 0;
                    if (read_after_write)
                    {
                        before_accesses |= state.write_accesses;
                        after_accesses |= use.read_accesses;
                    }
                    if (write_hazard)
                    {
                        before_accesses |= state.write_accesses | state.read_accesses;
                        after_accesses |= use.write_accesses;
                    }

                    // RHI exposes one before/after access per call.  Emit the
                    // cross-product so no earlier stage/access is discarded.
                    for (uint32_t before = 0; before < 32; ++before)
                    {
                        const uint32_t before_bit = 1u << before;
                        if (!(before_accesses & before_bit)) continue;
                        for (uint32_t after = 0; after < 32; ++after)
                        {
                            const uint32_t after_bit = 1u << after;
                            if (!(after_accesses & after_bit)) continue;
                            cmd->bufferBarrier(use.buffer, static_cast<BufferAccess>(before),
                                               static_cast<BufferAccess>(after));
                            ++stats_.automatic_buffer_barrier_count;
                        }
                    }

                    if (use.write_accesses)
                    {
                        state.write_accesses = use.write_accesses;
                        state.read_accesses = use.read_accesses;
                    }
                    else
                    {
                        // Retain the last writer and accumulate readers so a later
                        // write synchronizes with every read access, not just the last.
                        state.read_accesses |= use.read_accesses;
                    }
                }

                std::vector<TextureBarrier> barriers;
                for (const TextureUse &use : pass.textures)
                {
                    auto &subresources = texture_states[use.texture];
                    const uint64_t key = subresourceKey(use.mip, use.layer);
                    TextureState &state = subresources[key]; // pre-initialized above
                    const bool hazard = (state.write && use.read) ||
                                        (use.write && (state.write || state.read));
                    if (state.layout != use.layout || hazard)
                    {
                        TextureBarrier barrier;
                        barrier.texture = use.texture;
                        barrier.old_layout = state.layout;
                        barrier.new_layout = use.layout;
                        barrier.base_mip = use.mip;
                        barrier.mip_count = 1;
                        barrier.base_layer = use.layer;
                        barrier.layer_count = 1;
                        barriers.push_back(barrier);
                    }
                    state.layout = use.layout;
                    if (use.write)
                    {
                        state.write = true;
                        state.read = use.read;
                    }
                    else if (use.read)
                    {
                        state.read = true;
                    }
                }
                if (!barriers.empty())
                {
                    cmd->pipelineBarrier(barriers.data(), static_cast<uint32_t>(barriers.size()));
                    ++stats_.pipeline_barrier_call_count;
                    stats_.automatic_texture_barrier_count += static_cast<uint32_t>(barriers.size());
                }

                const size_t command_count = pass.command_buffer->commandCount();
                const bool submitted = independent && cmd->trySubmitIndependentCompute(
                    [](RHICommandBuffer *producer, void *user) {
                        return static_cast<DeferredRHICommandBuffer *>(user)->playback(producer);
                    }, &recording, RHICommandBuffer::ComputeConsumer::All);
                if (submitted)
                {
                    ++stats_.async_submissions;
                    stats_.async_dispatches += recording.dispatches_;
                    stats_.serial_physical_queue_fallback = false;
                }
                else if (!recording.playback(cmd))
                {
                    // The backend may have executed a prefix of this pass.  Retain
                    // all declared accesses conservatively so a retry is synchronized.
                    buffer_states_ = std::move(buffer_states);
                    texture_states_ = std::move(texture_states);
                    return fail("pass '" + name + "' playback failed: " + pass.command_buffer->lastError());
                }
                stats_.executed_command_count += static_cast<uint32_t>(command_count);
                ++stats_.executed_pass_count;
            }

            buffer_states_ = std::move(buffer_states);
            texture_states_ = std::move(texture_states);
            ++stats_.successful_execution_count;
            return true;
        }

        void HybridScheduler::clear()
        {
            passes_.clear();
            execution_order_.clear();
            error_.clear();
            stats_ = HybridSchedulerStats();
            buffer_states_.clear();
            texture_initial_layouts_.clear();
            texture_states_.clear();
        }

    } // namespace RHI
} // namespace Genesis
