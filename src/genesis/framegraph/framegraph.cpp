/*
 * Genesis Render - FrameGraph implementation (compile / pool / execute).
 */
#include "framegraph/framegraph.h"

#include "debug/profiler.hpp"
#include "foundation_layer/genesis_log.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <cmath>
#include <unordered_map>

namespace Genesis
{
    namespace FrameGraph
    {
        namespace
        {
            uint64_t fnv1a(const void *data, size_t len, uint64_t seed = 1469598103934665603ull)
            {
                uint64_t h = seed;
                const uint8_t *p = static_cast<const uint8_t *>(data);
                for (size_t i = 0; i < len; ++i)
                {
                    h ^= p[i];
                    h *= 1099511628211ull;
                }
                return h;
            }

            uint64_t hashDesc(const RHI::RenderPassDesc &d)
            {
                // Name is intentionally excluded (backend RP caches do the same).
                uint64_t h = 1469598103934665603ull;
                auto mix = [&h](uint64_t v)
                {
                    uint64_t b[2] = {v, v * 0x9e3779b97f4a7c15ull};
                    h = fnv1a(b, sizeof(b), h);
                };
                mix(d.attachment_count);
                for (uint32_t i = 0; i < d.attachment_count && i < 9; ++i)
                {
                    const RHI::AttachmentDesc &a = d.attachments[i];
                    mix((uint64_t)a.format | ((uint64_t)a.load_op << 32) | ((uint64_t)a.store_op << 40) |
                        ((uint64_t)a.stencil_load_op << 48) | ((uint64_t)a.initial_layout << 56));
                    mix((uint64_t)a.final_layout | ((uint64_t)a.is_depth_stencil << 8));
                    uint32_t c[4];
                    std::memcpy(c, a.clear_color, sizeof(c));
                    mix(c[0]); mix(c[1]); mix(c[2]); mix(c[3]);
                    uint32_t dep;
                    std::memcpy(&dep, &a.clear_depth, 4);
                    mix(dep | ((uint64_t)a.clear_stencil << 32));
                }
                return h;
            }

            RHI::TextureLayout sampledLayoutFor(Access access)
            {
                switch (access)
                {
                case Access::CopySrc: return RHI::TextureLayout::TransferSrcOptimal;
                case Access::CopyDst: return RHI::TextureLayout::TransferDstOptimal;
                case Access::Storage: return RHI::TextureLayout::General;
                case Access::Sample:
                default: return RHI::TextureLayout::ShaderReadOnlyOptimal;
                }
            }
        } // namespace

        //==================================================================
        // PassBuilder
        //==================================================================
        PassBuilder &PassBuilder::read(ResourceId resource, Access access)
        {
            if (resource == INVALID_RESOURCE) return *this;
            auto &r = graph_->resourceRef(resource);
            auto &p = graph_->passRef(id_);
            FrameGraph::Pass::ReadDep dep;
            dep.resource = resource;
            dep.access = access;
            dep.producer = r.producer; // capture the current latest writer
            p.reads.push_back(dep);
            r.readers.push_back(id_);
            // The producer -> this pass edge is materialised at compile time
            // from dep.producer (captured above).
            return *this;
        }

        PassBuilder &PassBuilder::write(ResourceId resource, Access access)
        {
            if (resource == INVALID_RESOURCE) return *this;
            auto &r = graph_->resourceRef(resource);
            r.producer = id_;
            auto &p = graph_->passRef(id_);
            // Record as a generic write dependency for introspection/lifetimes
            // without making the graph own a render-pass attachment (that is
            // what writeColor()/writeDepth() are for).  `access` documents the
            // intended usage and drives future barrier placement.
            (void)access;
            p.generic_writes.push_back(resource);
            return *this;
        }

        PassBuilder &PassBuilder::writeColor(ResourceId resource, uint32_t slot, RHI::LoadOp load, ClearColor clear)
        {
            if (resource == INVALID_RESOURCE) return *this;
            auto &p = graph_->passRef(id_);
            FrameGraph::ColorAttachment a;
            a.resource = resource;
            a.slot = slot;
            a.load = load;
            a.clear = clear;
            // Replace an existing attachment at the same MRT slot.
            for (auto &c : p.colors)
                if (c.slot == slot) { c = a; graph_->resourceRef(resource).producer = id_; return *this; }
            p.colors.push_back(a);
            auto &r = graph_->resourceRef(resource);
            r.producer = id_;
            return *this;
        }

        PassBuilder &PassBuilder::writeDepth(ResourceId resource, RHI::LoadOp load, float clear_depth,
                                             RHI::LoadOp stencil_load)
        {
            if (resource == INVALID_RESOURCE) return *this;
            auto &p = graph_->passRef(id_);
            p.has_depth = true;
            p.depth.resource = resource;
            p.depth.load = load;
            p.depth.clear_depth = clear_depth;
            p.depth.stencil_load = stencil_load;
            graph_->resourceRef(resource).producer = id_;
            return *this;
        }

        PassBuilder &PassBuilder::sideEffect(bool enabled)
        {
            graph_->passRef(id_).side_effect = enabled;
            return *this;
        }

        PassBuilder &PassBuilder::enabled(bool value)
        {
            graph_->passRef(id_).enabled = value;
            return *this;
        }

