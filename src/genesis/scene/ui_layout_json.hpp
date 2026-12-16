#pragma once

#include "game/ui_layout.hpp"
#include "external/json.hpp"

namespace Genesis::ECS
{
    void from_json(const nlohmann::json &, UILayoutComponent &);
    void from_json(const nlohmann::json &, UIWidgetComponent &);
    void to_json(nlohmann::json &, const UILayoutComponent &);
    void to_json(nlohmann::json &, const UIWidgetComponent &);
}
