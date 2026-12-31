#pragma once

#include "ecs/components.hpp"
#include "external/json.hpp"
#include <cmath>
#include <stdexcept>

namespace Genesis::ECS
{
    // The scene and undo snapshots share the same authored fields. The editor
    // recomputes tree_visible after restoring a hierarchy.
    inline void to_json(nlohmann::json &j, const GaussianSplatComponent &s)
    {
        j = {{"path", s.source_path}, {"visible", s.visible}, {"size_scale", s.size_scale},
             {"opacity_scale", s.opacity_scale}, {"max_screen_radius", s.max_screen_radius},
             {"max_splats", s.max_splats}, {"lod_distance", s.lod_distance}, {"sort", s.sort}, {"colored", s.colored},
             {"anisotropic", s.anisotropic}, {"evaluate_sh", s.evaluate_sh},
             {"depth_test", s.depth_test}, {"srgb_to_linear", s.srgb_to_linear},
             {"eps2d", s.eps2d}, {"near_plane", s.near_plane}, {"alpha_cutoff", s.alpha_cutoff},
             {"max_alpha", s.max_alpha}, {"tint", {s.tint.r, s.tint.g, s.tint.b, s.tint.a}}};
        if (s.large_splat_sigma != 3.33f) j["large_splat_sigma"] = s.large_splat_sigma;
    }

    inline void from_json(const nlohmann::json &j, GaussianSplatComponent &out)
    {
        if (!j.is_object()) throw std::invalid_argument("gaussian_splat requires an object");
        GaussianSplatComponent s;
        auto number = [&](const char *key, float fallback, float lo, double hi) {
            if (!j.contains(key)) return fallback;
            const auto &v = j.at(key);
            if (v.is_number() && v.get<double>() >= lo && v.get<double>() <= hi) return v.get<float>();
            throw std::invalid_argument(std::string("invalid gaussian_splat.") + key);
        };
        s.source_path = j.value(j.contains("path") ? "path" : "source_path", std::string());
        s.visible = j.value("visible", s.visible);
        s.size_scale = number("size_scale", s.size_scale, 0.f, 1e6f);
        s.opacity_scale = number("opacity_scale", s.opacity_scale, 0.f, 1e6f);
        s.max_screen_radius = number("max_screen_radius", s.max_screen_radius, 0.f, 1e6f);
        if (j.contains("max_splats"))
        {
            const auto &limit = j.at("max_splats");
            if (!limit.is_number_integer() || limit < 0 || limit > UINT32_MAX)
                throw std::invalid_argument("invalid gaussian_splat.max_splats");
            s.max_splats = limit.get<uint32_t>();
        }
        s.lod_distance = number("lod_distance", s.lod_distance, 0.f, 1e6f);
        s.large_splat_sigma = number("large_splat_sigma", s.large_splat_sigma, 1.5f, 3.33);
        s.sort = j.value("sort", s.sort);
        s.colored = j.value("colored", s.colored);
        s.anisotropic = j.value("anisotropic", s.anisotropic);
        s.evaluate_sh = j.value("evaluate_sh", s.evaluate_sh);
        s.depth_test = j.value("depth_test", s.depth_test);
        s.srgb_to_linear = j.value("srgb_to_linear", s.srgb_to_linear);
        s.eps2d = number("eps2d", s.eps2d, 0.f, 1e6f);
        s.near_plane = number("near_plane", s.near_plane, 0.f, 1e6f);
        s.alpha_cutoff = number("alpha_cutoff", s.alpha_cutoff, 0.f, 1.f);
        s.max_alpha = number("max_alpha", s.max_alpha, 0.f, 1.f);
        if (j.contains("tint"))
        {
            const auto &t = j.at("tint");
            if (!t.is_array() || (t.size() != 3 && t.size() != 4))
                throw std::invalid_argument("gaussian_splat.tint requires RGB or RGBA");
            for (const auto &v : t)
                if (!v.is_number() || !std::isfinite(v.get<float>()))
                    throw std::invalid_argument("invalid gaussian_splat.tint");
            s.tint = Math::Color(t[0].get<float>(), t[1].get<float>(), t[2].get<float>(),
                                 t.size() == 4 ? t[3].get<float>() : 1.f);
        }
        out = std::move(s);
    }
}
