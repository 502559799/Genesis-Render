#pragma once

#include "rhi/rhi_desc.hpp"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace Genesis::RHI
{
    // Keep device-local assets, readback buffers and ray build inputs on
    // their original memory path, even when initial data forces mapping.
    inline bool isStreamingUpload(const BufferDesc &desc)
    {
        constexpr auto ray = uint32_t(BufferUsageFlagBits::AccelerationStructureInput) |
                             uint32_t(BufferUsageFlagBits::AccelerationStructureStorage) |
                             uint32_t(BufferUsageFlagBits::ShaderBindingTable);
        return desc.memory_usage == MemoryUsage::CpuToGpu && !(desc.usage & ray);
    }

    inline bool canBatchFrameUpload(const BufferDesc &desc)
    {
        constexpr auto ring = uint32_t(BufferUsageFlagBits::Uniform) | uint32_t(BufferUsageFlagBits::Vertex) |
                              uint32_t(BufferUsageFlagBits::Index);
        constexpr auto allowed = ring | uint32_t(BufferUsageFlagBits::TransferDst);
        return desc.frame_upload && isStreamingUpload(desc) && (desc.usage & ring) && !(desc.usage & ~allowed);
    }

    // Only for linear, CPU-owned frame regions. Gaps are alignment padding
    // in the same frame slot. VMA handles the final atom alignment.
    class PendingFrameWrites
    {
    public:
        struct Range
        {
            void *allocation;
            uint64_t begin, end;
        };

        void add(void *allocation, uint64_t offset, uint64_t size)
        {
            if (!allocation || !size) return;
            for (auto &range : ranges_)
            {
                if (range.allocation != allocation) continue;
                range.begin = std::min(range.begin, offset);
                range.end = std::max(range.end, offset + size);
                return;
            }
            ranges_.push_back({allocation, offset, offset + size});
        }

        void discard(void *allocation)
        {
            auto it = std::find_if(ranges_.begin(), ranges_.end(),
                                   [allocation](const Range &r) { return r.allocation == allocation; });
            if (it != ranges_.end()) ranges_.erase(it);
        }

        const std::vector<Range> &ranges() const { return ranges_; }
        void clear() { ranges_.clear(); }

    private:
        std::vector<Range> ranges_;
    };
}