        PassBuilder &PassBuilder::execute(ExecuteFn fn)
        {
            graph_->passRef(id_).execute = std::move(fn);
            return *this;
        }

        //==================================================================
        // ExecuteContext
        //==================================================================
        ResourceView ExecuteContext::get(ResourceId id) const
        {
            ResourceView v;
            if (!graph || id == INVALID_RESOURCE || id >= graph->resources_.size()) return v;
            const auto &r = *graph->resources_[id];
            v.id = id;
            v.texture = r.real_texture;
            v.width = r.real_w;
            v.height = r.real_h;
            v.format = r.desc.depth && r.desc.format == RHI::PixelFormat::Undefined
                           ? graph->device_->info().depth_format
                           : r.desc.format;
            v.external = r.external;
            if (graph->order_.empty() || pass == INVALID_PASS || pass >= graph->passes_.size()) return v;
            const FrameGraph::Pass &p = *graph->passes_[pass];
            if (p.rp && p.fb)
            {
                bool attached = false;
                for (const auto &c : p.colors)
                    if (c.resource == id) attached = true;
                if (p.has_depth && p.depth.resource == id) attached = true;
                if (attached)
                {
                    v.render_pass = p.rp;
                    v.framebuffer = p.fb;
                }
            }
            return v;
        }

        //==================================================================
        // FrameGraph lifecycle
        //==================================================================
        FrameGraph::FrameGraph(RHI::RHIDevice *device) : device_(device) {}

        FrameGraph::~FrameGraph()
        {
            releaseGPU();
        }

        void FrameGraph::setExtent(uint32_t width, uint32_t height)
        {
            extent_w_ = std::max(1u, width);
            extent_h_ = std::max(1u, height);
        }

        FrameGraph::Resource &FrameGraph::resourceRef(ResourceId id)
        {
            return *resources_.at(id);
        }

        FrameGraph::Pass &FrameGraph::passRef(PassId id)
        {
            return *passes_.at(id);
        }

        ResourceId FrameGraph::createTexture(const TextureDesc &desc)
        {
            std::unique_ptr<Resource> r;
            if (!free_resources_.empty())
            {
                r = std::move(free_resources_.back());
                free_resources_.pop_back();
                r->readers.clear();
            }
            else
            {
                r = std::make_unique<Resource>();
            }
            r->desc = desc;
            r->external = false;
            r->external_texture = nullptr;
            r->producer = INVALID_PASS;
            r->life_first = -1;
            r->life_last = -1;
            r->pool_slot = 0;
            r->planned = false;
            r->real_texture = nullptr;
            r->real_w = r->real_h = 0;
            if (r->desc.name.empty()) r->desc.name = "fg.tex" + std::to_string(resources_.size());
            ResourceId id = (ResourceId)resources_.size();
            resources_.push_back(std::move(r));
            return id;
        }

        ResourceId FrameGraph::importTexture(const std::string &name, RHI::RHITexture *texture, bool depth,
                                             RHI::PixelFormat format)
        {
            std::unique_ptr<Resource> r;
            if (!free_resources_.empty())
            {
                r = std::move(free_resources_.back());
                free_resources_.pop_back();
                r->readers.clear();
            }
            else
            {
                r = std::make_unique<Resource>();
            }
            r->desc = TextureDesc{};
            r->desc.name = name;
            r->desc.depth = depth;
            r->external = true;
            r->external_texture = texture;
            r->producer = INVALID_PASS;
            r->life_first = -1;
            r->life_last = -1;
            r->pool_slot = 0;
            r->planned = false;
            r->real_texture = texture;
            r->real_w = r->real_h = 0;
            if (texture)
            {
                r->real_w = texture->width();
                r->real_h = texture->height();
                r->desc.format = format != RHI::PixelFormat::Undefined ? format : texture->format();
                r->desc.array_layers = texture->layerCount();
                r->desc.mip_levels = texture->mipLevels();
            }
            else
            {
                r->desc.format = format;
            }
            if (depth && r->desc.format == RHI::PixelFormat::Undefined && device_)
                r->desc.format = device_->info().depth_format;
            ResourceId id = (ResourceId)resources_.size();
            resources_.push_back(std::move(r));
            return id;
        }

        PassBuilder &FrameGraph::addPass(const std::string &name)
        {
            std::unique_ptr<Pass> p;
            if (!free_passes_.empty())
            {
                p = std::move(free_passes_.back());
                free_passes_.pop_back();
                p->reads.clear();
                p->generic_writes.clear();
                p->colors.clear();
                p->fb_textures.clear();
            }
            else
            {
                p = std::make_unique<Pass>();
            }
            p->name = name;
            p->node = recording_node_;
            p->depth = DepthAttachment{};
            p->has_depth = false;
            p->side_effect = false;
            p->enabled = true;
            p->execute = nullptr;
            p->reachable = false;
            p->culled = true;
            p->order = -1;
            p->raster = false;
            p->rp = nullptr;
            p->fb = nullptr;
            p->fb_key = 0;
            p->record_cpu_ms = 0.0;

            PassId id = (PassId)passes_.size();
            passes_.push_back(std::move(p));
            if (!free_builders_.empty())
            {
                auto b = std::move(free_builders_.back());
                free_builders_.pop_back();
                *b = PassBuilder(this, id);
                builder_keepers_.push_back(std::move(b));
            }
            else
            {
                builder_keepers_.push_back(std::make_unique<PassBuilder>(this, id));
            }
            return *builder_keepers_.back();
        }

