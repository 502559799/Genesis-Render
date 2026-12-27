#include "test_framework.hpp"
#include "test_gpu_utils.hpp"
#include "animation/animation_system.hpp"
#include "animation/skeleton.hpp"
#include "resource/gltf_compression.hpp"
#include "scene/scene_loader.hpp"
#include "external/cgltf/cgltf.h"
#include "external/meshoptimizer/meshoptimizer.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>

using namespace Genesis;

namespace
{
    // UV grid coordinates survive Draco's reordering and 14-bit quantization.
    int gridIndex(const Vertex &v)
    {
        return int(std::lround(v.uv0[0] * 72)) + 73 * int(std::lround(v.uv0[1] * 32)) - 1;
    }

    std::vector<std::array<int, 3>> triangles(const MeshData &mesh)
    {
        std::vector<std::array<int, 3>> result;
        for (size_t i = 2; i < mesh.indices.size(); i += 3)
        {
            std::array<int, 3> face{};
            for (int k = 0; k < 3; ++k) face[k] = gridIndex(mesh.vertices.at(mesh.indices[i - 2 + k]));
            std::rotate(face.begin(), std::min_element(face.begin(), face.end()), face.end());
            result.push_back(face);
        }
        std::sort(result.begin(), result.end());
        return result;
    }
}

TEST(m13, compressed_geometry_and_interleaved_weight_tracks)
{
    auto ref = ResourceIO::loadGltfModel(gpu_test::assetPath("models/iris_raw.glb"));
    CHECK(ref && ref->meshes.size() == 1);
    if (!ref || ref->meshes.size() != 1) return;
    for (std::string codec : {"raw", "draco", "meshopt"})
    {
        auto model = ResourceIO::loadGltfModel(gpu_test::assetPath("models/iris_" + codec + ".glb"));
        CHECK_MSG(model && model->needsPose() && model->meshes.size() == 1, codec.c_str());
        if (!model || model->meshes.size() != 1) continue;
        const auto &mesh = model->meshes[0];
        CHECK_EQ(mesh.vertices.size(), 2407u);
        CHECK_EQ(mesh.indices.size(), 13392u);
        CHECK(triangles(mesh) == triangles(ref->meshes[0]));
        CHECK_EQ(mesh.morph_targets.size(), 2u);
        CHECK_EQ(model->animations.size(), 3u);
        CHECK(model->nodes.at(0).morph_weights == std::vector<float>({0.f, 0.f}));
        if (mesh.morph_targets.size() != 2 || model->animations.size() != 3) continue;
        CHECK(mesh.morph_targets[0].name == "Twist" && mesh.morph_targets[1].name == "Petals");
        float max_delta = 0;
        for (size_t clip = 0; clip < 3; ++clip)
        {
            const auto &anim = *model->animations[clip];
            CHECK_EQ(anim.tracks.size(), 2u);
            const auto pose = anim.sample(.5f);
            auto weight = pose.findProperty(0, "weights[0]");
            CHECK(weight && std::holds_alternative<float>(*weight));
            if (weight && std::holds_alternative<float>(*weight))
                CHECK_NEAR(std::get<float>(*weight), clip == 0 ? .15625f : clip == 1 ? 0.f : .25f, 1e-6);
            auto end = anim.sample(4.f);
            const auto *petals = end.findProperty(0, "weights[1]");
            CHECK(petals && std::holds_alternative<float>(*petals));
            if (petals && std::holds_alternative<float>(*petals)) CHECK_NEAR(std::get<float>(*petals), 1.f, 1e-6);
        }
        for (const auto &weights : {std::vector<float>{0,0}, std::vector<float>{.3f,.7f}, std::vector<float>{1,0}})
        {
            std::vector<Vertex> original, decoded;
            Math::AABB box;
            ref->meshes[0].morphVertices(weights, original, box);
            mesh.morphVertices(weights, decoded, box);
            for (const Vertex &v : decoded)
            {
                const auto &base = original.at(size_t(gridIndex(v)));
                max_delta = std::max(max_delta, Math::length(Math::Vec3(v.position) - Math::Vec3(base.position)));
            }
        }
        std::printf("[m13] %s max position error %.8f\n", codec.c_str(), max_delta);
        CHECK(max_delta < (codec == "draco" ? .0001f : 1e-7f));
        const auto &m = model->materials.at(0);
        CHECK_EQ(model->images.size(), 5u); // Base, surface, sheen, coat normal, anisotropy. No packing inputs.
        CHECK(m.surface_map.valid && m.sheen_map.valid && m.coat_normal.valid && m.anisotropy_map.valid);
        CHECK(m.sheen_map.srgb && !m.surface_map.srgb && !m.anisotropy_map.srgb);
        CHECK_NEAR(m.coat_normal_scale, .42f, 1e-6);
        CHECK_NEAR(m.sheen_color.r, .65f, 1e-6);
        CHECK(m.surface_map.embedded != nullptr);
        if (!m.surface_map.embedded) continue;
        CHECK_EQ(m.surface_map.embedded->pixels.at(2), 255u);
        CHECK_EQ(m.surface_map.embedded->pixels.at(3), 255u);
    }
}

