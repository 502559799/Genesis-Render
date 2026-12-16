#include "renderer/forward_plus.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Genesis::Render
{
    namespace
    {
        // Analytical projected NDC AABB of a view-space sphere (right-handed, looking down -Z).
        // Uses exact tangent planes (Mara & McGuire) so large or near lights never clip early.
        bool projectViewSphere(const Math::Vec3 &c, float r, const Math::Mat4 &proj,
                               float near_plane, float &min_nx, float &max_nx,
                               float &min_ny, float &max_ny)
        {
            const float z = -c.z; // positive forward depth
            if (z + r < near_plane) return false;

            // If the camera is inside or nearly touching the sphere, cover the whole screen.
            if (z - r <= near_plane || Math::dot(c, c) <= r * r)
            {
                min_nx = -1.0f; max_nx = 1.0f;
                min_ny = -1.0f; max_ny = 1.0f;
                return true;
            }

            const bool ortho = std::abs(proj.m[15] - 1.0f) < 1e-4f && std::abs(proj.m[11]) < 1e-4f;
            if (ortho)
            {
                const float px = std::abs(proj.m[0]);
                const float py = std::abs(proj.m[5]);
                const float cx = c.x * proj.m[0] + proj.m[12];
                const float cy = c.y * proj.m[5] + proj.m[13];
                min_nx = std::clamp(cx - r * px, -1.0f, 1.0f);
                max_nx = std::clamp(cx + r * px, -1.0f, 1.0f);
                min_ny = std::clamp(cy - r * py, -1.0f, 1.0f);
                max_ny = std::clamp(cy + r * py, -1.0f, 1.0f);
                return min_nx <= max_nx && min_ny <= max_ny;
            }

            const float p00 = proj.m[0];
            const float p11 = std::abs(proj.m[5]);
            auto projectAxis = [](float coord, float depth, float radius, float p_scale, float &lo, float &hi) {
                const float d2 = coord * coord + depth * depth - radius * radius;
                if (d2 <= 1e-6f) { lo = -1.0f; hi = 1.0f; return; }
                const float t = std::sqrt(d2);
                const float inv_r2 = 1.0f / (coord * coord + depth * depth);
                // Left and right tangent normals (nx, nz) in view space.
                const float vx_l = (radius * coord + t * depth) * inv_r2;
                const float vz_l = (radius * depth - t * coord) * inv_r2;
                const float vx_r = (-radius * coord + t * depth) * inv_r2;
                const float vz_r = (-radius * depth - t * coord) * inv_r2;
                // Map tangent slope to NDC via projection scale.
                const float a = (vz_l > 1e-5f) ? ((coord - radius * vx_l) / std::max(1e-5f, depth - radius * vz_l) * p_scale) : -1.0f;
                const float b = (vz_r > 1e-5f) ? ((coord + radius * vx_r) / std::max(1e-5f, depth + radius * vz_r) * p_scale) : 1.0f;
                lo = std::clamp(std::min(a, b), -1.0f, 1.0f);
                hi = std::clamp(std::max(a, b), -1.0f, 1.0f);
            };

            // Conservative exact bound via tangent angle: x/z +/- r/sqrt(x^2+z^2-r^2)
            auto axisBound = [](float coord, float depth, float radius, float p_scale, float &lo, float &hi) {
                const float len2 = coord * coord + depth * depth;
                const float d2 = len2 - radius * radius;
                if (d2 <= 1e-6f) { lo = -1.0f; hi = 1.0f; return; }
                const float t = std::sqrt(d2);
                // Tangent points on the circle in the (coord, depth) plane:
                const float cos_a = t / std::sqrt(len2);
                const float sin_a = radius / std::sqrt(len2);
                const float inv_len = 1.0f / std::sqrt(len2);
                const float ux = coord * inv_len;
                const float uz = depth * inv_len;
                const float lx = ux * cos_a - uz * sin_a;
                const float lz = ux * sin_a + uz * cos_a;
                const float rx = ux * cos_a + uz * sin_a;
                const float rz = -ux * sin_a + uz * cos_a;
                const float n_left = (lz > 1e-5f) ? (lx / lz) * p_scale : -1.0f;
                const float n_right = (rz > 1e-5f) ? (rx / rz) * p_scale : 1.0f;
                lo = std::clamp(std::min(n_left, n_right), -1.0f, 1.0f);
                hi = std::clamp(std::max(n_left, n_right), -1.0f, 1.0f);
            };
            (void)projectAxis;
            axisBound(c.x, z, r, p00, min_nx, max_nx);
            axisBound(c.y, z, r, p11, min_ny, max_ny);
            return min_nx <= max_nx && min_ny <= max_ny;
        }
    } // namespace

    void ForwardPlusCuller::cull(const Math::Mat4 &view,
                                 const Math::Mat4 &projection,
                                 float near_plane,
                                 float far_plane,
                                 uint32_t viewport_w,
                                 uint32_t viewport_h,
                                 uint32_t tile_size,
                                 const GpuLight *lights,
                                 uint32_t light_count)
    {
        const uint32_t ts = std::clamp(tile_size, 8u, 64u);
        const uint32_t w = std::max(1u, viewport_w);
        const uint32_t h = std::max(1u, viewport_h);
        const uint32_t tx_count = (w + ts - 1u) / ts;
        const uint32_t ty_count = (h + ts - 1u) / ts;
        const uint32_t total_tiles = tx_count * ty_count;
        const uint32_t stride_bytes = kForwardPlusTexelsPerTile * 4u; // 32 bytes per tile

        stats_ = ForwardPlusStats{};
        stats_.tiles_x = tx_count;
        stats_.tiles_y = ty_count;
        stats_.tile_size = ts;
        stats_.total_lights = std::min(light_count, kMaxLights);

        rgba_.assign((size_t)total_tiles * stride_bytes, 0u);
        if (!lights || stats_.total_lights == 0) return;

        const bool ortho = std::abs(projection.m[15] - 1.0f) < 1e-4f && std::abs(projection.m[11]) < 1e-4f;
        const float p00 = std::max(1e-5f, std::abs(projection.m[0]));
        const float p11 = std::max(1e-5f, std::abs(projection.m[5]));
        const float inv_p00 = 1.0f / p00;
        const float inv_p11 = 1.0f / p11;

        for (uint32_t i = 0; i < stats_.total_lights; ++i)
        {
            const GpuLight &l = lights[i];
            if (l.type_params.w < 0.5f) continue;
            const int type = int(l.type_params.x + 0.5f);
            if (type == 0)
            {
                ++stats_.directional_lights;
                continue;
            }
            ++stats_.local_lights;

            Math::Vec3 pos(l.position_range.x, l.position_range.y, l.position_range.z);
            float radius = l.position_range.w;
            if (radius <= 0.0f) radius = 1000.0f;

            // Tighten bounding sphere for spot lights (cone apex -> cone base).
            if (type == 2 && radius < 900.0f)
            {
                const float cos_outer = std::clamp(l.type_params.z, 0.0f, 0.9999f);
                const Math::Vec3 dir(l.direction_cone.x, l.direction_cone.y, l.direction_cone.z);
                if (cos_outer > 0.7071f)
                {
                    const float sphere_r = radius / (2.0f * cos_outer);
                    pos = pos + dir * sphere_r;
                    radius = sphere_r;
                }
                else
                {
                    const float sin_outer = std::sqrt(std::max(0.0f, 1.0f - cos_outer * cos_outer));
                    pos = pos + dir * (radius * cos_outer);
                    radius = radius * sin_outer;
                }
            }

            const Math::Vec4 v4 = view * Math::Vec4(pos.x, pos.y, pos.z, 1.0f);
            const Math::Vec3 c(v4.x, v4.y, v4.z);
            const float depth = -c.z;
            if (depth + radius < near_plane || depth - radius > far_plane) continue;

            float min_nx = -1.0f, max_nx = 1.0f, min_ny = -1.0f, max_ny = 1.0f;
            if (!projectViewSphere(c, radius, projection, near_plane, min_nx, max_nx, min_ny, max_ny))
                continue;

            // Map NDC [-1,1] (Y up) directly to UV [0,1] tile coordinates (ty=0 at ndc.y=-1),
            // matching `clip.xy / clip.w * 0.5 + 0.5` identically across all 4 RHI backends.
            // Pad by 1px so subpixel TAA jitter (+/-0.5px) never shifts a lit pixel across a tile boundary.
            const float px0 = (min_nx * 0.5f + 0.5f) * float(w) - 1.0f;
            const float px1 = (max_nx * 0.5f + 0.5f) * float(w) + 1.0f;
            const float py0 = (min_ny * 0.5f + 0.5f) * float(h) - 1.0f;
            const float py1 = (max_ny * 0.5f + 0.5f) * float(h) + 1.0f;
            const float pad_nx = 2.0f / float(w);
            const float pad_ny = 2.0f / float(h);

            const uint32_t x0 = (uint32_t)std::clamp(int(std::floor(px0 / float(ts))), 0, int(tx_count) - 1);
            const uint32_t x1 = (uint32_t)std::clamp(int(std::floor(px1 / float(ts))), 0, int(tx_count) - 1);
            const uint32_t y0 = (uint32_t)std::clamp(int(std::floor(py0 / float(ts))), 0, int(ty_count) - 1);
            const uint32_t y1 = (uint32_t)std::clamp(int(std::floor(py1 / float(ts))), 0, int(ty_count) - 1);

            for (uint32_t ty = y0; ty <= y1; ++ty)
            {
                // Exact bottom/top tile frustum planes in view space (perspective, Y up).
                const float ndc_bot = 2.0f * (float(ty * ts) / float(h)) - 1.0f - pad_ny;
                const float ndc_top = 2.0f * (float(std::min(h, (ty + 1u) * ts)) / float(h)) - 1.0f + pad_ny;
                for (uint32_t tx = x0; tx <= x1; ++tx)
                {
                    if (!ortho && depth > radius)
                    {
                        const float ndc_left = 2.0f * (float(tx * ts) / float(w)) - 1.0f - pad_nx;
                        const float ndc_right = 2.0f * (float(std::min(w, (tx + 1u) * ts)) / float(w)) - 1.0f + pad_nx;
                        // Inward-pointing plane normals for the 4 sides of this tile frustum.
                        auto outsidePlane = [&](float nx, float ny, float nz) {
                            const float inv = 1.0f / std::sqrt(nx * nx + ny * ny + nz * nz);
                            return (c.x * nx + c.y * ny + c.z * nz) * inv < -radius;
                        };
                        if (outsidePlane(1.0f, 0.0f, ndc_left * inv_p00)) continue;
                        if (outsidePlane(-1.0f, 0.0f, -ndc_right * inv_p00)) continue;
                        if (outsidePlane(0.0f, 1.0f, ndc_bot * inv_p11)) continue;
                        if (outsidePlane(0.0f, -1.0f, -ndc_top * inv_p11)) continue;
                    }

                    uint8_t *tile_ptr = rgba_.data() + ((size_t)ty * tx_count + tx) * stride_bytes;
                    uint8_t &cnt = tile_ptr[0];
                    if (cnt < kForwardPlusMaxLightsPerTile)
                    {
                        tile_ptr[1u + cnt] = (uint8_t)i;
                        ++cnt;
                        ++stats_.total_assignments;
                        if (cnt > stats_.max_lights_per_tile) stats_.max_lights_per_tile = cnt;
                    }
                }
            }
        }
        stats_.avg_lights_per_tile = total_tiles > 0 ? float(stats_.total_assignments) / float(total_tiles) : 0.0f;
    }

    uint32_t ForwardPlusCuller::tileLightCount(uint32_t tx, uint32_t ty) const
    {
        if (tx >= stats_.tiles_x || ty >= stats_.tiles_y) return 0;
        const size_t off = ((size_t)ty * stats_.tiles_x + tx) * (kForwardPlusTexelsPerTile * 4u);
        return off < rgba_.size() ? rgba_[off] : 0u;
    }

    uint32_t ForwardPlusCuller::tileLightIndex(uint32_t tx, uint32_t ty, uint32_t slot) const
    {
        if (tx >= stats_.tiles_x || ty >= stats_.tiles_y || slot >= kForwardPlusMaxLightsPerTile) return 0;
        const size_t off = ((size_t)ty * stats_.tiles_x + tx) * (kForwardPlusTexelsPerTile * 4u) + 1u + slot;
        return off < rgba_.size() ? rgba_[off] : 0u;
    }
}