        void FrameGraph::reset()
        {
            recording_node_ = 0;
            for (auto &b : builder_keepers_) free_builders_.push_back(std::move(b));
            builder_keepers_.clear();
            for (auto &r : resources_) free_resources_.push_back(std::move(r));
            resources_.clear();
            for (auto &p : passes_)
            {
                p->execute = nullptr;
                free_passes_.push_back(std::move(p));
            }
            passes_.clear();
            order_.clear();
            debug_passes_.clear();
            debug_resources_.clear();
            live_count_ = 0;
            // Pool slot GPU textures stay alive (frames may be in flight);
            // their assignment is replanned on the next compile.
            compiled_frame_++;
        }

        uint32_t FrameGraph::usageFor(const TextureDesc &d) const
        {
            uint32_t u = 0;
            if (d.storage) u |= (uint32_t)RHI::TextureUsageFlagBits::Storage;
            if (d.transfer_src)
                u |= (uint32_t)RHI::TextureUsageFlagBits::TransferSrc | (uint32_t)RHI::TextureUsageFlagBits::TransferDst;
            return u;
        }

        uint64_t FrameGraph::makeFramebufferKey(const Pass &p,
                                                const std::vector<RHI::RHITexture *> &textures) const
        {
            uint64_t h = 1469598103934665603ull;
            auto mixPtr = [&](const void *ptr)
            {
                uintptr_t a = reinterpret_cast<uintptr_t>(ptr);
                h = fnv1a(&a, sizeof(a), h);
            };
            for (auto *t : textures) mixPtr(t);
            // Load ops / clear layout affect the RP object.
            RHI::RenderPassDesc rpd;
            rpd.attachment_count = (uint32_t)p.colors.size() + (p.has_depth ? 1u : 0u);
            uint32_t idx = 0;
            for (const auto &c : p.colors)
            {
                auto &a = rpd.attachments[idx++];
                a.format = device_ && textures.size() > c.slot && textures[c.slot] ? textures[c.slot]->format()
                                                                                     : RHI::PixelFormat::RGBA8_UNORM;
                a.load_op = c.load;
                a.store_op = RHI::StoreOp::Store;
                a.initial_layout = c.load == RHI::LoadOp::Clear ? RHI::TextureLayout::Undefined
                                                                 : RHI::TextureLayout::ShaderReadOnlyOptimal;
                a.final_layout = RHI::TextureLayout::ShaderReadOnlyOptimal;
            }
            if (p.has_depth)
            {
                auto &a = rpd.attachments[idx++];
                const Resource &dr = *resources_[p.depth.resource];
                a.format = dr.real_texture ? dr.real_texture->format() : device_->info().depth_format;
                a.is_depth_stencil = true;
                a.load_op = p.depth.load;
                a.store_op = RHI::StoreOp::Store;
                a.stencil_load_op = p.depth.load == RHI::LoadOp::Clear ? RHI::LoadOp::Clear : RHI::LoadOp::Load;
                a.stencil_store_op = RHI::StoreOp::Store;
                a.initial_layout = p.depth.load == RHI::LoadOp::Clear ? RHI::TextureLayout::Undefined
                                                                       : RHI::TextureLayout::DepthStencilAttachmentOptimal;
                a.final_layout = RHI::TextureLayout::DepthStencilAttachmentOptimal;
            }
            h ^= hashDesc(rpd) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
            return h;
        }

        void FrameGraph::destroyFBCache()
        {
            if (!device_)
            {
                fb_cache_.clear();
                return;
            }
            for (auto &e : fb_cache_)
                if (e.fb) device_->destroyFramebuffer(e.fb);
            fb_cache_.clear();
        }

        void FrameGraph::invalidateTexture(RHI::RHITexture *texture)
        {
            if (!texture) return;
            for (auto it = fb_cache_.begin(); it != fb_cache_.end();)
            {
                bool hit = false;
                for (RHI::RHITexture *t : it->textures)
                {
                    if (t == texture) { hit = true; break; }
                }
                if (hit)
                {
                    if (device_ && it->fb) device_->destroyFramebuffer(it->fb);
                    it = fb_cache_.erase(it);
                }
                else
                {
                    ++it;
                }
            }
        }

        void FrameGraph::flushRetired()
        {
            if (!device_)
            {
                retired_textures_.clear();
                return;
            }
            for (auto *t : retired_textures_)
            {
                if (!t) continue;
                invalidateTexture(t);
                device_->destroyTexture(t);
            }
            retired_textures_.clear();
        }

        void FrameGraph::releaseGPU()
        {
            if (!device_)
            {
                slots_.clear();
                destroyFBCache();
                return;
            }
            device_->waitIdle();
            destroyFBCache();
            for (auto &s : slots_)
                if (s.texture) device_->destroyTexture(s.texture);
            for (auto *t : retired_textures_)
                if (t) device_->destroyTexture(t);
            retired_textures_.clear();
            slots_.clear();
            // Every external resource keeps its own pointer; nothing to do.
            for (auto &r : resources_)
                if (r && r->external) r->real_texture = r->external_texture;
        }

