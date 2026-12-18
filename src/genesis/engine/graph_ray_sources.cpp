#include "engine/graph_ray_sources.hpp"
#include "api/ray_tracing_api.hpp"
#include "engine/engine.hpp"
#include "animation/skeleton.hpp"

#include <algorithm>
#include <cmath>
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
            uint64_t pose_revision;
            bool sameMesh(const Surface &b) const { return model == b.model && mesh == b.mesh; }
            bool sameMaterial(const Surface &b) const
            {
                return !std::memcmp(&color, &b.color, sizeof(color)) &&
                       metallic == b.metallic && roughness == b.roughness;
            }
            Render::HybridMaterialRange material(uint32_t start) const
            {
                return {start, uint32_t(model->meshes[mesh].indices.size()),
                        {color.r, color.g, color.b, color.a}, metallic, roughness};
            }
            void writeVertices(Vertex *dst, bool local) const
            {
                const auto &vertices = skin ? skin->vertices : model->meshes[mesh].vertices;
                if (local) { std::copy(vertices.begin(), vertices.end(), dst); return; }
                const auto normal = transform.normalMatrix();
                for (auto v : vertices)
                {
                    const auto p = transform.transformPoint({v.position[0], v.position[1], v.position[2]});
                    const auto n = Math::normalize(normal.transformDirection({v.normal[0], v.normal[1], v.normal[2]}));
                    v.position[0] = p.x; v.position[1] = p.y; v.position[2] = p.z;
                    v.normal[0] = n.x; v.normal[1] = n.y; v.normal[2] = n.z;
                    *dst++ = v;
                }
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
                auto *skeleton = world.getComponent<ECS::SkeletonComponent>(e);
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
                    if (skeleton && skeleton->initialized && skeleton->model == mc.model &&
                        size_t(placed.node_index) < skeleton->global_poses.size())
                    {
                        // Ray scene construction consumes CPU triangles even
                        // when rasterization uses a compute-generated stream.
                        for (auto &output : skeleton->skinned_meshes)
                            if (output.node_index == placed.node_index && output.mesh_index == placed.mesh_index)
                            {
                                Animation::ensureCpuSkin(*skeleton, output);
                                skin = &output;
                                break;
                            }
                        if (!skin || !skin->skinned || skin->vertices.size() != mc.model->meshes[i].vertices.size())
                            skin = nullptr;
                        transform = skin ? root : root * skeleton->global_poses[placed.node_index];
                    }
                    surfaces.push_back({mc.model, placed.mesh_index, transform, mat->base_color,
                                        mat->metallic, mat->roughness, skin, skin ? skeleton->pose_revision : 0});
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

        uint32_t mesh_index = UINT32_MAX;
        bool local = false;

        bool update(const std::vector<Surface> &next)
        {
            if (!pipeline.available() || surfaces.size() != next.size()) return false;
            auto &cpu = *geometry->mesh(mesh_index)->hybrid_cpu_mesh;
            std::vector<Render::HybridPipeline::VertexRange> changed;
            std::vector<Render::HybridMaterialRange> materials;
            uint32_t vertex = 0, index = 0;
            const Math::Mat4 *instance = nullptr;
            for (size_t i = 0; i < next.size(); ++i)
            {
                const auto &s = next[i], &old = surfaces[i];
                if (!s.sameMesh(old)) return false;
                const auto &part = s.model->meshes[s.mesh];
                if (size_t(vertex) + part.vertices.size() > cpu.vertices.size() ||
                    size_t(index) + part.indices.size() > cpu.indices.size()) return false;
                if (!s.sameMaterial(old)) materials.push_back(s.material(index));
                const bool moved = std::memcmp(s.transform.m, old.transform.m, sizeof(s.transform.m)) != 0;
                if (local && moved) instance = &s.transform;
                if ((!local && moved) || s.skin != old.skin || s.pose_revision != old.pose_revision)
                {
                    s.writeVertices(cpu.vertices.data() + vertex, local);
                    changed.push_back({vertex, uint32_t(part.vertices.size())});
                }
                vertex += uint32_t(part.vertices.size());
                index += uint32_t(part.indices.size());
            }
            if (vertex != cpu.vertices.size() || index != cpu.indices.size()) return false;
            if (changed.empty() && materials.empty() && !instance) return true;
            if (!pipeline.updateFrameGeometry(changed, materials, instance)) return false;
            surfaces = next;
            return true;
        }

        bool rebuild(Engine &engine, std::vector<Surface> next, uint32_t w, uint32_t h)
        {
            surfaces = std::move(next);
            if (surfaces.empty()) return false;
            MeshData combined;
            Render::HybridSceneMesh mesh;
            // Hybrid shaders currently address a single BLAS. Keep a single mesh
            // in local space; mixed meshes share a world-space vertex stream.
            const auto &t = surfaces.front().transform;
            local = surfaces.size() == 1 && std::abs(Math::dot(t.xAxis(), Math::cross(t.yAxis(), t.zAxis()))) > 1e-12f;
            if (local) mesh.instances.push_back({t});
            for (const auto &s : surfaces)
            {
                const auto &part = s.model->meshes[s.mesh];
                const uint32_t start = uint32_t(combined.vertices.size());
                mesh.surfaces.push_back(s.material(uint32_t(combined.indices.size())));
                combined.vertices.resize(start + part.vertices.size());
                s.writeVertices(combined.vertices.data() + start, local);
                for (uint32_t index : part.indices) combined.indices.push_back(start + index);
            }
            combined.computeBounds();
            geometry = std::make_unique<Render::RenderScene>(engine.device(), nullptr, nullptr);
            mesh_index = mesh.mesh_index = geometry->uploadHybridMesh(combined, "graph.hybrid");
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
                if (rt.trace(camera, settings))
                {
                    image.color = rt.outputTexture();
                    image.route = RHI::sphereTrace(rt.stats().gpu, engine_.device()->info().probes.compute);
                    image.fallback_reason = rt.stats().fallback_reason;
                }
                else image.error = rt.stats().fallback_reason.empty() ? "RayTracingAPI trace failed" : rt.stats().fallback_reason;
                return image;
            },
            [this](const Render::GraphNode &node, const Render::CameraState &cam, RHI::RHICommandBuffer *cmd, bool inspect) {
                // Slot acquisition fences previous GPU reads of mapped vertex/material data.
                auto &slots = hybrids_[node.id];
                slots.resize(std::max(1u, engine_.device()->info().frames_in_flight));
                auto &state = slots[engine_.device()->currentFrameIndex()];
                auto surfaces = collectSurfaces(engine_);
                Render::GraphSourceImage image;
                if (surfaces.empty())
                {
                    image.route = RHI::selectHybrid(*engine_.device()).feature;
                    image.route.cause = RHI::Cause::SceneInput;
                    image.error = "Hybrid ray query requires a visible indexed mesh";
                    return image;
                }
                // Follow the active scene target (including render scale), independently of
                // dispatch mode and backend. Bound per-slot GBuffer and ray storage on HiDPI.
                const auto &frame = engine_.render().stats();
                constexpr double pixel_budget = 1920.0 * 1080.0;
                const double pixels = double(frame.scene_width) * frame.scene_height;
                const double scale = pixels > pixel_budget ? std::sqrt(pixel_budget / pixels) : 1.0;
                const uint32_t w = std::max(16u, uint32_t(frame.scene_width * scale));
                const uint32_t h = std::max(16u, uint32_t(frame.scene_height * scale));
                if (!state || !state->update(surfaces))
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
                settings.ray_queue = (node.mode & Render::HybridRayQueue) != 0;
                settings.show_ray_tiles = (node.mode & Render::HybridShowTiles) != 0;
                settings.compare_raster = (node.mode & Render::HybridCompareRaster) != 0;
                if (p.available() && p.resize(w,h) && p.record(cmd, cam.position, cam.position + cam.forward,
                    cam.fov_degrees, settings, inspect))
                {
                    image.color = p.outputTexture();
                    image.ray_queue = p.stats().indirect;
                    image.ray_tile_capacity = p.stats().tile_capacity;
                    image.ray_tile_overlay = p.stats().tile_overlay;
                    if (settings.ray_queue && !image.ray_queue)
                        image.fallback_reason = "GPU tile queue unavailable. Full-frame Hybrid trace.";
                    image.route = p.selectedRoute();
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
                else
                {
                    image.route = p.selectedRoute();
                    if (image.route.support != RHI::Support::Unavailable) image.route.cause = RHI::Cause::RuntimeFailure;
                    image.error = p.lastError();
                }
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
            for (auto &slot : it->second)
                if (slot) for (auto *tex : slot->pipeline.previewTextures()) engine_.render().forgetTexture(tex);
            it = hybrids_.erase(it);
        }
    }

    GraphRaySources::~GraphRaySources()
    {
        engine_.render().setRaySources({}, {});
        for (auto &item : hybrids_)
            for (auto &slot : item.second)
                if (slot) for (auto *tex : slot->pipeline.previewTextures()) engine_.render().forgetTexture(tex);
    }
}
