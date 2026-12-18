#include "renderer/virtual_texture.hpp"
#include "renderer/frame_resources.hpp"
#include "renderer/render_scene.hpp"
#include "foundation_layer/genesis_log.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include "resource/virtual_texture_source.hpp"
#ifndef __EMSCRIPTEN__
#include <condition_variable>
#include <mutex>
#include <thread>
#endif

namespace Genesis::Render
{
    using namespace GVT;
    namespace
    {
        struct Region
        {
            float u = 1e30f, v = 1e30f, right = -1e30f, bottom = -1e30f;
            float screenW = 1, screenH = 1;
            void add(float x, float y)
            {
                u = std::min(u, x);
                v = std::min(v, y);
                right = std::max(right, x);
                bottom = std::max(bottom, y);
            }
        };
        // Clip in homogeneous coordinates before measuring visible UVs. A triangle
        // spanning the screen must not request its entire (mostly invisible) texture.
        struct Point
        {
            Math::Vec4 p;
            float u, v;
        };
        Region coverage(const RenderItem &it, const CameraState &cam)
        {
            auto mesh = it.cpu_mesh;
            if (!mesh || mesh->indices.empty() || mesh->indices.size() > 6144 || mesh->has_skin || it.cpu_vertices ||
                it.vertex_buffer_override)
                return {0, 0, 1, 1};
            auto vp = cam.view_projection * it.model;
            Region r, screen;
            const auto scale = it.material->uv_scale, offset = it.material->uv_offset;
            for (size_t i = 0; i + 2 < mesh->indices.size(); i += 3)
            {
                Point a[12], b[12];
                for (unsigned k = 0; k < 3; k++)
                {
                    auto index = mesh->indices[i + k];
                    if (index >= mesh->vertices.size())
                        return {0, 0, 1, 1};
                    auto &v = mesh->vertices[index];
                    a[k] = {vp * Math::Vec4(v.position[0], v.position[1], v.position[2], 1),
                            v.uv0[0] * scale.x + offset.x, v.uv0[1] * scale.y + offset.y};
                }
                Point *src = a, *dst = b;
                unsigned count = 3;
                for (int plane = 0; plane < 6 && count; ++plane)
                {
                    auto distance = [&](const Math::Vec4 &p) {
                        switch (plane)
                        {
                        case 0:
                            return p.w + p.x;
                        case 1:
                            return p.w - p.x;
                        case 2:
                            return p.w + p.y;
                        case 3:
                            return p.w - p.y;
                        case 4:
                            return cam.depth_zero_to_one ? p.z : p.w + p.z;
                        default:
                            return p.w - p.z;
                        }
                    };
                    unsigned next = 0;
                    for (unsigned k = 0; k < count; k++)
                    {
                        auto &p = src[k], &q = src[(k + 1) % count];
                        float d = distance(p.p), e = distance(q.p);
                        if (next > 10)
                            return {0, 0, 1, 1};
                        if (d >= 0)
                            dst[next++] = p;
                        if ((d < 0) != (e < 0))
                        {
                            float t = d / (d - e);
                            dst[next++] = {p.p + (q.p - p.p) * t, p.u + (q.u - p.u) * t, p.v + (q.v - p.v) * t};
                        }
                    }
                    count = next;
                    std::swap(src, dst);
                }
                for (unsigned k = 0; k < count; ++k)
                {
                    r.add(src[k].u, src[k].v);
                    const auto &p = src[k].p;
                    if (p.w > 0)
                        screen.add(p.x / p.w, p.y / p.w);
                }
            }
            if (!(r.right >= r.u && r.bottom >= r.v) ||
                std::max({std::abs(r.u), std::abs(r.v), std::abs(r.right), std::abs(r.bottom)}) > 1e6f)
                return {0, 0, 1, 1};
            r.screenW = std::clamp((screen.right - screen.u) * .5f, 0.f, 1.f);
            r.screenH = std::clamp((screen.bottom - screen.v) * .5f, 0.f, 1.f);
            return r;
        }
        struct Job
        {
            std::shared_ptr<Source> data;
            unsigned id;
            Bytes pixels;
        };
        using Batch = std::vector<Job>;
        struct Slot
        {
            unsigned id = 0;
            uint64_t last = 0;
        };
    } // namespace