TEST(m13, sparse_default_weights_morph_before_skin_and_instance_isolation)
{
    // A sparse position target with no base buffer view, and a second
    // instance that overrides the mesh's default .5 weight.
    namespace fs = std::filesystem;
    auto path = fs::temp_directory_path() / ("iris" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".gltf");
    std::ofstream(path) << R"({
        "asset":{"version":"2.0"},
        "buffers":[{"byteLength":16,"uri":"data:application/octet-stream;base64,AQAAAAAAAEAAAAAAAAAAAA=="}],
        "bufferViews":[{"buffer":0,"byteLength":1},{"buffer":0,"byteOffset":4,"byteLength":12}],
        "accessors":[{"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[0,0,0]},
            {"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[2,0,0],
             "sparse":{"count":1,"indices":{"bufferView":0,"componentType":5121},"values":{"bufferView":1}}}],
        "meshes":[{"weights":[0.5],"primitives":[{"attributes":{"POSITION":0},"targets":[{"POSITION":1}]}]}],
        "nodes":[{"mesh":0},{"mesh":0,"weights":[1],"translation":[3,0,0]}],"scenes":[{"nodes":[0,1]}],"scene":0
    })";
    auto model = ResourceIO::loadGltfModel(path.string());
    fs::remove(path);
    CHECK(model && model->needsPose() && model->animations.empty());
    if (!model) return;
    model->computeBounds();
    CHECK_NEAR(model->bounds.maxPoint.x, 5.f, 1e-5);
    ECS::World world;
    auto entity = world.createEntity("morph");
    ECS::MeshComponent component;
    component.model = model;
    world.addComponent<ECS::MeshComponent>(entity, component);
    CHECK(Animation::SkeletonSystem::initializeSkeleton(world, entity));
    auto *s = world.getComponent<ECS::SkeletonComponent>(entity);
    if (!s) return;
    Animation::SkeletonSystem system;
    system.update(world, 0);
    const auto *a = s->findMesh(0, 0);
    const auto *b = s->findMesh(1, 0);
    CHECK(a && b);
    if (!a || !b) return;
    CHECK_NEAR(a->vertices.at(1).position[0], 1.f, 1e-6);
    CHECK_NEAR(b->vertices.at(1).position[0], 2.f, 1e-6);
    CHECK_NEAR(b->vertices.at(2).position[0], 0.f, 1e-6);
    CHECK_NEAR(model->meshes[0].vertices[1].position[0], 0.f, 1e-6);
    const auto revision = s->pose_revision;
    system.update(world, 0);
    CHECK_EQ(s->pose_revision, revision);
    // A scale distinguishes morph-before-skin from applying the delta after skin.
    auto stream = *a;
    stream.skinned = true;
    stream.cpu_revision = 0;
    stream.palette = {Math::Mat4::scale(Math::Vec3(3.f))};
    model->meshes[0].has_skin = true;
    Animation::ensureCpuSkin(*s, stream);
    CHECK_NEAR(stream.vertices.at(1).position[0], 3.f, 1e-6);
}

TEST(m13, meshopt_v0_fallback_buffer_and_bad_ranges)
{
    const float pos[9] = {0,0,0,1,0,0,0,1,0};
    std::vector<unsigned char> bytes(meshopt_encodeVertexBufferBound(3, 12));
    const size_t len = meshopt_encodeVertexBufferLevel(bytes.data(), bytes.size(), pos, 3, 12, 2, 0);
    CHECK(len > 0);
    cgltf_data data{};
    cgltf_buffer compressed{}, stub{};
    cgltf_buffer_view view{};
    data.memory.alloc_func = [](void *, cgltf_size n) { return std::malloc(n); };
    data.buffer_views = &view;
    data.buffer_views_count = 1;
    compressed.size = len;
    compressed.data = bytes.data();
    stub.size = view.size = sizeof(pos);
    view.buffer = &stub;
    view.has_meshopt_compression = 1;
    auto &m = view.meshopt_compression;
    m.buffer = &compressed;
    m.mode = cgltf_meshopt_compression_mode_attributes;
    m.count = 3;
    m.stride = 12;
    m.size = len;
    m.offset = size_t(-1);
    CHECK(!ResourceIO::prepareGltfBuffers(data));
    m.offset = 0;
    m.stride = 0;
    CHECK(!ResourceIO::prepareGltfBuffers(data));
    m.stride = 12;
    CHECK(ResourceIO::prepareGltfBuffers(data));
    CHECK(view.data && !std::memcmp(view.data, pos, sizeof(pos)));
    std::free(view.data);
}

