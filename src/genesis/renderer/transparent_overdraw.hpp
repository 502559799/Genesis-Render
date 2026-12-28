#pragma once

#include "foundation_layer/math/math.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Genesis::Render
{
    enum class TransparentResolution : uint8_t
    {
        Full = 0,
        Half = 1,
        Auto = 2,
    };

    inline const char *transparentResolutionName(TransparentResolution r)
    {
        switch (r)
        {
        case TransparentResolution::Half: return "half";
        case TransparentResolution::Auto: return "auto";
        case TransparentResolution::Full:
        default: return "full";
        }
    }

    inline TransparentResolution parseTransparentResolution(std::string_view name)
    {
        if (name == "half") return TransparentResolution::Half;
        if (name == "auto") return TransparentResolution::Auto;
        return TransparentResolution::Full;
    }

    // Per-texture conservative non-zero alpha bounding rect and corner chamfer.
    // Expanded by 1.5 texels so bilinear taps near the edge are never clipped.
    struct TextureAlphaHull
    {
        float u0 = 0.0f, v0 = 0.0f, u1 = 1.0f, v1 = 1.0f;
        float chamfer = 0.0f;    // symmetric corner cut inside [u0..u1] x [v0..v1]
        float area_ratio = 1.0f; // rasterized area relative to full unit quad
        float core_alpha = 0.0f; // minimum alpha in inner [0.35..0.65]^2 box

        bool tight() const
        {
            return chamfer > 0.01f || u0 > 0.001f || v0 > 0.001f || u1 < 0.999f || v1 < 0.999f;
        }

        static TextureAlphaHull analyzeRGBA8(const uint8_t *rgba, uint32_t width, uint32_t height)
        {
            TextureAlphaHull h;
            if (!rgba || width < 4 || height < 4) return h;
            uint32_t min_x = width, max_x = 0, min_y = height, max_y = 0;
            bool any = false;
            float min_core = 1.0f;
            bool any_core = false;
            const float inv_w = 1.0f / float(width);
            const float inv_h = 1.0f / float(height);
            for (uint32_t y = 0; y < height; ++y)
            {
                const float v = (float(y) + 0.5f) * inv_h;
                const bool in_core_y = v >= 0.35f && v <= 0.65f;
                for (uint32_t x = 0; x < width; ++x)
                {
                    const uint8_t a = rgba[(size_t(y) * width + x) * 4u + 3u];
                    if (in_core_y)
                    {
                        const float u = (float(x) + 0.5f) * inv_w;
                        if (u >= 0.35f && u <= 0.65f)
                        {
                            any_core = true;
                            min_core = std::min(min_core, float(a) / 255.0f);
                        }
                    }
                    if (a == 0) continue;
                    any = true;
                    if (x < min_x) min_x = x;
                    if (x > max_x) max_x = x;
                    if (y < min_y) min_y = y;
                    if (y > max_y) max_y = y;
                }
            }
            h.core_alpha = any_core ? min_core : 0.0f;
            if (!any) return h;

            // Pad by 1.5 texels past every non-zero texel centre for bilinear safety.
            h.u0 = std::clamp((float(min_x) - 1.0f) * inv_w, 0.0f, 1.0f);
            h.v0 = std::clamp((float(min_y) - 1.0f) * inv_h, 0.0f, 1.0f);
            h.u1 = std::clamp((float(max_x) + 2.0f) * inv_w, 0.0f, 1.0f);
            h.v1 = std::clamp((float(max_y) + 2.0f) * inv_h, 0.0f, 1.0f);
            const float du = std::max(1e-4f, h.u1 - h.u0);
            const float dv = std::max(1e-4f, h.v1 - h.v0);

            float c = 0.48f;
            for (uint32_t y = min_y; y <= max_y && c > 0.0f; ++y)
            {
                const float t0 = std::clamp(((float(y) - 1.0f) * inv_h - h.v0) / dv, 0.0f, 1.0f);
                const float t1 = std::clamp(((float(y) + 2.0f) * inv_h - h.v0) / dv, 0.0f, 1.0f);
                for (uint32_t x = min_x; x <= max_x; ++x)
                {
                    if (rgba[(size_t(y) * width + x) * 4u + 3u] == 0) continue;
                    const float s0 = std::clamp(((float(x) - 1.0f) * inv_w - h.u0) / du, 0.0f, 1.0f);
                    const float s1 = std::clamp(((float(x) + 2.0f) * inv_w - h.u0) / du, 0.0f, 1.0f);
                    c = std::min(c, s0 + t0);
                    c = std::min(c, (1.0f - s1) + t0);
                    c = std::min(c, s0 + (1.0f - t1));
                    c = std::min(c, (1.0f - s1) + (1.0f - t1));
                    if (c <= 0.0f) { c = 0.0f; break; }
                }
            }
            h.chamfer = c >= 0.04f ? std::min(c, 0.48f) : 0.0f;
            h.area_ratio = std::clamp(du * dv * (1.0f - 2.0f * h.chamfer * h.chamfer), 0.05f, 1.0f);
            return h;
        }
    };

    enum class TransparentKind : uint8_t
    {
        Mesh = 0,
        Particle = 1,
        MeshParticle = 2,
        Trail = 3,
        Sprite = 4,
    };

    inline const char *transparentKindName(TransparentKind k)
    {
        switch (k)
        {
        case TransparentKind::Particle: return "Particle";
        case TransparentKind::MeshParticle: return "MeshParticle";
        case TransparentKind::Trail: return "Trail";
        case TransparentKind::Sprite: return "Sprite";
        case TransparentKind::Mesh:
        default: return "Mesh";
        }
    }

    struct OverdrawContributor
    {
        uint32_t entity_id = 0;
        std::string name;
        TransparentKind kind = TransparentKind::Mesh;
        uint32_t instances = 0;
        float raw_fill_ratio = 0.0f;
        float fill_ratio = 0.0f;
        uint32_t max_layers = 0;
        bool additive = false;
        bool depth_fade = false;
        bool distortion = false;
        bool half_res = false;
    };

    struct TransparentOverdrawStats
    {
        uint32_t transparent_draws = 0;
        uint32_t transparent_entries = 0;
        uint32_t culled_occluded = 0;
        uint32_t culled_subpixel = 0;
        uint32_t culled_near_size = 0;
        uint32_t culled_budget = 0;
        uint32_t culled_frustum = 0;
        uint32_t depth_pass_splits = 0;
        uint32_t additive_merged = 0;
        uint32_t tight_cutout_particles = 0;
        uint32_t half_res_particles = 0;
        uint32_t half_res_passes = 0;
        bool half_res_active = false;
        bool heatmap_active = false;
        float raw_fill_ratio = 0.0f;
        float effective_fill_ratio = 0.0f;
        float particle_fill_ratio = 0.0f;
        uint32_t max_layers = 0;
        float hot_tiles_pct = 0.0f;
        std::vector<OverdrawContributor> top_contributors;
    };

    // Lightweight zero-readback screen-tile overdraw analyzer and front-to-back
    // conservative transmittance / layer-budget grid.
    class ScreenOverdrawAnalyzer
    {
    public:
        static constexpr uint32_t kCols = 64;
        static constexpr uint32_t kRows = 36;
        static constexpr uint32_t kTiles = kCols * kRows;
        static constexpr uint32_t kMaxContributors = 8;

        struct ScreenRect
        {
            float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f; // normalized [0, 1] viewport coords
            bool valid = false;
            float areaRatio() const { return valid ? std::max(0.0f, x1 - x0) * std::max(0.0f, y1 - y0) : 0.0f; }
            float heightFrac() const { return valid ? std::max(0.0f, y1 - y0) : 0.0f; }
            float maxDimPx(uint32_t w, uint32_t h) const
            {
                if (!valid) return 0.0f;
                return std::max((x1 - x0) * float(w), (y1 - y0) * float(h));
            }
        };

        // Conservative 8x8 screen-grid occupancy bitmask for exact non-overlapping batch coalescing.
        static uint64_t screenMask(const ScreenRect &r)
        {
            if (!r.valid) return ~0ull;
            const uint32_t x0 = std::min(7u, uint32_t(std::max(0.0f, r.x0) * 8.0f));
            const uint32_t y0 = std::min(7u, uint32_t(std::max(0.0f, r.y0) * 8.0f));
            const uint32_t x1 = std::min(7u, uint32_t(std::max(0.0f, r.x1 * 8.0f - 1e-4f)));
            const uint32_t y1 = std::min(7u, uint32_t(std::max(0.0f, r.y1 * 8.0f - 1e-4f)));
            const uint64_t row = ((1ull << (x1 - x0 + 1u)) - 1ull) << x0;
            uint64_t mask = 0;
            for (uint32_t y = y0; y <= y1; ++y) mask |= (row << (y * 8u));
            return mask ? mask : ~0ull;
        }

        void reset(uint32_t width, uint32_t height)
        {
            width_ = std::max(1u, width);
            height_ = std::max(1u, height);
            raw_layers_.fill(0);
            eff_cost_.fill(0.0f);
            transmittance_.fill(1.0f);
            budget_layers_.fill(0);
            contributors_.clear();
            contributor_map_.clear();
            total_raw_fill_ = 0.0f;
            total_eff_fill_ = 0.0f;
            particle_raw_fill_ = 0.0f;
        }

        static ScreenRect projectAABB(const Math::Mat4 &vp, const Math::AABB &aabb)
        {
            ScreenRect r;
            if (!aabb.valid) return r;
            const Math::Vec3 &mn = aabb.minPoint;
            const Math::Vec3 &mx = aabb.maxPoint;
            float nx0 = 1.0f, ny0 = 1.0f, nx1 = 0.0f, ny1 = 0.0f;
            bool any_front = false, any_behind = false;
            for (int i = 0; i < 8; ++i)
            {
                const Math::Vec4 p((i & 1) ? mx.x : mn.x, (i & 2) ? mx.y : mn.y, (i & 4) ? mx.z : mn.z, 1.0f);
                const Math::Vec4 c = vp * p;
                if (c.w <= 1e-4f)
                {
                    any_behind = true;
                    continue;
                }
                any_front = true;
                const float u = (c.x / c.w) * 0.5f + 0.5f;
                const float v = (c.y / c.w) * 0.5f + 0.5f;
                nx0 = std::min(nx0, u);
                ny0 = std::min(ny0, v);
                nx1 = std::max(nx1, u);
                ny1 = std::max(ny1, v);
            }
            if (!any_front) return r;
            if (any_behind)
            {
                // Straddling the near plane covers up to the clipped viewport boundary.
                nx0 = std::min(nx0, 0.0f);
                ny0 = std::min(ny0, 0.0f);
                nx1 = std::max(nx1, 1.0f);
                ny1 = std::max(ny1, 1.0f);
            }
            r.x0 = std::clamp(nx0, 0.0f, 1.0f);
            r.y0 = std::clamp(ny0, 0.0f, 1.0f);
            r.x1 = std::clamp(nx1, 0.0f, 1.0f);
            r.y1 = std::clamp(ny1, 0.0f, 1.0f);
            r.valid = r.x1 > r.x0 && r.y1 > r.y0;
            return r;
        }

        static ScreenRect projectBillboard(const Math::Mat4 &vp, const Math::Vec3 &right, const Math::Vec3 &up,
                                           const Math::Vec3 &center, float half_extent)
        {
            ScreenRect r;
            if (half_extent <= 0.0f) return r;
            const Math::Vec4 cc = vp * Math::Vec4(center, 1.0f);
            if (cc.w <= 1e-4f) return r;
            const Math::Vec3 dr = right * half_extent;
            const Math::Vec3 du = up * half_extent;
            const Math::Vec3 pts[4] = {center - dr - du, center + dr - du, center + dr + du, center - dr + du};
            float nx0 = 1.0f, ny0 = 1.0f, nx1 = 0.0f, ny1 = 0.0f;
            bool any_front = false, any_behind = false;
            for (const auto &pt : pts)
            {
                const Math::Vec4 c = vp * Math::Vec4(pt, 1.0f);
                if (c.w <= 1e-4f) { any_behind = true; continue; }
                any_front = true;
                const float u = (c.x / c.w) * 0.5f + 0.5f;
                const float v = (c.y / c.w) * 0.5f + 0.5f;
                nx0 = std::min(nx0, u);
                ny0 = std::min(ny0, v);
                nx1 = std::max(nx1, u);
                ny1 = std::max(ny1, v);
            }
            if (!any_front) return r;
            if (any_behind)
            {
                nx0 = 0.0f; ny0 = 0.0f; nx1 = 1.0f; ny1 = 1.0f;
            }
            r.x0 = std::clamp(nx0, 0.0f, 1.0f);
            r.y0 = std::clamp(ny0, 0.0f, 1.0f);
            r.x1 = std::clamp(nx1, 0.0f, 1.0f);
            r.y1 = std::clamp(ny1, 0.0f, 1.0f);
            r.valid = r.x1 > r.x0 && r.y1 > r.y0;
            return r;
        }

        void tileRange(const ScreenRect &rect, uint32_t &tx0, uint32_t &ty0, uint32_t &tx1, uint32_t &ty1) const
        {
            tx0 = std::min(kCols - 1u, uint32_t(rect.x0 * float(kCols)));
            ty0 = std::min(kRows - 1u, uint32_t(rect.y0 * float(kRows)));
            tx1 = std::min(kCols - 1u, uint32_t(std::max(0.0f, rect.x1 * float(kCols) - 1e-4f)));
            ty1 = std::min(kRows - 1u, uint32_t(std::max(0.0f, rect.y1 * float(kRows) - 1e-4f)));
        }

        // Conservative: only culled when EVERY tile touched by the rect is already below threshold.
        bool occludedByTransmittance(const ScreenRect &rect, float threshold = 0.02f) const
        {
            if (!rect.valid) return true;
            // Inset by 22% per side so faint outer feathering does not prevent culling a hidden puff.
            const float ix = 0.22f * (rect.x1 - rect.x0);
            const float iy = 0.22f * (rect.y1 - rect.y0);
            ScreenRect inner{rect.x0 + ix, rect.y0 + iy, rect.x1 - ix, rect.y1 - iy, true};
            if (inner.x1 <= inner.x0 || inner.y1 <= inner.y0) inner = rect;
            uint32_t tx0, ty0, tx1, ty1;
            tileRange(inner, tx0, ty0, tx1, ty1);
            for (uint32_t y = ty0; y <= ty1; ++y)
                for (uint32_t x = tx0; x <= tx1; ++x)
                    if (transmittance_[y * kCols + x] > threshold) return false;
            return true;
        }

        // Conservative: only culled when EVERY tile touched by the rect already reached budget.
        bool exceedsLayerBudget(const ScreenRect &rect, uint32_t budget) const
        {
            if (!rect.valid || budget == 0) return false;
            uint32_t tx0, ty0, tx1, ty1;
            tileRange(rect, tx0, ty0, tx1, ty1);
            for (uint32_t y = ty0; y <= ty1; ++y)
                for (uint32_t x = tx0; x <= tx1; ++x)
                    if (budget_layers_[y * kCols + x] < budget) return false;
            return true;
        }

        // Update front-to-back culling state. Transmittance only darkens tiles strictly inside
        // the particle's conservative inner core so soft edges never falsely occlude behind items.
        void markFrontToBack(const ScreenRect &rect, float core_opacity, bool count_budget)
        {
            if (!rect.valid) return;
            if (count_budget)
            {
                uint32_t tx0, ty0, tx1, ty1;
                tileRange(rect, tx0, ty0, tx1, ty1);
                for (uint32_t y = ty0; y <= ty1; ++y)
                    for (uint32_t x = tx0; x <= tx1; ++x)
                    {
                        auto &v = budget_layers_[y * kCols + x];
                        if (v < UINT16_MAX) ++v;
                    }
            }
            if (core_opacity <= 0.01f) return;
            const float cx = 0.5f * (rect.x0 + rect.x1);
            const float cy = 0.5f * (rect.y0 + rect.y1);
            const float hx = 0.28f * (rect.x1 - rect.x0);
            const float hy = 0.28f * (rect.y1 - rect.y0);
            const float ix0 = cx - hx, ix1 = cx + hx, iy0 = cy - hy, iy1 = cy + hy;
            // Only darken tiles whose centres lie completely inside the conservative inner core.
            const int c0 = std::max(0, int(std::ceil(ix0 * float(kCols) - 0.5f)));
            const int c1 = std::min(int(kCols) - 1, int(std::floor(ix1 * float(kCols) - 0.5f)));
            const int r0 = std::max(0, int(std::ceil(iy0 * float(kRows) - 0.5f)));
            const int r1 = std::min(int(kRows) - 1, int(std::floor(iy1 * float(kRows) - 0.5f)));
            if (c0 > c1 || r0 > r1) return;
            const float keep = std::clamp(1.0f - core_opacity, 0.0f, 1.0f);
            for (int y = r0; y <= r1; ++y)
                for (int x = c0; x <= c1; ++x)
                    transmittance_[size_t(y) * kCols + size_t(x)] *= keep;
        }

        void addRawFill(float area_ratio, bool is_particle)
        {
            total_raw_fill_ += area_ratio;
            if (is_particle) particle_raw_fill_ += area_ratio;
        }

        void addSubmitted(const ScreenRect &rect, float area_scale, float res_scale, uint32_t layer_count,
                          uint32_t entity_id, const char *name, TransparentKind kind,
                          bool additive, bool depth_fade, bool distortion, bool half_res)
        {
            if (!rect.valid || layer_count == 0) return;
            const float raw = rect.areaRatio() * float(layer_count);
            const float eff = raw * area_scale * res_scale;
            total_eff_fill_ += eff;

            uint32_t tx0, ty0, tx1, ty1;
            tileRange(rect, tx0, ty0, tx1, ty1);
            const float cost_inc = float(layer_count) * area_scale * res_scale;
            uint32_t local_peak = 0;
            for (uint32_t y = ty0; y <= ty1; ++y)
            {
                for (uint32_t x = tx0; x <= tx1; ++x)
                {
                    const size_t idx = size_t(y) * kCols + size_t(x);
                    const uint32_t next_raw = std::min<uint32_t>(UINT16_MAX, uint32_t(raw_layers_[idx]) + layer_count);
                    raw_layers_[idx] = uint16_t(next_raw);
                    eff_cost_[idx] += cost_inc;
                    if (next_raw > local_peak) local_peak = next_raw;
                }
            }

            const uint64_t ckey = (uint64_t(entity_id) << 8) | uint64_t(kind);
            auto it = contributor_map_.find(ckey);
            if (it == contributor_map_.end())
            {
                it = contributor_map_.emplace(ckey, contributors_.size()).first;
                OverdrawContributor c;
                c.entity_id = entity_id;
                c.name = (name && *name) ? name : "Transparent";
                c.kind = kind;
                c.additive = additive;
                c.depth_fade = depth_fade;
                c.distortion = distortion;
                c.half_res = half_res;
                contributors_.push_back(std::move(c));
            }
            auto &c = contributors_[it->second];
            c.instances += layer_count;
            c.raw_fill_ratio += raw;
            c.fill_ratio += eff;
            c.max_layers = std::max(c.max_layers, local_peak);
            c.half_res |= half_res;
            c.depth_fade |= depth_fade;
            c.distortion |= distortion;
        }

        void finalize(TransparentOverdrawStats &out) const
        {
            out.raw_fill_ratio = total_raw_fill_;
            out.effective_fill_ratio = total_eff_fill_;
            out.particle_fill_ratio = particle_raw_fill_;
            uint32_t peak = 0;
            uint32_t hot = 0;
            for (size_t i = 0; i < kTiles; ++i)
            {
                if (raw_layers_[i] > peak) peak = raw_layers_[i];
                if (eff_cost_[i] > 4.0f) ++hot;
            }
            out.max_layers = peak;
            out.hot_tiles_pct = (100.0f * float(hot)) / float(kTiles);
            out.top_contributors = contributors_;
            std::sort(out.top_contributors.begin(), out.top_contributors.end(),
                      [](const OverdrawContributor &a, const OverdrawContributor &b)
                      {
                          if (a.fill_ratio != b.fill_ratio) return a.fill_ratio > b.fill_ratio;
                          return a.raw_fill_ratio > b.raw_fill_ratio;
                      });
            if (out.top_contributors.size() > kMaxContributors)
                out.top_contributors.resize(kMaxContributors);
        }

        uint32_t width() const { return width_; }
        uint32_t height() const { return height_; }

    private:
        uint32_t width_ = 1, height_ = 1;
        std::array<uint16_t, kTiles> raw_layers_{};
        std::array<float, kTiles> eff_cost_{};
        std::array<float, kTiles> transmittance_{};
        std::array<uint16_t, kTiles> budget_layers_{};
        std::vector<OverdrawContributor> contributors_;
        std::unordered_map<uint64_t, size_t> contributor_map_;
        float total_raw_fill_ = 0.0f;
        float total_eff_fill_ = 0.0f;
        float particle_raw_fill_ = 0.0f;
    };
} // namespace Genesis::Render
