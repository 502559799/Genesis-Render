/*
 * P1-4 Resource Dependency Closure & Memory Budget tests:
 *   - Transitive dependency closure across scenes, nested prefabs, glTF/OBJ,
 *     sprite sequences, and Lua/JS scripts (with comment/string safety)
 *   - Missing-reference reporting, cycle detection, reverse-impact & unused asset audit
 *   - CPU decoded texture/model cache & AudioServer stream cache LRU eviction
 *   - GPU TextureCache safe deferred LRU eviction + reload parity across all 4 backends
 *   - P1-4 interactive showcase scene closure, budget telemetry & HUD verification
 */
#include "test_framework.hpp"
#include "test_gpu_utils.hpp"

#include "assets/asset_pipeline.hpp"
#include "assets/memory_budget.hpp"
#include "assets/resource_closure.hpp"
#include "audio/audio_server.hpp"
#include "resource/resource_types.hpp"
#include "scene/scene_loader.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_set>
#include <vector>

using namespace Genesis;
using namespace gpu_test;

namespace
{
    namespace fs = std::filesystem;

    void writeText(const fs::path &p, const std::string &txt)
    {
        std::error_code ec;
        fs::create_directories(p.parent_path(), ec);
        std::ofstream fp(p, std::ios::binary | std::ios::trunc);
        fp.write(txt.data(), (std::streamsize)txt.size());
    }

    void writeTestPng(const fs::path &p, uint32_t w, uint32_t h, uint8_t r, uint8_t g, uint8_t b)
    {
        std::error_code ec;
        fs::create_directories(p.parent_path(), ec);
        std::vector<uint8_t> rgba((size_t)w * h * 4, 255);
        for (size_t i = 0; i < (size_t)w * h; ++i)
        {
            rgba[i * 4 + 0] = r;
            rgba[i * 4 + 1] = g;
            rgba[i * 4 + 2] = b;
            rgba[i * 4 + 3] = 255;
        }
        ResourceIO::writeImagePNG(p.string(), w, h, rgba.data());
    }

    fs::path makeTempRoot(const char *tag)
    {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        fs::path root = fs::temp_directory_path() / (std::string("genesis_p14_") + tag + "_" + std::to_string(stamp));
        std::error_code ec;
        fs::remove_all(root, ec);
        fs::create_directories(root, ec);
        return root;
    }

    bool hasNode(const Assets::DependencyClosureReport &r, const std::string &vpath)
    {
        for (const auto &n : r.nodes)
            if (n.virtual_path == vpath) return true;
        return false;
    }
} // namespace