TEST_GPU(m13, animated_import_seek_pause_material_maps_and_transmission)
{
    gpu_test::TestEngine te;
    if (!te.init(480,270,false,true)) return;
    auto loaded = Scene::loadFromFile(te.engine, gpu_test::assetPath("scenes/gltf_import_lab.scene.json"), GENESIS_ASSET_DIR);
    CHECK_MSG(loaded.ok, loaded.error.c_str());
    if (!loaded.ok) return;
    auto &world = te.engine.world();
    const auto entity = world.findEntity("02 / Draco");
    auto *s = world.getComponent<ECS::SkeletonComponent>(entity);
    auto *player = te.engine.animation().player(world, entity);
    CHECK(s && player);
    if (!s || !player) return;
    world.each<ECS::AnimationPlayerComponent>([](ECS::Entity, auto &p){ p.player.pause(); p.player.seek(0.f); });
    gpu_test::Image start, twist, other;
    CHECK(te.capture(start));
    CHECK(start.averageLuminance() > .05f);
    player->seek(2.f);
    CHECK(te.capture(twist));
    CHECK(twist.meanAbsDifference(start) > .006f);
    auto *stream = s->findMesh(0, 0);
    CHECK(stream && stream->hasMorph());
    if (!stream || !stream->hasMorph()) return;
    CHECK_NEAR(stream->morph_weights[0], 1.f, 1e-5);
    auto revision = s->pose_revision;
    CHECK(te.capture(other));
    CHECK_EQ(s->pose_revision, revision);
    CHECK(other.meanAbsDifference(twist) < .00001f);
    player->seek(4.f);
    CHECK(te.capture(other));
    CHECK_NEAR(stream->morph_weights[1], 1.f, 1e-5);
    CHECK(other.meanAbsDifference(twist) > .006f);
    player->seek(0.f);
    CHECK(te.capture(other));
    CHECK(other.meanAbsDifference(start) < .00001f);
    auto m = te.engine.render().scene().findMaterial("Porcelain / draco");
    CHECK(m && m->usesPhysicalMaps());
    if (!m) return;
    for (auto slot : {Render::TextureSlot::Surface, Render::TextureSlot::Sheen, Render::TextureSlot::CoatNormal,
                      Render::TextureSlot::Anisotropy})
    {
        m->setTextureEnabled(slot, false);
        CHECK(te.capture(other));
        CHECK_MSG(other.meanAbsDifference(start) > .000002f, Render::textureSlotName(slot));
        m->setTextureEnabled(slot, true);
    }
    m->transmission = .98f;
    m->transmission_thickness = .4f;
    m->attenuation_distance = .35f;
    m->attenuation_color = Math::Color(.35f,.8f,.9f,1.f);
    CHECK(te.capture(other));
    CHECK_EQ(te.engine.render().stats().transparent_items, 1u);
    CHECK(other.meanAbsDifference(start) > .002f);
    te.engine.render().settings().framegraph = true;
    CHECK(te.capture(twist));
    CHECK(twist.meanAbsDifference(other) < .002f);

    // tick() drains the input queue before running the scene's Lua script.
    // Include a repeat to check that replay also resets the current clip.
    for (auto key : {SDL_SCANCODE_2, SDL_SCANCODE_3, SDL_SCANCODE_1, SDL_SCANCODE_1})
    {
        const char *clip = key == SDL_SCANCODE_2 ? "Linear" : key == SDL_SCANCODE_3 ? "Steps" : "Bloom";
        player->seek(4.f);
        te.engine.input().injectKey(key, true);
        CHECK(te.engine.tick());
        for (const char *name : {"01 / Original", "02 / Draco", "03 / Meshopt"})
        {
            const auto *p = te.engine.animation().player(world, world.findEntity(name));
            CHECK(p && p->currentClip() == clip && !p->isPaused());
            CHECK(p && p->currentTime() < 1.f && std::abs(p->currentTime() - player->currentTime()) < 1e-5f);
        }
        te.engine.input().injectKey(key, false);
        CHECK(te.engine.tick());
    }
}
