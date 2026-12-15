#pragma once

#include "engine/engine.hpp"
#include "json.hpp"

namespace Genesis::Editor
{
    nlohmann::json rhiReport(Engine &engine, const std::vector<RHI::Feature> &matrix);
}
