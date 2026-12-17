#pragma once

#include "animation/skeleton.hpp"
#include "json.hpp"

namespace Genesis::Scene
{
    // Only authoring inputs are serialized. Poses, GPU resources and the
    // current LOD phase belong to one playback instance.
    inline nlohmann::json skeletonSettings(const ECS::SkeletonComponent &s)
    {
        const auto &ik = s.ik;
        return {{"gpu_skinning", s.gpu_skinning}, {"animation_lod", s.animation_lod},
                {"lod_near", s.lod_near}, {"lod_far", s.lod_far},
                {"ik", {{"enabled", ik.enabled}, {"tip", ik.tip}, {"weight", ik.weight},
                        {"target", {ik.target.x, ik.target.y, ik.target.z}},
                        {"pole", {ik.pole.x, ik.pole.y, ik.pole.z}}}}};
    }

    inline void applySkeletonSettings(ECS::SkeletonComponent &s, const nlohmann::json &j)
    {
        if (!j.is_object()) return;
        auto number = [](const nlohmann::json &obj, const char *key, float fallback) {
            if (!obj.contains(key) || !obj[key].is_number()) return fallback;
            float v = obj[key].get<float>();
            return std::isfinite(v) ? v : fallback;
        };
        auto flag = [](const nlohmann::json &obj, const char *key) {
            return obj.contains(key) && obj[key].is_boolean() && obj[key].get<bool>();
        };
        s.gpu_skinning = flag(j, "gpu_skinning");
        s.animation_lod = flag(j, "animation_lod");
        s.lod_near = std::max(.01f, number(j, "lod_near", 12.f));
        s.lod_far = std::max(s.lod_near, number(j, "lod_far", 30.f));
        s.ik = {};
        if (!j.contains("ik") || !j["ik"].is_object()) return;
        const auto &ik = j["ik"];
        s.ik.enabled = flag(ik, "enabled");
        auto tip = number(ik, "tip", -1);
        if (tip >= 0 && tip < 2147483648.f && std::floor(tip) == tip) s.ik.tip = int32_t(tip);
        s.ik.weight = std::clamp(number(ik, "weight", 1), 0.f, 1.f);
        auto point = [&](const char *key, Math::Vec3 &p) {
            if (!ik.contains(key)) return;
            const auto &a = ik[key];
            if (!a.is_array() || a.size() != 3 || !a[0].is_number() || !a[1].is_number() || !a[2].is_number()) return;
            Math::Vec3 v(a[0].get<float>(), a[1].get<float>(), a[2].get<float>());
            if (std::isfinite(Math::length(v))) p = v;
        };
        point("target", s.ik.target);
        point("pole", s.ik.pole);
    }
}
