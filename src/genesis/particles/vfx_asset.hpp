#pragma once

#include "particles/particle_system.hpp"

#include <string>
#include <vector>

namespace Genesis::Particles
{
    struct VfxInstantiateResult
    {
        bool ok = false;
        ECS::Entity root = ECS::nullEntity();
        std::vector<ECS::Entity> entities;
        std::string error;
    };

    enum class VfxTemplate : uint32_t
    {
        ExplosionCombo = 0,
        CampfireCombo,
        SkillNovaCombo,
        CometTrailCombo,
        HitImpactCombo,
    };

    constexpr uint32_t kVfxTemplateCount = 5;
    const char *vfxTemplateName(VfxTemplate tpl);
    bool parseVfxTemplate(const std::string &name, VfxTemplate &out);

    // Serializes an entity (and any descendant emitters/trails) as a reusable .vfx.json asset.
    std::string saveVfxToText(const ECS::World &world, ECS::Entity root,
                              const std::string &asset_root,
                              const std::string &vfx_name = "", int indent = 2);
    bool saveVfxToFile(const ECS::World &world, ECS::Entity root,
                       const std::string &vfx_path, const std::string &asset_root,
                       const std::string &vfx_name = "", std::string *error = nullptr);

    // Instantiates a .vfx.json (multi-layer vfx_version=1 or legacy single-emitter version=1)
    // into the world with unique names and remapped sibling sub-emitter targets.
    VfxInstantiateResult instantiateVfxFromText(ECS::World &world, const std::string &json_text,
                                                const std::string &source_rel_path,
                                                const std::string &asset_root,
                                                ECS::Entity parent = ECS::nullEntity(),
                                                const std::string &instance_name = "",
                                                const Math::Vec3 *override_position = nullptr);
    VfxInstantiateResult instantiateVfxFromFile(ECS::World &world, const std::string &vfx_path,
                                                const std::string &asset_root,
                                                ECS::Entity parent = ECS::nullEntity(),
                                                const std::string &instance_name = "",
                                                const Math::Vec3 *override_position = nullptr);

    // Spawns a ready-to-use multi-layer VFX hierarchy (particles + sub-emitters + trails).
    VfxInstantiateResult instantiateVfxTemplate(ECS::World &world, VfxTemplate tpl,
                                                ECS::Entity parent = ECS::nullEntity(),
                                                const std::string &instance_name = "",
                                                const Math::Vec3 &position = Math::Vec3(0.0f));
} // namespace Genesis::Particles