//======================================================================
// CPU unit tests
//======================================================================
TEST(p14_resource_budget, transitive_closure_reverse_impact_and_unused_audit)
{
    const fs::path root = makeTempRoot("closure");
    struct Cleanup { fs::path p; ~Cleanup() { std::error_code ec; fs::remove_all(p, ec); } } guard{root};

    writeTestPng(root / "textures/box.png", 32, 32, 200, 100, 60);
    writeTestPng(root / "textures/prop.png", 32, 32, 80, 180, 220);
    writeTestPng(root / "textures/sub.png", 16, 16, 40, 220, 90);
    writeTestPng(root / "textures/ui.png", 16, 16, 240, 220, 40);
    writeTestPng(root / "textures/frame_00.png", 16, 16, 120, 120, 250);
    writeTestPng(root / "textures/frame_01.png", 16, 16, 250, 120, 120);
    writeTestPng(root / "textures/orphan.png", 64, 64, 255, 0, 255);
    writeText(root / "models/box.bin", "0123456789abcdef");
    writeText(root / "models/box.gltf",
              R"({"asset":{"version":"2.0"},"buffers":[{"uri":"box.bin"}],"images":[{"uri":"../textures/box.png"}]})");
    writeText(root / "models/prop.mtl", "newmtl m0\nmap_Kd ../textures/prop.png\n");
    writeText(root / "models/prop.obj", "mtllib prop.mtl\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n");
    writeText(root / "textures/anim.seq.json", R"({"pattern":"frame_%02d.png","count":2,"start":0,"fps":12})");
    writeText(root / "audio/fx.wav", "RIFF----WAVE");
    writeText(root / "prefabs/sub.prefab.json",
              R"({"prefab_version":1,"materials":[{"name":"s","textures":{"base_color":"textures/sub.png"}}],"entities":[{"name":"S"}]})");
    writeText(root / "prefabs/pod.prefab.json",
              R"({"prefab_version":1,"entities":[{"name":"Pod","prefab":{"source":"prefabs/sub.prefab.json"}}]})");
    writeText(root / "scripts/util.lua",
              "-- comment mentioning textures/fake_comment.png\nlocal M = { icon = 'textures/ui.png' }\nreturn M\n");
    writeText(root / "scripts/entry.lua",
              "--[[ block comment require('nonexistent_mod') ]]\nlocal u = require('util')\nlocal sfx = 'audio/fx.wav'\n");
    writeText(root / "scenes/main.scene.json", R"({
      "version": 2,
      "name": "Main",
      "entities": [
        {"name":"Pod","prefab":{"source":"prefabs/pod.prefab.json"}},
        {"name":"Box","mesh":{"model":"models/box.gltf"}},
        {"name":"Prop","mesh":{"model":"models/prop.obj"}},
        {"name":"Anim","components":{"sprite":{"sequence":"textures/anim.seq.json"}}},
        {"name":"Logic","components":{"script":{"path":"scripts/entry.lua"}}}
      ]
    })");

    Assets::AssetPipeline pipe;
    CHECK(pipe.initialize(root.string(), false));

    const auto rep = pipe.computeDependencyClosure({"res://scenes/main.scene.json"});
    CHECK_MSG(rep.complete, "transitive closure should have zero missing refs");
    CHECK_EQ(rep.missing.size(), 0u);
    CHECK_EQ(rep.cycles.size(), 0u);
    CHECK(hasNode(rep, "res://scenes/main.scene.json"));
    CHECK(hasNode(rep, "res://prefabs/pod.prefab.json"));
    CHECK(hasNode(rep, "res://prefabs/sub.prefab.json"));
    CHECK(hasNode(rep, "res://textures/sub.png"));
    CHECK(hasNode(rep, "res://models/box.gltf"));
    CHECK(hasNode(rep, "res://models/box.bin"));
    CHECK(hasNode(rep, "res://textures/box.png"));
    CHECK(hasNode(rep, "res://models/prop.obj"));
    CHECK(hasNode(rep, "res://models/prop.mtl"));
    CHECK(hasNode(rep, "res://textures/prop.png"));
    CHECK(hasNode(rep, "res://textures/anim.seq.json"));
    CHECK(hasNode(rep, "res://textures/frame_00.png"));
    CHECK(hasNode(rep, "res://textures/frame_01.png"));
    CHECK(hasNode(rep, "res://scripts/entry.lua"));
    CHECK(hasNode(rep, "res://scripts/util.lua"));
    CHECK(hasNode(rep, "res://audio/fx.wav"));
    CHECK(hasNode(rep, "res://textures/ui.png"));
    CHECK(!hasNode(rep, "res://textures/orphan.png"));
    CHECK(rep.total_disk_bytes > 0u);
    CHECK(rep.total_estimated_gpu_bytes > 0u);

    // Reverse impact from leaf texture propagates through nested prefabs up to scene.
    const auto rev = pipe.computeReverseDependents("res://textures/sub.png");
    CHECK(std::find(rev.begin(), rev.end(), "res://prefabs/sub.prefab.json") != rev.end());
    CHECK(std::find(rev.begin(), rev.end(), "res://prefabs/pod.prefab.json") != rev.end());
    CHECK(std::find(rev.begin(), rev.end(), "res://scenes/main.scene.json") != rev.end());

    // Unused asset audit catches orphan.png and calculates reclaimable bytes.
    const auto unused = pipe.findUnusedAssets({"res://scenes/main.scene.json"});
    CHECK_EQ(unused.unused_virtual_paths.size(), 1u);
    CHECK(unused.unused_virtual_paths[0] == "res://textures/orphan.png");
    CHECK(unused.reclaimable_disk_bytes > 0u);

    // JSON serialization carries structured fields.
    const auto j = rep.toJson();
    CHECK_EQ(j["complete"].get<bool>(), true);
    CHECK_EQ(j["node_count"].get<size_t>(), rep.nodes.size());
    pipe.shutdown();
}

TEST(p14_resource_budget, detects_missing_references_and_cycles)
{
    const fs::path root = makeTempRoot("broken");
    struct Cleanup { fs::path p; ~Cleanup() { std::error_code ec; fs::remove_all(p, ec); } } guard{root};

    writeText(root / "prefabs/a.prefab.json",
              R"({"prefab_version":1,"entities":[{"name":"A","prefab":{"source":"prefabs/b.prefab.json"}}]})");
    writeText(root / "prefabs/b.prefab.json",
              R"({"prefab_version":1,"entities":[{"name":"B","prefab":{"source":"prefabs/a.prefab.json"}}]})");
    writeText(root / "scripts/s1.lua", "local s2 = require('s2')\nreturn s2\n");
    writeText(root / "scripts/s2.lua", "local s1 = require('s1')\nreturn s1\n");
    writeText(root / "scenes/broken.scene.json", R"({
      "version": 2,
      "name": "Broken",
      "entities": [
        {"name":"CyclePrefab","prefab":{"source":"prefabs/a.prefab.json"}},
        {"name":"CycleScript","components":{"script":{"path":"scripts/s1.lua"}}},
        {"name":"MissingModel","mesh":{"model":"models/missing_hero.glb"}},
        {"name":"MissingTex","components":{"sprite":{"texture":"textures/does_not_exist.png"}}}
      ]
    })");

    Assets::AssetPipeline pipe;
    CHECK(pipe.initialize(root.string(), false));
    const auto rep = pipe.computeDependencyClosure({"res://scenes/broken.scene.json"});
    CHECK(!rep.complete);
    CHECK_EQ(rep.missing.size(), 2u);
    CHECK(rep.cycles.size() >= 2u);
    pipe.shutdown();
}

