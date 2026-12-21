#pragma once

#include "particles/particle_types.hpp"

#include <string>
#include <vector>

namespace Genesis::Editor
{
    struct VfxWidgetEditResult
    {
        bool changed = false;
        bool started = false;
        bool finished = false;
    };

    // Interactive checkerboard RGBA gradient bar with draggable stop handles and presets.
    VfxWidgetEditResult drawVfxColorGradientEditor(const char *id,
                                                   std::vector<ECS::ParticleGradientStop> &stops,
                                                   int &selected_index);

    // Interactive 2D curve canvas with draggable keyframe handles, double-click insert and presets.
    VfxWidgetEditResult drawVfxCurveEditor(const char *id,
                                           const char *label,
                                           std::vector<ECS::ParticleSizeStop> &stops,
                                           float min_val,
                                           float max_val,
                                           int &selected_index);

    // Quick picker buttons for built-in procedural VFX textures (builtin:soft/spark/ring/smoke/star).
    bool drawVfxBuiltinTextureBar(const char *id, std::string &texture_path);
} // namespace Genesis::Editor