        //==================================================================
        // Compile
        //==================================================================
        bool FrameGraph::compile()
        {
            GS_ZONE_N("FrameGraph::compile");
            compiled_frame_++;
            order_.clear();
            if (!device_)
            {
                GEN_LOG_ERROR("[FrameGraph] compile without an RHI device");
                return false;
            }

            const PassId n = (PassId)passes_.size();

            // ---- 1. resolve resource dimensions + declared usage ----
            for (auto &rptr : resources_)
            {
                Resource &r = *rptr;
                uint32_t w = r.desc.width ? r.desc.width
                              : std::max(1u, (uint32_t)std::lround(extent_w_ * r.desc.scale));
                uint32_t h = r.desc.height ? r.desc.height
                               : std::max(1u, (uint32_t)std::lround(extent_h_ * r.desc.scale));
                r.real_w = r.external && r.external_texture ? r.external_texture->width() : w;
                r.real_h = r.external && r.external_texture ? r.external_texture->height() : h;
                r.planned = true;
                r.life_first = r.life_last = -1;
                if (!r.external)
                {
                    r.desc.usage = usageFor(r.desc);
                    if (r.desc.depth && r.desc.format == RHI::PixelFormat::Undefined)
                        r.desc.format = device_->info().depth_format;
                }
            }
            // Fold pass declarations into texture usage.
            for (auto &pptr : passes_)
            {
                Pass &p = *pptr;
                for (const Pass::ReadDep &dep : p.reads)
                {
                    const ResourceId rid = dep.resource;
                    const Access access = dep.access;
                    if (rid >= resources_.size()) continue;
                    Resource &r = *resources_[rid];
                    uint32_t bit = 0;
                    switch (access)
                    {
                    case Access::CopySrc: bit = (uint32_t)RHI::TextureUsageFlagBits::TransferSrc; break;
                    case Access::CopyDst: bit = (uint32_t)RHI::TextureUsageFlagBits::TransferDst; break;
                    case Access::Storage: bit = (uint32_t)RHI::TextureUsageFlagBits::Storage; break;
                    default: bit = (uint32_t)RHI::TextureUsageFlagBits::Sampled; break;
                    }
                    if (!r.external) r.desc.usage |= bit;
                }
                for (const auto &c : p.colors)
                    if (c.resource < resources_.size() && !resources_[c.resource]->external)
                        resources_[c.resource]->desc.usage |= (uint32_t)RHI::TextureUsageFlagBits::RenderTarget;
                if (p.has_depth && p.depth.resource < resources_.size() &&
                    !resources_[p.depth.resource]->external)
                {
                    auto &dr = *resources_[p.depth.resource];
                    dr.desc.usage |= (uint32_t)RHI::TextureUsageFlagBits::DepthStencil;
                    // Depth is also sampled by later AO/shadow passes in this engine.
                    dr.desc.usage |= (uint32_t)RHI::TextureUsageFlagBits::Sampled;
                }
            }

            // ---- 2. dependency edges producer -> consumers ----
            // adjacency indexed by pass id.
            std::vector<std::vector<PassId>> consumers(n);
            std::vector<uint32_t> indegree(n, 0);
            auto addEdge = [&](PassId from, PassId to)
            {
                if (from == INVALID_PASS || to == INVALID_PASS || from == to) return;
                auto &adj = consumers[from];
                if (std::find(adj.begin(), adj.end(), to) == adj.end())
                {
                    adj.push_back(to);
                    indegree[to]++;
                }
            };
            for (PassId pi = 0; pi < n; ++pi)
            {
                Pass &p = *passes_[pi];
                for (const Pass::ReadDep &dep : p.reads)
                {
                    const ResourceId rid = dep.resource;
                    if (rid >= resources_.size())
                    {
                        GEN_LOG_ERROR("[FrameGraph] pass '%s' reads invalid resource %u", p.name.c_str(), rid);
                        return false;
                    }
                    // Use the producer captured when read() was declared, so a
                    // later pass reusing the same resource cannot retarget it.
                    if (dep.producer != INVALID_PASS) addEdge(dep.producer, pi);
                    // Imported resources may be populated outside the graph.
                }
            }

            // ---- 3. cull backwards from enabled side-effect passes ----
            std::vector<char> reachable(n, 0);
            std::vector<PassId> stack;
            for (PassId i = 0; i < n; ++i)
                if (passes_[i]->side_effect && passes_[i]->enabled)
                {
                    reachable[i] = 1;
                    stack.push_back(i);
                }
            while (!stack.empty())
            {
                PassId cur = stack.back();
                stack.pop_back();
                // Mark the producer captured for each declared read.
                for (const Pass::ReadDep &dep : passes_[cur]->reads)
                {
                    PassId prod = dep.producer;
                    if (prod != INVALID_PASS && passes_[prod]->enabled && !reachable[prod])
                    {
                        reachable[prod] = 1;
                        stack.push_back(prod);
                    }
                }
            }
            for (PassId i = 0; i < n; ++i)
            {
                Pass &p = *passes_[i];
                p.reachable = reachable[i];
                p.culled = !(p.enabled && reachable[i]);
                p.order = -1;
            }

            // Validate enabled live passes have producers for transient reads.
            for (PassId i = 0; i < n; ++i)
            {
                if (passes_[i]->culled) continue;
                for (const Pass::ReadDep &dep : passes_[i]->reads)
                {
                    const ResourceId rid = dep.resource;
                    if (rid >= resources_.size()) continue;
                    const Resource &r = *resources_[rid];
                    if (!r.external && dep.producer != INVALID_PASS && passes_[dep.producer]->culled)
                    {
                        GEN_LOG_WARN("[FrameGraph] pass '%s' reads '%s' whose producer is culled/disabled",
                                     passes_[i]->name.c_str(), r.desc.name.c_str());
                    }
                }
            }

            // ---- 4. stable topological order over LIVE passes only ----
            // Build indegrees using only edges whose two endpoints survive
            // culling, then Kahn-schedule with declaration order tiebreak.
            std::vector<uint32_t> live_deg(n, 0);
            uint32_t live_total = 0;
            for (PassId i = 0; i < n; ++i)
                if (!passes_[i]->culled) ++live_total;
            for (PassId from = 0; from < n; ++from)
            {
                if (passes_[from]->culled) continue;
                for (PassId to : consumers[from])
                    if (!passes_[to]->culled) ++live_deg[to];
            }
            order_.clear();
            std::vector<char> scheduled(n, 0);
            while ((uint32_t)order_.size() < live_total)
            {
                int32_t pick = -1;
                for (PassId i = 0; i < n; ++i)
                {
                    if (scheduled[i] || passes_[i]->culled) continue;
                    if (live_deg[i] == 0) { pick = (int32_t)i; break; } // lowest declaration id
                }
                if (pick < 0)
                {
                    GEN_LOG_ERROR("[FrameGraph] dependency cycle among %u live passes", live_total);
                    return false;
                }
                scheduled[pick] = 1;
                Pass &pp = *passes_[pick];
                pp.order = (int32_t)order_.size();
                order_.push_back((PassId)pick);
                for (PassId to : consumers[pick])
                    if (!passes_[to]->culled && live_deg[to] > 0) --live_deg[to];
            }
            live_count_ = (uint32_t)order_.size();

            // ---- 5. lifetimes + pool aliasing ----
            for (auto &rptr : resources_)
            {
                Resource &r = *rptr;
                r.life_first = r.life_last = -1;
                r.pool_slot = 0;
            }
            for (PassId pid : order_)
            {
                const Pass &p = *passes_[pid];
                auto touch = [&](ResourceId rid)
                {
                    if (rid >= resources_.size()) return;
                    Resource &r = *resources_[rid];
                    if (r.life_first < 0) r.life_first = p.order;
                    r.life_last = std::max(r.life_last, p.order);
                };
                for (const Pass::ReadDep &rd : p.reads) touch(rd.resource);
                for (ResourceId wid : p.generic_writes) touch(wid);
                for (const auto &c : p.colors) touch(c.resource);
                if (p.has_depth) touch(p.depth.resource);
            }

            // One interval list per planned slot; slots are described by the
            // physical format/size key of their first resource.
            struct PlanSlot
            {
                RHI::PixelFormat format;
                uint32_t w, h, layers, mips;
                bool depth;
                uint32_t usage = 0;
                std::vector<std::pair<int32_t, int32_t>> intervals;
            };
            std::vector<PlanSlot> plan_slots;
            auto overlaps = [](const std::pair<int32_t, int32_t> &a, int32_t f, int32_t l)
            {
                return !(a.second < f || a.first > l);
            };

            for (auto &rptr : resources_)
            {
                Resource &r = *rptr;
                if (r.external || r.life_first < 0) continue; // unused transient: never allocated
                const RHI::PixelFormat fmt =
                    (r.desc.depth && r.desc.format == RHI::PixelFormat::Undefined && device_)
                        ? device_->info().depth_format
                        : r.desc.format;
                int32_t chosen = -1;
                for (uint32_t s = 0; s < plan_slots.size(); ++s)
                {
                    PlanSlot &sl = plan_slots[s];
                    if (sl.format != fmt || sl.w != r.real_w || sl.h != r.real_h ||
                        sl.layers != r.desc.array_layers || sl.mips != r.desc.mip_levels || sl.depth != r.desc.depth)
                        continue;
                    bool clash = false;
                    for (const auto &iv : sl.intervals)
                        if (overlaps(iv, r.life_first, r.life_last)) { clash = true; break; }
                    if (!clash) { chosen = (int32_t)s; break; }
                }
                if (chosen < 0)
                {
                    PlanSlot s;
                    s.format = fmt; s.w = r.real_w; s.h = r.real_h;
                    s.layers = r.desc.array_layers; s.mips = r.desc.mip_levels; s.depth = r.desc.depth;
                    chosen = (int32_t)plan_slots.size();
                    plan_slots.push_back(std::move(s));
                }
                PlanSlot &slot = plan_slots[chosen];
                slot.intervals.emplace_back(r.life_first, r.life_last);
                slot.usage |= r.desc.usage;
                r.pool_slot = (uint32_t)chosen;
            }

            // ---- 6. realize physical textures (persistent slot vector) ----
            if (slots_.size() < plan_slots.size()) slots_.resize(plan_slots.size());
            for (uint32_t si = 0; si < plan_slots.size(); ++si)
            {
                const PlanSlot &ps = plan_slots[si];
                PoolSlot &cur = slots_[si];
                const bool same = cur.texture && cur.format == ps.format && cur.w == ps.w && cur.h == ps.h &&
                                  cur.layers == ps.layers && cur.mips == ps.mips && cur.depth == ps.depth &&
                                  (cur.usage & ps.usage) == ps.usage;
                if (!same)
                {
                    // Retire the old allocation (if any); it stays alive until
                    // releaseGPU() so in-flight frames never reference a
                    // destroyed texture.  Normally this only happens on
                    // resize / drastic graph changes.
                    if (cur.texture)
                    {
                        invalidateTexture(cur.texture);
                        retired_textures_.push_back(cur.texture);
                    }
                    RHI::TextureDesc td;
                    td.type = RHI::TextureType::Tex2D; // layer_count drives array/cube views
                    td.format = ps.format;
                    td.width = ps.w;
                    td.height = ps.h;
                    td.array_layers = ps.layers;
                    td.mip_levels = ps.mips;
                    td.usage = ps.usage ? ps.usage
                                        : ((uint32_t)RHI::TextureUsageFlagBits::Sampled |
                                           (uint32_t)RHI::TextureUsageFlagBits::RenderTarget);
                    td.name = "fg.pool." + std::to_string(si);
                    RHI::RHITexture *tex = device_->createTexture(td);
                    if (!tex)
                    {
                        GEN_LOG_ERROR("[FrameGraph] failed to create pooled texture slot %u (%ux%u fmt %d)", si, ps.w,
                                      ps.h, (int)ps.format);
                        return false;
                    }
                    cur.texture = tex;
                    cur.format = ps.format;
                    cur.w = ps.w;
                    cur.h = ps.h;
                    cur.layers = ps.layers;
                    cur.mips = ps.mips;
                    cur.depth = ps.depth;
                    cur.usage = td.usage;
                }
            }
            // Assign real textures to resources.
            for (auto &rptr : resources_)
            {
                Resource &r = *rptr;
                if (r.external)
                {
                    r.real_texture = r.external_texture;
                }
                else if (r.life_first >= 0 && r.pool_slot < slots_.size())
                {
                    r.real_texture = slots_[r.pool_slot].texture;
                }
                else
                {
                    r.real_texture = nullptr; // culled / unused
                }
            }

            // ---- 7. mark raster passes + reset per-pass cache ----
            for (auto &pptr : passes_)
            {
                Pass &p = *pptr;
                p.rp = nullptr;
                p.fb = nullptr;
                p.fb_textures.clear();
                p.fb_key = 0;
                p.record_cpu_ms = 0.0;
                p.raster = !p.colors.empty() || p.has_depth;
            }

            rebuildDebugInfo();
            return true;
        }