TEST(p14_resource_budget, cpu_asset_cache_and_audio_stream_lru_eviction)
{
    const fs::path root = makeTempRoot("cpu_lru");
    struct Cleanup { fs::path p; ~Cleanup() { std::error_code ec; fs::remove_all(p, ec); } } guard{root};

    for (int i = 0; i < 4; ++i)
        writeTestPng(root / ("textures/t" + std::to_string(i) + ".png"), 128, 128, uint8_t(50 * i), 120, 200);

    Assets::AssetPipeline pipe;
    CHECK(pipe.initialize(root.string(), false));
    // Disable auto-evict initially so all 4 populate gtex_cache_.
    auto cfg = pipe.memoryBudget();
    cfg.auto_evict = false;
    pipe.setMemoryBudget(cfg);

    for (int i = 0; i < 4; ++i)
    {
        Assets::GtexContainer gtex;
        CHECK(pipe.loadGtexContainer("res://textures/t" + std::to_string(i) + ".png", gtex));
    }
    const uint64_t bytes_4 = pipe.cpuTextureCacheBytes();
    CHECK(bytes_4 >= 4ull * 128 * 128 * 4);

    // Touch t0 so t1/t2 become oldest LRU candidates, then trim to ~1.5 textures.
    {
        Assets::GtexContainer hit;
        CHECK(pipe.loadGtexContainer("res://textures/t0.png", hit));
    }
    const uint64_t target = bytes_4 / 2;
    const auto ev = pipe.trimCpuCaches(target);
    CHECK(ev.evicted_items >= 2u);
    CHECK(ev.evicted_bytes > 0u);
    CHECK(pipe.cpuTextureCacheBytes() <= target);

    // Evicted texture transparently reloads from disk on next demand.
    Assets::GtexContainer reloaded;
    CHECK(pipe.loadGtexContainer("res://textures/t1.png", reloaded));
    CHECK_EQ(reloaded.width, 128u);

    // AudioServer stream cache LRU eviction keeps pinned streams and evicts cold ones.
    Audio::AudioServer audio;
    Audio::AudioServerConfig acfg;
    acfg.open_output_device = false;
    acfg.deterministic = true;
    CHECK(audio.initialize(acfg));
    const std::string wav = std::string(GENESIS_ASSET_DIR) + "/audio/ui_blip.wav";
    const std::string mp3_a = std::string(GENESIS_ASSET_DIR) + "/audio/spatial_chime.mp3";
    const std::string mp3_b = std::string(GENESIS_ASSET_DIR) + "/audio/deep_bass.mp3";
    Audio::AudioStreamPtr pinned_ref = audio.loadStream(wav, true);
    CHECK(pinned_ref != nullptr);
    {
        auto tmp_a = audio.loadStream(mp3_a, true);
        auto tmp_b = audio.loadStream(mp3_b, true);
        CHECK(tmp_a != nullptr && tmp_b != nullptr);
    }
    const uint64_t audio_before = audio.streamCacheBytes();
    CHECK(audio_before > 0u);
    const auto au_ev = audio.trimStreamCache(0);
    CHECK_EQ(au_ev.evicted_items, 2u);
    CHECK(audio.streamCacheBytes() < audio_before);
    CHECK(audio.streamCacheBytes() > 0u); // pinned_ref remains cached
    pinned_ref.reset();
    audio.shutdown();
    pipe.shutdown();
}