    class VirtualTexture
    {
      public:
        std::shared_ptr<Source> source = std::make_shared<Source>();
        RHI::RHITexture *atlas = nullptr;
        std::array<Slot, Capacity> slots{};
        uint32_t used = 1, level = 1, failed = 0;
        uint64_t evicted = 0, stamp = 0;
        bool borders = false;
        std::vector<uint8_t> bad;
        std::vector<unsigned> wanted;
        std::vector<Region> regions;

        unsigned find(unsigned id) const
        {
            for (unsigned i = 0; i < used; ++i)
                if (slots[i].id == id)
                    return i;
            return Capacity;
        }
        void plan(unsigned width, unsigned height)
        {
            ++stamp;
            unsigned n = 1;
            for (auto &r : regions)
            {
                float pixels = std::max(width * r.screenW / std::max(.001f, r.right - r.u),
                                        height * r.screenH / std::max(.001f, r.bottom - r.v));
                while (n < source->grid && n * Payload * 1.414f < pixels)
                    n *= 2;
            }
            // Coarsen the complete working set until it fits, even for multiple
            // instances. Never evict another required page just to load its peer.
            for (;; n /= 2)
            {
                wanted.clear();
                for (auto &r : regions)
                {
                    int x0 = int(std::floor(r.u * n)), y0 = int(std::floor(r.v * n));
                    int x1 = std::min(x0 + int(n) - 1, int(std::ceil(r.right * n)) - 1);
                    int y1 = std::min(y0 + int(n) - 1, int(std::ceil(r.bottom * n)) - 1);
                    for (int y = y0; y <= std::max(y0, y1) && wanted.size() < Capacity; ++y)
                        for (int x = x0; x <= std::max(x0, x1) && wanted.size() < Capacity; ++x)
                        {
                            unsigned id = base(n) + (unsigned(y) % n) * n + unsigned(x) % n;
                            if (std::find(wanted.begin(), wanted.end(), id) == wanted.end())
                                wanted.push_back(id);
                        }
                    if (wanted.size() >= Capacity)
                        break;
                }
                if (wanted.size() < Capacity)
                    break;
            }
            regions.clear();
            for (auto id : wanted)
            {
                unsigned slot = find(id);
                if (slot != Capacity)
                    slots[slot].last = stamp;
            }
            target = n;
        }
        unsigned target = 1;
        void makeTable(uint8_t *dst, unsigned stride, bool debug) const
        {
            // Overwrite coarser ancestors with finer resident pages. Ignore
            // cached higher LODs when zooming out to avoid undersampling.
            for (unsigned n = 1; n <= target; n *= 2)
            {
                unsigned block = Table / n;
                for (unsigned i = 0; i < used; ++i)
                {
                    unsigned id = slots[i].id;
                    if (id < base(n) || id >= base(2 * n))
                        continue;
                    unsigned x = (id - base(n)) % n * block, y = (id - base(n)) / n * block;
                    for (unsigned j = y; j < y + block; ++j)
                    {
                        auto p = dst + (j * stride + x) * 4;
                        for (unsigned k = 0; k < block; ++k)
                        {
                            *p++ = i % Slots;
                            *p++ = i / Slots;
                            *p++ = n;
                            *p++ = debug;
                        }
                    }
                }
            }
        }

