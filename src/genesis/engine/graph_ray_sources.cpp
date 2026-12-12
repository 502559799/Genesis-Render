#include "engine/graph_ray_sources.hpp"
#include "api/ray_tracing_api.hpp"
#include "engine/engine.hpp"
#include "animation/skeleton.hpp"

#include <algorithm>
#include <cstring>

namespace Genesis
{
    namespace
    {
        struct Surface
        {
            std::shared_ptr<ModelData> model;
            int mesh;
            Math::Mat4 transform;
            Math::Color color;
            float metallic, roughness;
            const ECS::SkinnedMeshData *skin;
            bool operator==(const Surface &b) const
            {
                return !skin && !b.skin && model == b.model && mesh == b.mesh &&
                       !std::memcmp(transform.m, b.transform.m, sizeof(transform.m)) &&
                       !std::memcmp(&color, &b.color, sizeof(color)) &&
                       metallic == b.metallic && roughness == b.roughness;
            }
        };

        std::vector<Surface> collectSurfaces(Engine &engine)
        {
            std::vector<Surface> surfaces;
            auto &world = engine.world();
            auto &renderer = engine.render();
            world.each<ECS::MeshComponent>([&](ECS::Entity e, const ECS::MeshComponent &mc) {
                const auto *binding = renderer.binding(e);
                if (!mc.visible || !mc.model || !binding) return;
                const auto *tc = world.getComponent<ECS::TransformComponent>(e);
                const auto root = tc ? tc->world_matrix : Math::Mat4::identity();
                const auto *skeleton = world.getComponent<ECS::SkeletonComponent>(e);
                for (const auto &placed : mc.model->flattenedNodes())
                {
                    const size_t i = size_t(placed.mesh_index);
                    if (i >= mc.model->meshes.size() || i >= binding->mesh_indices.size()) continue;
                    if (!mc.mesh_indices.empty() && std::find(mc.mesh_indices.begin(), mc.mesh_indices.end(),
                            placed.mesh_index) == mc.mesh_indices.end()) continue;
                    if (mc.model->meshes[i].indices.empty()) continue;
                    auto *gpu = renderer.scene().mesh(binding->mesh_indices[i]);
                    if (!gpu) continue;
                    int material = gpu->material_index;
                    if (i < binding->material_overrides.size() && binding->material_overrides[i] >= 0)
                        material = binding->material_overrides[i];
                    if (i < mc.material_overrides.size() && mc.material_overrides[i] >= 0)
                        material = mc.material_overrides[i];
                    auto *mat = renderer.scene().material(material);
                    if (!mat) mat = renderer.scene().defaultMaterial();
                    auto transform = root * placed.transform;
                    const ECS::SkinnedMeshData *skin = nullptr;
                    if (skeleton && skeleton->initialized && size_t(placed.node_index) < skeleton->global_poses.size())
                    {
                        skin = skeleton->findMesh(placed.node_index, placed.mesh_index);
                        if (!skin || !skin->skinned || skin->vertices.size() != mc.model->meshes[i].vertices.size())
                            skin = nullptr;
                        transform = skin ? root : root * skeleton->global_poses[placed.node_index];
                    }
                    surfaces.push_back({mc.model, placed.mesh_index, transform, mat->base_color,
                                        mat->metallic, mat->roughness, skin});
                }
            });
            return surfaces;
        }
    }

    struct GraphRaySources::HybridState
    {
        std::vector<Surface> surfaces;
        std::unique_ptr<Render::RenderScene> geometry;
        Render::HybridPipeline pipeline;

        bool rebuild(Engine &engine, std::vector<Surface> next, uint32_t w, uint32_t h)
        {
            surfaces = std::move(next);
            if (surfaces.empty()) return false;
            MeshData combined;
            Render::HybridSceneMesh mesh;
            for (const auto &s : surfaces)
            {
                const auto &part = s.model->meshes[s.mesh];
                const auto &vertices = s.skin ? s.skin->vertices : part.vertices;
                const auto normal = s.transform.normalMatrix();
                const uint32_t start = uint32_t(combined.vertices.size());
                mesh.surfaces.push_back({uint32_t(combined.indices.size()), uint32_t(part.indices.size()),
                    {s.color.r,s.color.g,s.color.b,s.color.a}, s.metallic, s.roughness});
                for (auto v : vertices)
                {
                    const auto p = s.transform.transformPoint({v.position[0], v.position[1], v.position[2]});
                    const auto n = Math::normalize(normal.transformDirection({v.normal[0], v.normal[1], v.normal[2]}));
                    v.position[0] = p.x; v.position[1] = p.y; v.position[2] = p.z;
                    v.normal[0] = n.x; v.normal[1] = n.y; v.normal[2] = n.z;
                    combined.vertices.push_back(v);
                }
                for (uint32_t index : part.indices) combined.indices.push_back(start + index);
            }
            combined.computeBounds();
            geometry = std::make_unique<Render::RenderScene>(engine.device(), nullptr, nullptr);
            mesh.mesh_index = geometry->uploadHybridMesh(combined, "graph.hybrid");
            return pipeline.initialize(engine.device(), w, h, geometry.get(), &mesh);
        }
    };