        uint32_t FrameGraph::pooledAllocationCount() const
        {
            uint32_t n = 0;
            for (const auto &s : slots_)
                if (s.texture) ++n;
            return n;
        }

        RHI::RHITexture *FrameGraph::texture(ResourceId id) const
        {
            if (id >= resources_.size()) return nullptr;
            return resources_[id]->real_texture;
        }

        uint32_t FrameGraph::resourceWidth(ResourceId id) const
        {
            if (id >= resources_.size()) return 0;
            return resources_[id]->real_w;
        }

        uint32_t FrameGraph::resourceHeight(ResourceId id) const
        {
            if (id >= resources_.size()) return 0;
            return resources_[id]->real_h;
        }

        //==================================================================
        // Execute
        //==================================================================
        void FrameGraph::execute(RHI::RHICommandBuffer *cmd)
        {
            GS_ZONE_N("FrameGraph::execute");
            if (!cmd || !device_ || order_.empty()) return;
            const auto t0 = std::chrono::steady_clock::now();

            for (PassId pid : order_)
            {
                executing_node_ = passes_[pid]->node;
                executing_name_ = &passes_[pid]->name;
                executePass(cmd, pid);
            }
            executing_name_ = nullptr;
            executing_node_ = 0;

            last_execute_ms_ =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            GS_PLOT_F("FrameGraph/execute ms", last_execute_ms_);
            GS_PLOT("FrameGraph/live passes", (int64_t)order_.size());
            rebuildDebugInfo();
        }