        void flush(RHI::RHIDevice &device, FrameAllocator &frames, RHI::RHICommandBuffer &cmd, Batch &results,
                   bool debug, unsigned &budget, StreamingStats &stats)
        {
            auto previous = slots;
            auto previousUsed = used;
            Bytes upload;
            std::vector<unsigned> writes;
            for (auto &job : results)
            {
                if (job.data != source || !budget || find(job.id) != Capacity ||
                    std::find(wanted.begin(), wanted.end(), job.id) == wanted.end())
                    continue;
                if (job.pixels.empty())
                {
                    GEN_LOG_WARN("[GVT] invalid page %u in %s", job.id, source->path.c_str());
                    bad[job.id] = 1;
                    ++failed;
                    continue;
                }
                unsigned i = used;
                if (i == Capacity)
                {
                    i = unsigned(std::min_element(slots.begin() + 1, slots.end(),
                                                  [](auto &a, auto &b) { return a.last < b.last; }) -
                                 slots.begin());
                }
                else
                    ++used;
                slots[i] = {job.id, stamp};
                writes.push_back(i);
                --budget;
            }
            if (writes.empty() && level == target && borders == debug)
                return;
            upload.resize(TableBytes + PageBytes * writes.size());
            makeTable(upload.data(), Table, debug);
            for (size_t i = 0; i < writes.size(); ++i)
            {
                for (auto &job : results)
                    if (job.data == source && job.id == slots[writes[i]].id)
                        std::memcpy(upload.data() + TableBytes + i * PageBytes, job.pixels.data(), PageBytes);
            }
            RHI::BufferDesc desc;
            desc.usage = uint32_t(RHI::BufferUsageFlagBits::TransferSrc);
            desc.memory_usage = RHI::MemoryUsage::CpuToGpu;
            desc.initial_data = upload.data();
            desc.size = desc.initial_data_size = upload.size();
            desc.name = "vt-page-batch";
            auto buffer = device.createBuffer(desc);
            if (!buffer)
            {
                slots = previous;
                used = previousUsed;
                return;
            }
            RHI::TextureBarrier barrier{atlas, RHI::TextureLayout::ShaderReadOnlyOptimal,
                                        RHI::TextureLayout::TransferDstOptimal};
            cmd.pipelineBarrier(&barrier, 1);
            RHI::BufferImageCopy copy;
            copy.width = copy.height = Table;
            cmd.copyBufferToImage(buffer, atlas, copy);
            for (unsigned i : writes)
            {
                copy.buffer_offset = copy.buffer_offset ? copy.buffer_offset + PageBytes : TableBytes;
                copy.width = copy.height = Tile;
                copy.offset_x = i % Slots * Tile;
                copy.offset_y = Table + i / Slots * Tile;
                cmd.copyBufferToImage(buffer, atlas, copy);
            }
            std::swap(barrier.old_layout, barrier.new_layout);
            cmd.pipelineBarrier(&barrier, 1);
            frames.release(buffer);
            stats.uploaded += writes.size();
            stats.upload_bytes += upload.size();
            evicted += writes.size() - (used - previousUsed);
            borders = debug;
            level = target;
        }
    };

    bool openVirtualTexture(const std::string &path, RHI::RHIDevice &device, GpuTexture &out)
    {
        auto vt = std::make_shared<VirtualTexture>();
        if (!vt->source->open(path))
            return false;
        Bytes root = vt->source->read(0);
        if (root.empty())
            return false;
        vt->bad.resize(vt->source->entries.size());
        RHI::TextureDesc desc;
        desc.width = Slots * Tile;
        desc.height = desc.width + Table;
        desc.usage |= uint32_t(RHI::TextureUsageFlagBits::TransferDst);
        desc.name = path;
        vt->atlas = device.createTexture(desc);
        if (!vt->atlas)
            return false;
        // One synchronous bootstrap upload. No worker or page fault is required
        // for the first draw, including offscreen cameras.
        Bytes initial(Tile * Table * 4);
        vt->makeTable(initial.data(), Tile, false);
        initial.insert(initial.end(), root.begin(), root.end());
        device.writeTexture(vt->atlas, initial.data(), initial.size(), Tile, Tile + Table, 0, 0, 1);
        out.texture = vt->atlas;
        out.width = desc.width;
        out.height = desc.height;
        out.key = path;
        out.pages = vt;
        return true;
    }
    struct VirtualStreamer::Worker
    {
#ifndef __EMSCRIPTEN__
        std::mutex mutex;
        std::condition_variable signal;
        Batch pending, done;
        bool stop = false, busy = false;
        std::thread thread;
        Worker()
            : thread([this] {
                  std::unique_lock lock(mutex);
                  for (;;)
                  {
                      signal.wait(lock, [&] { return stop || !pending.empty(); });
                      if (stop)
                          return;
                      Batch jobs;
                      jobs.swap(pending);
                      lock.unlock();
                      for (auto &j : jobs)
                          j.pixels = j.data->read(j.id);
                      lock.lock();
                      done.swap(jobs);
                      busy = false;
                  }
              })
        {
        }
        ~Worker()
        {
            {
                std::lock_guard lock(mutex);
                stop = true;
            }
            signal.notify_one();
            thread.join();
        }
        bool poll(Batch &out)
        {
            std::lock_guard lock(mutex);
            if (busy)
                return false;
            done.swap(out);
            return true;
        }
        void submit(Batch &jobs)
        {
            std::lock_guard lock(mutex);
            pending.swap(jobs);
            busy = true;
            signal.notify_one();
        }
#endif
        unsigned cursor = 0;
    };
    VirtualStreamer::VirtualStreamer() = default;
    VirtualStreamer::~VirtualStreamer() = default;

