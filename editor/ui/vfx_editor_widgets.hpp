#pragma once

#include "particles/particle_types.hpp"

#include "renderer/material.hpp"

#include <optional>
#include <string>
#include <vector>

namespace Genesis::Editor
{
    class UndoRedoManager;

    class SurfaceFxEditor
    {
    public:
        void draw(const Render::MaterialPtr &mat, UndoRedoManager *undo, float seconds);

    private:
        int fx_key_ = 0;
        bool changed_ = false;
        std::optional<Render::SurfaceFx> copied_fx_, before_fx_;
        std::weak_ptr<Render::Material> editing_fx_;
    };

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
                                           int &selected_index,
                                           int key_limit = 0);

    // Quick picker buttons for built-in procedural VFX textures (builtin:soft/spark/ring/smoke/star).
    bool drawVfxBuiltinTextureBar(const char *id, std::string &texture_path);
} // namespace Genesis::Editor
