#include "renderer/hybrid_pipeline.hpp"
#include "renderer/render_scene.hpp"
#include "resource/procedural_mesh.hpp"

namespace Genesis::Render
{
    HybridSceneMesh uploadHybridShowcase(RenderScene &scene)
    {
        auto mesh = Procedural::makeSphere(1.f, 48, 24);
        HybridSceneMesh geometry;
        geometry.mesh_index = scene.uploadHybridMesh(mesh, "hybrid.studio");
        geometry.surfaces.push_back({0, uint32_t(mesh.indices.size()), {1, 1, 1, 1}, 0, 0.5f});

        // One primitive mesh supplies every surface, including the wide, shallow stage.
        auto place = [&](Math::Vec3 position, Math::Vec3 scale, Math::Vec4 color,
                         float metal, float roughness, bool checker = false)
        {
            geometry.instances.push_back({Math::Mat4::translate(position) * Math::Mat4::scale(scale),
                                          color, metal, roughness, checker ? 1.f : 0.f});
        };
        place({0, -0.55f, 0}, {32, 0.55f, 32}, {0.20f, 0.25f, 0.33f, 1}, 0.12f, 0.78f, true);
        place({0, 0.96f, 0}, {0.96f, 0.96f, 0.96f}, {0.94f, 0.95f, 0.98f, 1}, 0.97f, 0.09f);
        place({-1.80f, 0.68f, 0.16f}, {0.68f, 0.68f, 0.68f}, {0.94f, 0.41f, 0.105f, 1}, 0.78f, 0.24f);
        place({1.65f, 0.62f, -0.50f}, {0.62f, 0.62f, 0.62f}, {0.035f, 0.44f, 0.52f, 1}, 0.25f, 0.33f);
        place({1.15f, 0.32f, 0.85f}, {0.32f, 0.32f, 0.32f}, {0.72f, 0.11f, 0.055f, 1}, 0.04f, 0.58f);
        return geometry;
    }
}
