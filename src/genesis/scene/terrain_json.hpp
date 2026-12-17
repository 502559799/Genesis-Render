#pragma once

#include "game/terrain.hpp"
#include "external/json.hpp"
#include <stdexcept>

namespace Genesis::ECS
{
    inline void to_json(nlohmann::json &j, const Terrain3DComponent &t)
    {
        j = {{"enabled",t.enabled},{"seed",t.seed},{"radius",t.radius},{"budget",t.budget},
             {"density",t.density},{"amplitude",t.amplitude},{"vegetation",t.vegetation},{"collision",t.collision}};
    }

    inline void from_json(const nlohmann::json &j, Terrain3DComponent &out)
    {
        if (!j.is_object()) throw std::invalid_argument("terrain3d requires an object");
        Terrain3DComponent t;
        auto number = [&](const char *key, double fallback, double lo, double hi, bool integer = true) {
            if (!j.contains(key)) return fallback;
            const auto &v = j.at(key);
            if (v.is_number() && (!integer || v.is_number_integer()))
            {
                double value = v.get<double>();
                if (value >= lo && value <= hi) return value;
            }
            throw std::invalid_argument(std::string("invalid terrain3d.") + key);
        };
        t.enabled = j.value("enabled", t.enabled);
        t.collision = j.value("collision", t.collision);
        t.vegetation = j.value("vegetation", t.vegetation);
        t.seed = int(number("seed", t.seed, 0, 1000000));
        t.radius = int(number("radius", t.radius, 1, 4));
        t.budget = int(number("budget", t.budget, 1, 12));
        t.density = int(number("density", t.density, 0, 64));
        t.amplitude = float(number("amplitude", t.amplitude, 0, 16, false));
        out = std::move(t);
    }
}