    void VirtualStreamer::update(RHI::RHIDevice &device, FrameAllocator &frames, RHI::RHICommandBuffer &cmd,
                                 const CameraState &camera, uint32_t width, uint32_t height,
                                 const std::vector<RenderItem> &opaque, const std::vector<RenderItem> &transparent,
                                 uint32_t budget, bool borders, StreamingStats &stats)
    {
        const auto frustum = Math::Frustum::fromViewProjection(camera.view_projection);
        std::vector<VirtualTexture *> visible;
        for (auto list : {&opaque, &transparent})
            for (auto &it : *list)
            {
                auto vt = it.material ? it.material->virtualBaseColor() : nullptr;
                if (!vt || (it.world_bounds.valid && !frustum.intersectsAABB(it.world_bounds)))
                    continue;
                if (vt->regions.empty())
                    visible.push_back(vt);
                vt->regions.push_back(coverage(it, camera));
            }
        stats = {};
        if (visible.empty())
        {
#ifndef __EMSCRIPTEN__
            Batch discard;
            if (worker_)
                worker_->poll(discard);
#endif
            return;
        }
        if (!worker_)
            worker_ = std::make_unique<Worker>();
        budget = std::min(8u, budget);
        unsigned allowance = budget;
        Batch ready;
        for (auto vt : visible)
            vt->plan(width, height);
        auto request = [&] {
            Batch jobs;
            for (unsigned i = 0; i < visible.size() && jobs.size() < budget; ++i)
            {
                auto vt = visible[(worker_->cursor + i) % visible.size()];
                for (unsigned id : vt->wanted)
                {
                    if (vt->find(id) == Capacity && !vt->bad[id])
                        jobs.push_back({vt->source, id, {}});
                    if (jobs.size() >= budget)
                        break;
                }
            }
            ++worker_->cursor;
            return jobs;
        };
#ifdef __EMSCRIPTEN__
        // The web player mounts the package in MEMFS. Bound synchronous inflation
        // using the same page limit, with no pthread or COOP/COEP dependency.
        ready = request();
        for (auto &j : ready)
            j.pixels = j.data->read(j.id);
#else
        bool idle = worker_->poll(ready);
#endif
        for (auto vt : visible)
        {
            vt->flush(device, frames, cmd, ready, borders, allowance, stats);
            stats.textures++;
            stats.resident += vt->used;
            stats.capacity += Capacity;
            stats.evicted += vt->evicted;
            stats.failed += vt->failed;
            stats.wanted += vt->wanted.size();
            for (auto id : vt->wanted)
                if (vt->find(id) == Capacity && !vt->bad[id])
                    ++stats.pending;
            unsigned mip = 0;
            for (unsigned n = vt->target; n < vt->source->grid; n *= 2)
                ++mip;
            stats.mip = std::max(stats.mip, mip);
        }
#ifndef __EMSCRIPTEN__
        if (idle && stats.pending && budget)
        {
            auto jobs = request();
            if (!jobs.empty())
                worker_->submit(jobs);
        }
#endif
    }
} // namespace Genesis::Render