    GraphRaySources::GraphRaySources(Engine &engine) : engine_(engine)
    {
        engine.render().setRaySources(
            [this](const Render::GraphNode &, const Render::CameraState &cam, RHI::RHICommandBuffer *, bool) {
                API::RTSettings settings;
                settings.height = std::max(16u, uint32_t(settings.width / std::max(0.1f, cam.aspect)));
                API::RTCamera camera{cam.position, cam.forward, cam.right, cam.up, cam.fov_degrees, cam.aspect};
                auto &rt = engine_.rayTracing();
                Render::GraphSourceImage image;
                image.row0_top = true;
                if (rt.trace(camera, settings)) image.color = rt.outputTexture();
                else image.error = "RayTracingAPI trace failed";
                return image;
            },
            [this](const Render::GraphNode &node, const Render::CameraState &cam, RHI::RHICommandBuffer *cmd, bool inspect) {
                auto &state = hybrids_[node.id];
                auto surfaces = collectSurfaces(engine_);
                Render::GraphSourceImage image;
                if (surfaces.empty()) { image.error = "Hybrid ray query requires a visible indexed mesh"; return image; }
                const uint32_t w = 384, h = std::clamp(uint32_t(w / std::max(0.1f, cam.aspect)), 16u, 1536u);
                if (!state || state->surfaces != surfaces)
                {
                    if (state) for (auto *tex : state->pipeline.previewTextures()) engine_.render().forgetTexture(tex);
                    state = std::make_unique<HybridState>();
                    state->rebuild(engine_, std::move(surfaces), w, h);
                }
                auto &p = state->pipeline;
                if (p.stats().width != w || p.stats().height != h)
                    for (auto *tex : p.previewTextures()) engine_.render().forgetTexture(tex);
                Render::HybridRenderSettings settings;
                settings.shadows = node.params.x > 0;
                settings.ambient_occlusion = node.params.y > 0;
                settings.ao_radius = std::max(0.f, node.params.y);
                settings.reflections = node.params.z > 0;
                settings.reflection_strength = std::clamp(node.params.z, 0.f, 1.f);
                settings.denoise = node.params.w > 0;
                settings.diffuse_gi = (node.mode & Render::HybridDiffuseGI) != 0;
                settings.compare_raster = (node.mode & Render::HybridCompareRaster) != 0;
                if (p.available() && p.resize(w,h) && p.record(cmd, cam.position, cam.position + cam.forward,
                    cam.fov_degrees, settings, inspect))
                {
                    image.color = p.outputTexture();
                    if (inspect)
                    {
                        for (auto *tex : p.previewTextures())
                        {
                            const auto display = tex == p.gbufferNormal() ? Render::PassDisplay::Normal :
                                tex == p.gbufferPosition() ? Render::PassDisplay::Position : Render::PassDisplay::Color;
                            if (tex) image.passes.push_back({tex, display});
                        }
                    }
                }
                else image.error = p.lastError();
                return image;
            });
    }

    void GraphRaySources::releaseUnused()
    {
        const auto &render = engine_.render();
        for (auto it = hybrids_.begin(); it != hybrids_.end();)
        {
            const auto *node = render.pipelineGraph().findNode(it->first);
            if (render.settings().use_pipeline_graph && render.settings().pipeline_mode != Render::PipelineMode::Custom &&
                node && node->kind == Render::GraphNodeKind::HybridTrace && node->enabled)
            { ++it; continue; }
            for (auto *tex : it->second->pipeline.previewTextures()) engine_.render().forgetTexture(tex);
            it = hybrids_.erase(it);
        }
    }

    GraphRaySources::~GraphRaySources()
    {
        engine_.render().setRaySources({}, {});
        for (auto &item : hybrids_)
            for (auto *tex : item.second->pipeline.previewTextures()) engine_.render().forgetTexture(tex);
    }
}
