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
    append(Procedural::makePlane(14, 14, 1), Math::Mat4::identity(),
               Math::Vec4(0.48f, 0.52f, 0.58f, 1), 0.0f, 0.8f, true);
    append(Procedural::makeBox(1.5f, 1.5f, 1.5f), Math::Mat4::translate(Math::Vec3(-1.5f, 0.75f, 0)),
               Math::Vec4(0.72f, 0.16f, 0.10f, 1), 0.0f, 0.55f);
    append(Procedural::makeSphere(0.9f, 32, 16), Math::Mat4::translate(Math::Vec3(1.0f, 0.9f, 0.25f)),
               Math::Vec4(0.95f, 0.68f, 0.22f, 1), 1.0f, 0.16f);
    append(Procedural::makeSphere(0.65f, 24, 12), Math::Mat4::translate(Math::Vec3(-3.0f, 0.65f, 1.2f)),
               Math::Vec4(0.12f, 0.38f, 0.85f, 1), 0.0f, 0.65f);
    mesh.computeBounds();
    geometry.mesh_index = scene.uploadHybridMesh(mesh, mesh.name);
    return geometry;
}
}
