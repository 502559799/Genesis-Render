#pragma once

#include "foundation_layer/math/math.hpp"
#include "renderer/render_ubo.hpp"

#include <cstdint>
#include <vector>

namespace Genesis::Render
{
    static constexpr uint32_t kForwardPlusTexelsPerTile = 8; // 8 RGBA8 texels = 32 bytes (count + 31 light indices)
    static constexpr uint32_t kForwardPlusMaxLightsPerTile = 31;

    struct ForwardPlusStats
    {
        uint32_t tiles_x = 0;
        uint32_t tiles_y = 0;
        uint32_t tile_size = 16;
        uint32_t total_lights = 0;
        uint32_t directional_lights = 0;
        uint32_t local_lights = 0;
        uint32_t max_lights_per_tile = 0;
        uint32_t total_assignments = 0;
        float avg_lights_per_tile = 0.0f;
    };

    // CPU tiled frustum-sphere light culler producing a compact RGBA8 light grid
    // texture consumed identically by OpenGL 4.1, Vulkan, Metal, and WebGPU.
    class ForwardPlusCuller
    {
    public:
        void cull(const Math::Mat4 &view,
                  const Math::Mat4 &projection,
                  float near_plane,
                  float far_plane,
                  uint32_t viewport_w,
                  uint32_t viewport_h,
                  uint32_t tile_size,
                  const GpuLight *lights,
                  uint32_t light_count);

        uint32_t gridTextureWidth() const { return stats_.tiles_x * kForwardPlusTexelsPerTile; }
        uint32_t gridTextureHeight() const { return stats_.tiles_y; }
        const std::vector<uint8_t> &rgbaData() const { return rgba_; }
        const ForwardPlusStats &stats() const { return stats_; }

        uint32_t tileLightCount(uint32_t tx, uint32_t ty) const;
        uint32_t tileLightIndex(uint32_t tx, uint32_t ty, uint32_t slot) const;

    private:
        ForwardPlusStats stats_;
        std::vector<uint8_t> rgba_;
    };
}