        void FrameGraph::executePass(RHI::RHICommandBuffer *cmd, PassId pid)
        {
            Pass &p = *passes_[pid];
            if (p.culled || !p.enabled) return;
            GS_ZONE_DYNAMIC(std::string("FG pass: ") + p.name);
            {
                const auto p0 = std::chrono::steady_clock::now();

                // Explicit layout transitions for resources only sampled /
                // copied inside this pass (they are not framebuffer attachments
                // of this pass, so beginRenderPass does not transition them).
                for (const Pass::ReadDep &rdep : p.reads)
                {
                    const ResourceId rid = rdep.resource;
                    const Access access = rdep.access;
                    if (rid >= resources_.size()) continue;
                    Resource &r = *resources_[rid];
                    RHI::RHITexture *tex = r.real_texture;
                    if (!tex) continue;
                    const RHI::TextureLayout wanted = sampledLayoutFor(access);
                    const RHI::TextureLayout current = tex->currentLayout();
                    if (access == Access::Storage)
                    {
                        if (current != RHI::TextureLayout::General)
                        {
                            RHI::TextureBarrier b;
                            b.texture = tex;
                            b.old_layout = current;
                            b.new_layout = RHI::TextureLayout::General;
                            b.base_mip = 0; b.mip_count = tex->mipLevels();
                            b.base_layer = 0; b.layer_count = tex->layerCount();
                            cmd->pipelineBarrier(&b, 1);
                            tex->setCurrentLayout(RHI::TextureLayout::General);
                        }
                    }
                    else if (access == Access::Sample || access == Access::CopySrc || access == Access::CopyDst)
                    {
                        if (current != wanted && current != RHI::TextureLayout::General)
                        {
                            RHI::TextureBarrier b;
                            b.texture = tex;
                            b.old_layout = current;
                            b.new_layout = wanted;
                            b.base_mip = 0; b.mip_count = tex->mipLevels();
                            b.base_layer = 0; b.layer_count = tex->layerCount();
                            cmd->pipelineBarrier(&b, 1);
                            tex->setCurrentLayout(wanted);
                        }
                    }
                }

                uint32_t pw = extent_w_, ph = extent_h_;

                if (p.raster)
                {
                    // Build attachment list ordered: color slots ascending,
                    // then depth (must match RenderPassDesc attachment order).
                    std::vector<RHI::RHITexture *> attachments;
                    uint32_t color_count = (uint32_t)p.colors.size();
                    // MRT slots may be sparse; normalize by max slot+1.
                    uint32_t max_slot = 0;
                    for (const auto &c : p.colors) max_slot = std::max(max_slot, c.slot);
                    color_count = std::max(color_count, max_slot + 1);
                    std::vector<const ColorAttachment *> by_slot(color_count, nullptr);
                    for (const auto &c : p.colors) by_slot[c.slot] = &c;

                    RHI::RenderPassDesc rpd;
                    rpd.name = "fg." + p.name;
                    rpd.attachment_count = color_count + (p.has_depth ? 1u : 0u);

                    RHI::RenderPassBeginInfo begin;
                    begin.clear_count = rpd.attachment_count;

                    for (uint32_t slot = 0; slot < color_count; ++slot)
                    {
                        // Missing MRT slot: repeat slot 0's texture is invalid;
                        // engine never uses sparse MRT. Treat as error.
                        if (!by_slot[slot])
                        {
                            GEN_LOG_ERROR("[FrameGraph] pass '%s': missing color attachment slot %u", p.name.c_str(), slot);
                            return;
                        }
                        const ColorAttachment &ca = *by_slot[slot];
                        Resource &cr = *resources_[ca.resource];
                        RHI::RHITexture *tex = cr.real_texture;
                        if (!tex) return;
                        attachments.push_back(tex);
                        pw = cr.real_w; ph = cr.real_h;

                        RHI::AttachmentDesc &ad = rpd.attachments[slot];
                        ad.format = tex->format();
                        ad.load_op = ca.load;
                        ad.store_op = RHI::StoreOp::Store;
                        ad.initial_layout = ca.load == RHI::LoadOp::Clear
                                                ? RHI::TextureLayout::Undefined
                                                : RHI::TextureLayout::ShaderReadOnlyOptimal;
                        ad.final_layout = RHI::TextureLayout::ShaderReadOnlyOptimal;
                        ad.is_depth_stencil = false;

                        begin.clears[slot].color[0] = ca.clear.r;
                        begin.clears[slot].color[1] = ca.clear.g;
                        begin.clears[slot].color[2] = ca.clear.b;
                        begin.clears[slot].color[3] = ca.clear.a;
                    }
                    if (p.has_depth)
                    {
                        Resource &dr = *resources_[p.depth.resource];
                        RHI::RHITexture *dtex = dr.real_texture;
                        if (!dtex) return;
                        attachments.push_back(dtex);
                        const uint32_t di = color_count;
                        RHI::AttachmentDesc &ad = rpd.attachments[di];
                        ad.format = dtex->format();
                        ad.is_depth_stencil = true;
                        ad.load_op = p.depth.load;
                        ad.store_op = RHI::StoreOp::Store;
                        ad.stencil_load_op = p.depth.load == RHI::LoadOp::Clear ? RHI::LoadOp::Clear : RHI::LoadOp::Load;
                        ad.stencil_store_op = RHI::StoreOp::DontCare;
                        ad.initial_layout = p.depth.load == RHI::LoadOp::Clear
                                                ? RHI::TextureLayout::Undefined
                                                : RHI::TextureLayout::DepthStencilAttachmentOptimal;
                        ad.final_layout = RHI::TextureLayout::DepthStencilAttachmentOptimal;
                        begin.clears[di].depth = p.depth.clear_depth;
                        begin.clears[di].stencil = 0;
                        if (p.colors.empty()) { pw = dr.real_w; ph = dr.real_h; }
                    }

                    // Framebuffer / RP cache (keyed by texture pointers + desc).
                    uint64_t key = makeFramebufferKey(p, attachments);
                    RHI::RHIFramebuffer *fb = nullptr;
                    RHI::RHIRenderPass *rp = nullptr;
                    for (const auto &e : fb_cache_)
                        if (e.key == key) { fb = e.fb; rp = e.rp; break; }
                    if (!fb)
                    {
                        rp = device_->createRenderPass(rpd);
                        RHI::FramebufferDesc fbd;
                        fbd.render_pass = rpd;
                        fbd.width = pw;
                        fbd.height = ph;
                        fbd.name = "fg.fb." + p.name;
                        for (auto *t : attachments)
                            fbd.attachments.push_back(RHI::FramebufferDesc::Attachment{t, 0, 0});
                        fb = device_->createFramebuffer(fbd);
                        if (!rp || !fb)
                        {
                            GEN_LOG_ERROR("[FrameGraph] pass '%s': failed to create RP/FB", p.name.c_str());
                            if (fb) device_->destroyFramebuffer(fb);
                            if (rp) device_->destroyRenderPass(rp);
                            return;
                        }
                        fb_cache_.push_back(FBCacheEntry{key, rp, fb, attachments});
                    }
                    p.rp = rp;
                    p.fb = fb;
                    p.fb_key = key;
                    p.fb_textures = attachments;

                    cmd->beginRenderPass(rp, fb, begin);
                    cmd->setViewport(RHI::Viewport{0, 0, (float)pw, (float)ph, 0.0f, 1.0f});
                    cmd->setScissor(RHI::Rect2D{0, 0, pw, ph});
                    if (p.execute)
                    {
                        ExecuteContext ctx{this, device_, cmd, pid, pw, ph};
                        p.execute(ctx);
                    }
                    cmd->endRenderPass();

                    // Ensure sampled color attachments end in a layout the
                    // backend tracks consistently (RP final already requests
                    // ShaderReadOnly; VK updates tracking in endRenderPass).
                }
                else if (p.execute)
                {
                    ExecuteContext ctx{this, device_, cmd, pid, extent_w_, extent_h_};
                    p.execute(ctx);
                }

                p.record_cpu_ms =
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - p0).count();
            }
        }

