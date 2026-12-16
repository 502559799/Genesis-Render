#include "renderer/shadow_csm.hpp"

#include <algorithm>
#include <cmath>

namespace Genesis::Render
{
    void computeCascadeSplits(float near_plane, float max_distance, uint32_t cascade_count,
                              float lambda, float out_splits[kMaxShadowCascades])
    {
        const uint32_t count = std::clamp(cascade_count, 1u, kMaxShadowCascades);
        const float n = std::max(0.05f, near_plane);
        const float f = std::max(n + 1.0f, max_distance);
        const float l = std::clamp(lambda, 0.0f, 1.0f);

        for (uint32_t i = 0; i < count; ++i)
        {
            const float p = float(i + 1) / float(count);
            const float log_split = n * std::pow(f / n, p);
            const float uni_split = n + (f - n) * p;
            out_splits[i] = l * log_split + (1.0f - l) * uni_split;
        }
        for (uint32_t i = count; i < kMaxShadowCascades; ++i)
            out_splits[i] = f;
    }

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
                                             bool depth_zero_to_one)
    {
        CascadeShadowData data;
        const uint32_t count = std::clamp(cascade_count, 1u, kMaxShadowCascades);
        data.cascade_count = count;

        const float eff_near = std::max(0.05f, near_plane);
        const float eff_far = std::max(eff_near + 2.0f, std::min(far_plane, max_distance));
        computeCascadeSplits(eff_near, eff_far, count, split_lambda, data.splits);

        Math::Vec3 dir = sun_dir;
        if (Math::lengthSquared(dir) < 1e-8f) dir = Math::Vec3(0.0f, -1.0f, 0.0f);
        dir = Math::normalize(dir);
        const Math::Vec3 up = std::abs(dir.y) > 0.95f ? Math::Vec3(0.0f, 0.0f, 1.0f) : Math::Vec3(0.0f, 1.0f, 0.0f);

        const float eff_aspect = std::max(0.1f, aspect);
        const float tan_half_fov = std::tan(Math::toRadians(std::clamp(fov_degrees, 5.0f, 150.0f)) * 0.5f);
        const uint32_t tile_size = (count > 1) ? std::max(128u, atlas_size / 2u) : std::max(128u, atlas_size);

        float base_radius = 0.0f;
        float prev_split = eff_near;
        for (uint32_t c = 0; c < count; ++c)
        {
            const float cur_split = data.splits[c];
            Math::Vec3 corners[8];
            auto sliceCorners = [&](float dist, Math::Vec3 *dst) {
                const float hh = orthographic ? std::max(0.5f, ortho_size) : dist * tan_half_fov;
                const float hw = hh * eff_aspect;
                const Math::Vec3 center = cam_pos + cam_forward * dist;
                dst[0] = center - cam_right * hw - cam_up * hh;
                dst[1] = center + cam_right * hw - cam_up * hh;
                dst[2] = center + cam_right * hw + cam_up * hh;
                dst[3] = center - cam_right * hw + cam_up * hh;
            };
            sliceCorners(prev_split, corners);
            sliceCorners(cur_split, corners + 4);
            prev_split = cur_split;

            // Rotation-invariant bounding sphere keeps cascade texel size constant when turning.
            Math::Vec3 center(0.0f);
            for (int i = 0; i < 8; ++i) center += corners[i];
            center = center * (1.0f / 8.0f);

            float radius = 1.0f;
            for (int i = 0; i < 8; ++i)
                radius = std::max(radius, Math::length(corners[i] - center));
            // Quantize radius slightly to eliminate float jitter across frames.
            radius = std::ceil(radius * 16.0f) / 16.0f;
            if (c == 0) base_radius = std::max(radius, 1e-3f);
            data.texel_scales[c] = std::max(1.0f, radius / base_radius);

            // Pull eye backwards against light rays so occluders behind the slice still cast shadows.
            const float pull_back = std::max(45.0f, radius * 2.5f);
            const Math::Vec3 eye = center - dir * pull_back;
            Math::Mat4 light_view = Math::Mat4::lookAt(eye, center, up);
            const float z_far = pull_back + radius * 2.0f + 20.0f;
            Math::Mat4 light_proj = Math::Mat4::ortho(-radius, radius, -radius, radius, 0.5f, z_far, depth_zero_to_one);
            Math::Mat4 vp = light_proj * light_view;

            // Texel snapping: align projected world origin to exact shadow-map texel increments.
            const Math::Vec4 origin_clip = vp * Math::Vec4(0.0f, 0.0f, 0.0f, 1.0f);
            const float half_tile = float(tile_size) * 0.5f;
            const float sx = origin_clip.x * half_tile;
            const float sy = origin_clip.y * half_tile;
            const float snap_x = (std::round(sx) - sx) / half_tile;
            const float snap_y = (std::round(sy) - sy) / half_tile;
            light_proj.m[12] += snap_x;
            light_proj.m[13] += snap_y;

            data.matrices[c] = light_proj * light_view;
            if (count == 1)
                data.atlas_viewports[c] = Math::Vec4(0.0f, 0.0f, float(atlas_size), float(atlas_size));
            else
                data.atlas_viewports[c] = Math::Vec4(float((c & 1u) * tile_size), float(((c >> 1u) & 1u) * tile_size),
                                                     float(tile_size), float(tile_size));
        }
        for (uint32_t c = count; c < kMaxShadowCascades; ++c)
        {
            data.matrices[c] = data.matrices[count - 1];
            data.texel_scales[c] = data.texel_scales[count - 1];
            data.atlas_viewports[c] = data.atlas_viewports[count - 1];
        }
        return data;
    }
}
