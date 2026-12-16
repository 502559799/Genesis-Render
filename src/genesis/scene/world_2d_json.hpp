#pragma once

#include "game/world_2d.hpp"
#include "external/json.hpp"

namespace Genesis::ECS
{
    void from_json(const nlohmann::json &, TileMapComponent &);
    void from_json(const nlohmann::json &, Camera2DComponent &);
    void from_json(const nlohmann::json &, Body2DComponent &);
    void to_json(nlohmann::json &, const TileMapComponent &);
    void to_json(nlohmann::json &, const Camera2DComponent &);
    void to_json(nlohmann::json &, const Body2DComponent &);
}
