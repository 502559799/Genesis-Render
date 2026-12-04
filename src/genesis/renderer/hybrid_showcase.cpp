#include "renderer/hybrid_pipeline.hpp"
#include "renderer/render_scene.hpp"
#include "resource/procedural_mesh.hpp"

namespace Genesis::Render {
HybridSceneMesh uploadHybridShowcase(RenderScene &scene)
{
    HybridSceneMesh geometry;
    MeshData mesh;
    mesh.name = "hybrid_shared_scene";
    auto append = [&](const MeshData &part, const Math::Mat4 &transform, Math::Vec4 color,
                      float metallic, float roughness, bool checker = false) {
        geometry.surfaces.push_back({(uint32_t)mesh.indices.size(), (uint32_t)part.indices.size(),
                                     color, metallic, roughness, checker});
        const auto offset = (uint32_t)mesh.vertices.size();
        const auto normal_matrix = transform.normalMatrix();
        for (Vertex v : part.vertices) {
            auto p = transform.transformPoint({v.position[0], v.position[1], v.position[2]});
            auto n = Math::normalize(normal_matrix.transformDirection({v.normal[0], v.normal[1], v.normal[2]}));
            v.position[0] = p.x; v.position[1] = p.y; v.position[2] = p.z;
            v.normal[0] = n.x; v.normal[1] = n.y; v.normal[2] = n.z;
            mesh.vertices.push_back(v);
        }
        for (auto index : part.indices) mesh.indices.push_back(offset + index);
    };
    append(Procedural::makePlane(40, 40, 1), Math::Mat4::identity(),
           {0.32f, 0.34f, 0.38f, 1}, 0.0f, 0.85f);
    append(Procedural::makeSphere(0.72f, 40, 20), Math::Mat4::translate({0, 0.78f, 0}),
           {0.82f, 0.86f, 0.92f, 1}, 1.0f, 0.12f);
    append(Procedural::makeSphere(0.55f, 32, 16), Math::Mat4::translate({-2.0f, 0.58f, 0.7f}),
           {0.92f, 0.32f, 0.12f, 1}, 0.05f, 0.38f);
    append(Procedural::makeSphere(0.48f, 32, 16), Math::Mat4::translate({2.0f, 0.51f, -0.35f}),
           {0.16f, 0.42f, 0.88f, 1}, 0.25f, 0.28f);
    append(Procedural::makeBox(0.9f, 1.4f, 0.9f), Math::Mat4::translate({-1.35f, 0.72f, -1.5f}),
           {0.35f, 0.75f, 0.42f, 1}, 0.0f, 0.62f);
    mesh.computeBounds();
    geometry.mesh_index = scene.uploadHybridMesh(mesh, mesh.name);
    return geometry;
}
}