        //==================================================================
        // Introspection
        //==================================================================
        void FrameGraph::rebuildDebugInfo()
        {
            debug_passes_.clear();
            debug_resources_.clear();
            for (PassId i = 0; i < passes_.size(); ++i)
            {
                const Pass &p = *passes_[i];
                PassDebugInfo d;
                d.id = i;
                d.name = p.name;
                d.execution_order = p.order;
                d.side_effect = p.side_effect;
                d.enabled = p.enabled;
                d.culled = p.culled;
                d.raster = p.raster;
                d.record_cpu_ms = p.record_cpu_ms;
                for (const Pass::ReadDep &rd : p.reads) d.reads.push_back(rd.resource);
                for (const auto &c : p.colors)
                    d.writes.push_back(PassDebugInfo::Attachment{c.resource, c.slot, false, c.load});
                if (p.has_depth)
                    d.writes.push_back(PassDebugInfo::Attachment{p.depth.resource, 0, true, p.depth.load});
                debug_passes_.push_back(std::move(d));
            }
            for (ResourceId i = 0; i < resources_.size(); ++i)
            {
                const Resource &r = *resources_[i];
                ResourceDebugInfo d;
                d.id = i;
                d.name = r.desc.name;
                d.external = r.external;
                d.transient_pooled = !r.external && r.life_first >= 0;
                d.format = r.desc.format;
                d.width = r.real_w;
                d.height = r.real_h;
                d.first_pass = r.life_first;
                d.last_pass = r.life_last;
                d.pool_slot = r.pool_slot;
                d.texture = r.real_texture;
                debug_resources_.push_back(std::move(d));
            }
        }

