#pragma once

#include "renderer/material.hpp"
#include "external/json.hpp"
#include <algorithm>
#include <cmath>

namespace Genesis::Scene
{
    // Shared by scene IO and Editor snapshots. Keep the values when switching
    // shading modes, without adding fields to untouched legacy materials.
    inline void writeSurfaceFx(nlohmann::json &j, const Render::SurfaceFx &fx)
    {
        const Render::SurfaceFx defaults;
        if (fx.layer) j["fx_layer"] = true;
        if (fx.strength != defaults.strength) j["fx_strength"] = fx.strength;
        if (fx.duration != defaults.duration) j["fx_duration"] = fx.duration;
        if (fx.loop) j["fx_loop"] = true;
        for (const auto &k : fx.curve) j["fx_curve"].push_back({k.time, k.value});
        if (fx.distortion != defaults.distortion) j["distortion"] = fx.distortion;
        if (fx.dissolve != defaults.dissolve) j["dissolve"] = fx.dissolve;
        if (fx.edge_width != defaults.edge_width) j["edge_width"] = fx.edge_width;
        if (fx.fresnel != defaults.fresnel) j["fresnel"] = fx.fresnel;
        if (fx.fresnel_power != defaults.fresnel_power) j["fresnel_power"] = fx.fresnel_power;
        if (fx.depth_fade != defaults.depth_fade) j["depth_fade"] = fx.depth_fade;
        if (fx.noise_scale != defaults.noise_scale) j["noise_scale"] = fx.noise_scale;
        if (fx.flow_speed != defaults.flow_speed) j["flow_speed"] = fx.flow_speed;
        const auto &c = fx.edge_color;
        if (c.r != defaults.edge_color.r || c.g != defaults.edge_color.g || c.b != defaults.edge_color.b)
            j["edge_color"] = {c.r, c.g, c.b};
    }

    inline Render::SurfaceFx readSurfaceFx(const nlohmann::json &j)
    {
        Render::SurfaceFx fx;
        auto read = [&](const char *name, float &out, float lo, float hi) {
            auto it = j.find(name);
            if (it == j.end() || !it->is_number()) return;
            const float value = it->get<float>();
            if (std::isfinite(value)) out = std::clamp(value, lo, hi);
        };
        fx.layer = j.contains("fx_layer") && j["fx_layer"] == true;
        fx.loop = j.contains("fx_loop") && j["fx_loop"] == true;
        read("fx_strength", fx.strength, 0.f, 1.f);
        read("fx_duration", fx.duration, 0.01f, 30.f);
        auto curve = j.find("fx_curve");
        if (curve != j.end() && curve->is_array())
        {
            for (const auto &key : *curve)
            {
                if (fx.curve.size() == fx.max_keys) break;
                if (!key.is_array() || key.size() != 2 || !key[0].is_number() || !key[1].is_number()) continue;
                float t = key[0].get<float>(), v = key[1].get<float>();
                if (!std::isfinite(t) || !std::isfinite(v)) continue;
                t = std::clamp(t, 0.f, 1.f);
                v = std::clamp(v, 0.f, 1.f);
                auto it = std::lower_bound(fx.curve.begin(), fx.curve.end(), t,
                                           [](auto k, float time) { return k.time < time; });
                if (it != fx.curve.end() && it->time == t) it->value = v;
                else fx.curve.insert(it, {t, v});
            }
        }
        read("distortion", fx.distortion, 0.f, 0.25f);
        read("dissolve", fx.dissolve, 0.f, 1.f);
        read("edge_width", fx.edge_width, 0.f, 0.5f);
        read("fresnel", fx.fresnel, 0.f, 16.f);
        read("fresnel_power", fx.fresnel_power, 0.1f, 16.f);
        read("depth_fade", fx.depth_fade, 0.f, 100.f);
        read("noise_scale", fx.noise_scale, 0.1f, 64.f);
        read("flow_speed", fx.flow_speed, -8.f, 8.f);
        auto c = j.find("edge_color");
        if (c != j.end() && c->is_array() && c->size() >= 3 &&
            (*c)[0].is_number() && (*c)[1].is_number() && (*c)[2].is_number())
            fx.edge_color = {std::clamp((*c)[0].get<float>(), 0.f, 16.f),
                             std::clamp((*c)[1].get<float>(), 0.f, 16.f),
                             std::clamp((*c)[2].get<float>(), 0.f, 16.f), 1.f};
        return fx;
    }
}
