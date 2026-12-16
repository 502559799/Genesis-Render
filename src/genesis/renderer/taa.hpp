#pragma once

#include "foundation_layer/math/math.hpp"

#include <cstdint>

namespace Genesis::Render
{
    inline float haltonSequence(uint32_t index, uint32_t base)
    {
        float result = 0.0f;
        float f = 1.0f;
        while (index > 0)
        {
            f /= float(base);
            result += f * float(index % base);
            index /= base;
        }
        return result;
    }

    // Subpixel jitter in [-0.5, +0.5] pixels from a 16-sample Halton(2,3) sequence.
    inline Math::Vec2 taaJitterPixels(uint64_t frame_index, uint32_t period = 16)
    {
        const uint32_t idx = uint32_t(frame_index % (period ? period : 16u)) + 1u;
        return Math::Vec2(haltonSequence(idx, 2) - 0.5f, haltonSequence(idx, 3) - 0.5f);
    }

    // Applies subpixel clip-space offset to a projection matrix and outputs the
    // corresponding UV-space jitter offset (used by taa.frag to unjitter the sample).
    inline Math::Mat4 applyProjectionJitter(Math::Mat4 proj, uint64_t frame_index,
                                            uint32_t width, uint32_t height,
                                            Math::Vec2 &out_jitter_uv)
    {
        if (width == 0 || height == 0)
        {
            out_jitter_uv = Math::Vec2(0.0f);
            return proj;
        }
        const Math::Vec2 px = taaJitterPixels(frame_index);
        const float j_ndc_x = (px.x * 2.0f) / float(width);
        const float j_ndc_y = (px.y * 2.0f) / float(height);
        out_jitter_uv = Math::Vec2(j_ndc_x * 0.5f, j_ndc_y * 0.5f);
        if (proj.m[11] < -0.5f)
        {
            // Perspective: clip.w = -view.z, so subtracting from column 2 adds +j_ndc to ndc.xy.
            proj.m[8] -= j_ndc_x;
            proj.m[9] -= j_ndc_y;
        }
        else
        {
            // Orthographic: clip.w = 1, so column 3 shifts ndc.xy directly.
            proj.m[12] += j_ndc_x;
            proj.m[13] += j_ndc_y;
        }
        return proj;
    }
}