        std::string FrameGraph::toDot() const
        {
            std::string s = "digraph FrameGraph {\n  rankdir=LR;\n  node [shape=box,fontname=\"Helvetica\"];\n";
            for (const PassDebugInfo &p : debug_passes_)
            {
                const char *color = p.culled ? "gray" : (p.side_effect ? "#b5e0b5" : "#cfe3ff");
                s += "  p" + std::to_string(p.id) + " [label=\"" + p.name + "\" style=filled fillcolor=\"" + color +
                     "\"];\n";
            }
            for (const auto &r : debug_resources_)
            {
                s += "  r" + std::to_string(r.id) + " [shape=cylinder,label=\"" + r.name + "\\n" +
                     std::to_string(r.width) + "x" + std::to_string(r.height) +
                     (r.external ? " (ext)" : " (pool " + std::to_string(r.pool_slot) + ")") +
                     "\"" + (r.first_pass < 0 ? ",color=gray" : "") + "];\n";
            }
            // Edges resource -> pass (reads), pass -> resource (writes).
            for (const auto &p : debug_passes_)
            {
                for (ResourceId rid : p.reads)
                {
                    s += "  r" + std::to_string(rid) + " -> p" + std::to_string(p.id) +
                         (p.culled ? " [style=dotted,color=gray];" : ";") + "\n";
                }
                for (const auto &a : p.writes)
                    s += "  p" + std::to_string(p.id) + " -> r" + std::to_string(a.resource) +
                         (p.culled ? " [style=dotted,color=gray];" : ";") + "\n";
            }
            s += "}\n";
            return s;
        }

    } // namespace FrameGraph
} // namespace Genesis
