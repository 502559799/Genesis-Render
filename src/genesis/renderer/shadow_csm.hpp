#pragma once

#include "foundation_layer/math/math.hpp"

#include <cstdint>

namespace Genesis::Render
{
    struct CameraState;

    static constexpr uint32_t kMaxShadowCascades = 4;

    struct CascadeShadowData
    {
        uint32_t cascade_count = 1;
        Math::Mat4 matrices[kMaxShadowCascades];
        float splits[kMaxShadowCascades] = {20.0f, 40.0f, 60.0f, 80.0f};
        float texel_scales[kMaxShadowCascades] = {1.0f, 1.0f, 1.0f, 1.0f};
        // Pixel viewport inside the shadow atlas (x, y, w, h, top-left origin).
        Math::Vec4 atlas_viewports[kMaxShadowCascades];
    };

    // Practical Split Scheme (PSSM): blends logarithmic and linear splits by lambda in [0,1].
    void computeCascadeSplits(float near_plane, float max_distance, uint32_t cascade_count,
                              float lambda, float out_splits[kMaxShadowCascades]);

    // Builds rotation-invariant, texel-snapped directional shadow matrices fitted to
    // each camera frustum cascade slice, packed into a 2x2 atlas when count > 1.
    CascadeShadowData computeCascadedShadows(const Math::Vec3 &cam_pos,
                                             const Math::Vec3 &cam_forward,
                                             const Math::Vec3 &cam_right,
                                             const Math::Vec3 &cam_up,
                                             float fov_degrees, float aspect,
                                             float near_plane, float far_plane,
                                             bool orthographic, float ortho_size,
                                             const Math::Vec3 &sun_dir,
                                             uint32_t atlas_size,
                                             uint32_t cascade_count,
                                             float max_distance,
                                             float split_lambda,
                                             bool depth_zero_to_one);
}