//======================================================================
// 4-Backend GPU tests (OpenGL / Vulkan / Metal / WebGPU)
//======================================================================
TEST_GPU(p14_resource_budget_gpu, gpu_texture_lru_eviction_and_safe_deferred_release)
{
    if (!g_available) return;
    TestEngine te;
    if (!te.init(256, 160)) return;
    auto &rs = te.engine.render();
    rs.settings().show_skybox = false;
    rs.settings().use_ibl = false;
    rs.camera().lookAt(Math::Vec3(0.0f, 1.5f, 4.0f), Math::Vec3(0.0f, 0.5f, 0.0f));
    te.addDirectionalLight(Math::Vec3(-0.4f, -0.8f, -0.5f), Math::Color::white(), 3.0f);

    // 1 active pinned texture on a visible mesh material.
    MaterialData mat;
    mat.name = "pinned_mat";
    mat.base_color.path = std::string(GENESIS_ASSET_DIR) + "/textures/checker_albedo.png";
    mat.base_color.valid = true;
    mat.base_color.srgb = true;
    te.addMesh(Procedural::wrapMesh(Procedural::makeBox(1.5f, 1.5f, 1.5f), mat, "hero_box"),
               Math::Vec3(0.0f, 0.75f, 0.0f), 1.0f, "hero_box");

    // Load 4 cold unpinned textures into TextureCache (not bound to any material).
    const char *cold_paths[] = {
        "/textures/uv_gradient.png",
        "/textures/sprite_sheet.png",
        "/textures/panel_normal.png",
        "/textures/tile_ao.png",
    };
    for (const char *rel : cold_paths)
    {
        const auto gt = rs.scene().textures().acquirePath(std::string(GENESIS_ASSET_DIR) + rel, true);
        CHECK(gt.valid());
    }

    Image before_evict;
    CHECK(te.capture(before_evict));
    CHECK(before_evict.averageLuminance() > 0.03f);

    const auto snap_before = Assets::collectEngineMemoryBudget(te.engine, 24);
    CHECK(snap_before.gpu_textures.used_bytes > 0u);
    CHECK(snap_before.gpu_meshes.used_bytes > 0u);
    CHECK(snap_before.gpu_render_targets.used_bytes > 0u);
    CHECK(snap_before.gpu_total.used_bytes > 0u);
    CHECK(snap_before.top_consumers.size() >= 2u);
    for (size_t i = 1; i < snap_before.top_consumers.size(); ++i)
        CHECK(snap_before.top_consumers[i - 1].bytes >= snap_before.top_consumers[i].bytes);

    // Configure a tight GPU texture budget and trigger LRU eviction.
    auto bcfg = te.engine.assets().memoryBudget();
    bcfg.gpu_texture_bytes = 1024; // force eviction of all unpinned cold textures
    te.engine.assets().setMemoryBudget(bcfg);
    const auto ev = Assets::enforceEngineMemoryBudget(te.engine);
    CHECK_MSG(ev.evicted_items >= 4u, "all 4 cold unpinned GPU textures should be evicted");
    CHECK(ev.evicted_bytes > 0u);

    const auto snap_after = Assets::collectEngineMemoryBudget(te.engine, 24);
    CHECK(snap_after.gpu_textures.used_bytes < snap_before.gpu_textures.used_bytes);

    // Rendering subsequent frames with the still-pinned material texture remains identical and error-free.
    Image after_evict;
    CHECK(te.capture(after_evict));
    CHECK(te.capture(after_evict));
    CHECK(before_evict.maxAbsDifference(after_evict) < 0.01f);
}

TEST_GPU(p14_resource_budget_gpu, showcase_scene_closure_and_live_budget)
{
    if (!g_available) return;
    TestEngine te;
    if (!te.init(480, 270, false, true)) return;

    const std::string scene_path = std::string(GENESIS_ASSET_DIR) + "/scenes/p14_resource_budget_showcase.scene.json";
    const Scene::LoadResult res = Scene::loadFromFile(te.engine, scene_path, GENESIS_ASSET_DIR);
    CHECK_MSG(res.ok, res.error.c_str());
    if (!res.ok) return;

    Image frame;
    for (int f = 0; f < 3; ++f)
        CHECK(te.capture(frame, 1.0f / 60.0f));
    CHECK(frame.averageLuminance() > 0.05f);

    const auto closure = Assets::computeLiveSceneClosure(te.engine, "p14_showcase");
    CHECK_MSG(closure.complete, "P1-4 showcase closure must be complete with zero missing refs");
    CHECK_EQ(closure.missing.size(), 0u);
    CHECK_EQ(closure.cycles.size(), 0u);
    CHECK(closure.nodes.size() >= 14u);
    CHECK(hasNode(closure, "res://prefabs/p14_prop_pod.prefab.json"));
    CHECK(hasNode(closure, "res://models/genesis_sphere.gltf"));
    CHECK(hasNode(closure, "res://models/genesis_sphere.bin"));
    CHECK(hasNode(closure, "res://models/genesis_cube_textured.bin"));
    CHECK(hasNode(closure, "res://scripts/p14_budget_helpers.lua"));
    CHECK(hasNode(closure, "res://audio/spatial_chime.mp3"));
    CHECK(hasNode(closure, "res://textures/grid_emissive.png"));

    const auto snap = Assets::collectEngineMemoryBudget(te.engine, 16);
    CHECK(snap.gpu_total.used_bytes > 0u);
    const auto j = snap.toJson();
    CHECK(j.contains("overall_status") && j.contains("cpu") && j.contains("gpu") && j.contains("top_consumers"));
}
