/*
 * Genesis Render - V8 Optimization, AI Native Studio (OpenAI/Responses LLM),
 * Scene Asset v2 Roundtrip, and Visual Pipeline Graph Test Suite.
 */
#include "test_framework.hpp"
#include "test_gpu_utils.hpp"

#include "ai/ai_scene_generator.hpp"
#include "ai/llm_client.hpp"
#include "animation/skeleton.hpp"
#include "ecs/components.hpp"
#include "ecs/systems.hpp"
#include "framegraph/framegraph.h"
#include "particles/particle_system.hpp"
#include "physics/physics.hpp"
#include "reflection/engine_bindings.hpp"
#include "renderer/pipeline_cache.hpp"
#include "renderer/pipeline_graph.hpp"
#include "renderer/render_system.hpp"
#include "resource/procedural_mesh.hpp"
#include "resource/resource_types.hpp"
#include "scene/scene_loader.hpp"
#include "external/json.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

using namespace Genesis;
using namespace gpu_test;

//==========================================================================
// 1. Engine Framework & Performance Optimization Verification (P1 - P8)
//==========================================================================

TEST(opt_v8, model_flattened_nodes_cache_and_invalidation)
{
    ModelData model;
    model.meshes.push_back(Procedural::makeBox(1.0f, 1.0f, 1.0f));

    NodeData root;
    root.name = "root";
    root.children.push_back(1);

    NodeData child;
    child.name = "child";
    child.parent = 0;
    child.local_transform = Math::Mat4::translate(Math::Vec3(2.0f, 3.0f, 4.0f));
    child.meshes.push_back(0);

    model.nodes.push_back(root);
    model.nodes.push_back(child);
    model.root_nodes.push_back(0);

    const auto &flat1 = model.flattenedNodes();
    const auto &flat2 = model.flattenedNodes();
    CHECK(flat1.size() == 1);
    // Pointer identity proves steady-state cached vector reuse without reallocation
    CHECK(&flat1 == &flat2);
    CHECK(std::fabs(flat1[0].transform.m[12] - 2.0f) < 1e-5f);

    model.nodes[1].local_transform = Math::Mat4::translate(Math::Vec3(9.0f, 0.0f, 0.0f));
    model.invalidateNodeCache();
    const auto &flat3 = model.flattenedNodes();
    CHECK(std::fabs(flat3[0].transform.m[12] - 9.0f) < 1e-5f);
}

TEST(opt_v8, model_io_fingerprint_cache_hit)
{
    const std::string path = assetPath("models/genesis_sphere.glb");
    if (!ResourceIO::fileExists(path)) return;

    auto m1 = ResourceIO::loadModel(path);
    const auto t0 = std::chrono::steady_clock::now();
    auto m2 = ResourceIO::loadModel(path);
    const auto t1 = std::chrono::steady_clock::now();
    const double hit_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

    CHECK(m1 != nullptr && m2 != nullptr);
    CHECK(m1.get() == m2.get());
    CHECK(hit_ms < 5.0);
}

TEST(opt_v8, ecs_transform_topological_cache_and_revisions)
{
    ECS::World world;
    ECS::TransformSystem tsys;
    const uint64_t rev0 = world.hierarchyRevision();

    ECS::Entity parent = world.createEntity("Parent");
    auto &pt = world.addComponent<ECS::TransformComponent>(parent);
    pt.position = Math::Vec3(10.0f, 0.0f, 0.0f);

    ECS::Entity prev = parent;
    for (int i = 0; i < 64; ++i)
    {
        ECS::Entity ch = world.createEntity("Node_" + std::to_string(i));
        auto &ct = world.addComponent<ECS::TransformComponent>(ch);
        ct.position = Math::Vec3(1.0f, 0.0f, 0.0f);
        world.setParent(ch, prev);
        prev = ch;
    }
    CHECK(world.hierarchyRevision() > rev0);

    tsys.update(world, 0.016f);
    auto *leaf_t = world.getComponent<ECS::TransformComponent>(prev);
    CHECK(leaf_t != nullptr);
    CHECK(std::fabs(leaf_t->world_matrix.m[12] - 74.0f) < 1e-3f);

    // Steady-state frame with clean transforms must preserve exact world matrix
    const uint64_t steady_rev = world.hierarchyRevision();
    tsys.update(world, 0.016f);
    CHECK(world.hierarchyRevision() == steady_rev);
    CHECK(std::fabs(leaf_t->world_matrix.m[12] - 74.0f) < 1e-3f);

    // Mutate root and verify propagation through cached topological order
    if (auto *root_t = world.getComponent<ECS::TransformComponent>(parent))
    {
        root_t->position = Math::Vec3(20.0f, 0.0f, 0.0f);
        root_t->local_dirty = true;
    }
    tsys.update(world, 0.016f);
    leaf_t = world.getComponent<ECS::TransformComponent>(prev);
    CHECK(leaf_t != nullptr);
    CHECK(std::fabs(leaf_t->world_matrix.m[12] - 84.0f) < 1e-3f);
}

TEST(opt_v8, skeleton_dirty_skip_and_inplace_skinning)
{
    MeshData bind_mesh = Procedural::makeBox(1.0f, 1.0f, 1.0f);
    bind_mesh.has_skin = true;
    for (auto &v : bind_mesh.vertices)
    {
        v.joints[0] = 1;
        v.weights[0] = 1.0f;
    }

    std::vector<Math::Mat4> palette(2, Math::Mat4::identity());
    std::vector<Vertex> out_verts;
    Math::AABB bounds;
    CHECK(Animation::skinMesh(bind_mesh, palette, out_verts, &bounds));
    const Vertex *buf_ptr_1 = out_verts.data();

    // Move joint 1 and skin again: output vertex buffer capacity must be reused in-place
    palette[1] = Math::Mat4::translate(Math::Vec3(0.0f, 2.0f, 0.0f));
    CHECK(Animation::skinMesh(bind_mesh, palette, out_verts, &bounds));
    CHECK(out_verts.data() == buf_ptr_1);
    CHECK(std::fabs(out_verts[0].position[1] - (bind_mesh.vertices[0].position[1] + 2.0f)) < 1e-4f);
}

TEST(opt_v8, physics_entity_lookup_and_sweep_broadphase)
{
    ECS::World world;
    Physics::PhysicsSystem phys;
    phys.initialize(&world);

    ECS::Entity floor_e = world.createEntity("Floor");
    world.addComponent<ECS::TransformComponent>(floor_e);
    auto &rb = world.addComponent<ECS::RigidBodyComponent>(floor_e);
    rb.type = ECS::BodyType::Static;
    auto &col = world.addComponent<ECS::ColliderComponent>(floor_e);
    col.shape = ECS::ColliderShape::Box;
    col.half_extents = Math::Vec3(5.0f, 0.5f, 5.0f);

    phys.update(world, 1.0f / 60.0f);

    // Hit downward onto floor box
    Physics::SweepHit hit;
    CHECK(phys.sweepSphere(world, Math::Vec3(0.0f, 2.0f, 0.0f),
                           Math::Vec3(0.0f, -2.0f, 0.0f), 0.2f, hit));
    CHECK(hit.entity == floor_e);

    // Far-away sweep rejected cleanly by conservative AABB broadphase
    Physics::SweepHit miss;
    CHECK(!phys.sweepSphere(world, Math::Vec3(50.0f, 2.0f, 50.0f),
                            Math::Vec3(50.0f, 1.0f, 50.0f), 0.2f, miss));
    phys.shutdown();
}

TEST(opt_v8, pipeline_key_content_hash_stability)
{
    std::string vs_a = std::string("pbr") + "_forward_vs";
    std::string vs_b = std::string("pbr_forward") + "_vs";
    CHECK(vs_a.c_str() != vs_b.c_str());

    Render::PipelineKey k1;
    k1.vertex_shader = vs_a.c_str();
    k1.fragment_shader = "pbr_fs";
    Render::PipelineKey k2;
    k2.vertex_shader = vs_b.c_str();
    k2.fragment_shader = "pbr_fs";

    CHECK(k1 == k2);
    Render::PipelineKeyHasher hasher;
    CHECK(hasher(k1) == hasher(k2));
}

//==========================================================================
// 2. AI Native Studio & OpenAI/Responses LLM Client + Mock Server Tests
//==========================================================================

TEST(ai_studio, llm_model_selection_prefers_flagship)
{
    CHECK(AI::LlmClient::normalizeModelId("  gpt-5  ") == "gpt-5");
    CHECK(AI::LlmClient::normalizeModelId("") == "gpt-4.1");

    std::vector<std::string> catalog = {
        "gpt-4o-mini",
        "claude-4-sonnet",
        "gpt-4.1",
        "gpt-5"
    };
    const std::string chosen = AI::LlmClient::selectBestModel(catalog);
    CHECK(chosen == "gpt-5");
}

TEST(ai_studio, mock_responses_wire_and_scene_generation)
{
    if (!AI::LlmClient::httpSupported()) return;

    int listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    CHECK(listen_fd >= 0);
    if (listen_fd < 0) return;

    int opt = 1;
    ::setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0; // ephemeral port
    CHECK(::bind(listen_fd, (sockaddr *)&addr, sizeof(addr)) == 0);
    CHECK(::listen(listen_fd, 8) == 0);

    socklen_t alen = sizeof(addr);
    ::getsockname(listen_fd, (sockaddr *)&addr, &alen);
    const uint16_t port = ntohs(addr.sin_port);

    std::atomic<bool> stop_server{false};
    std::atomic<bool> saw_bearer_header{false};
    std::atomic<int> responses_hits{0};

    std::thread server_thread([&]()
    {
        while (!stop_server.load())
        {
            fd_set rfds;
            FD_ZERO(&rfds);
            FD_SET(listen_fd, &rfds);
            timeval tv{0, 100000}; // 100 ms
            int sel = ::select(listen_fd + 1, &rfds, nullptr, nullptr, &tv);
            if (sel <= 0) continue;

            int cfd = ::accept(listen_fd, nullptr, nullptr);
            if (cfd < 0) continue;
#ifdef SO_NOSIGPIPE
            int nosig = 1;
            ::setsockopt(cfd, SOL_SOCKET, SO_NOSIGPIPE, &nosig, sizeof(nosig));
#endif

            std::string req;
            char buf[4096];
            ssize_t n = ::recv(cfd, buf, sizeof(buf) - 1, 0);
            if (n > 0)
            {
                buf[n] = '\0';
                req.assign(buf, (size_t)n);
                // Read remaining body if Content-Length exceeds first packet
                const size_t hdr_end = req.find("\r\n\r\n");
                if (hdr_end != std::string::npos)
                {
                    size_t clen = 0;
                    const size_t cl_pos = req.find("Content-Length:");
                    if (cl_pos != std::string::npos && cl_pos < hdr_end)
                        clen = (size_t)std::atoi(req.c_str() + cl_pos + 15);
                    while (req.size() < hdr_end + 4 + clen)
                    {
                        ssize_t m = ::recv(cfd, buf, sizeof(buf) - 1, 0);
                        if (m <= 0) break;
                        req.append(buf, (size_t)m);
                    }
                }
            }

            if (req.find("Authorization: Bearer test-local-bearer-token") != std::string::npos)
                saw_bearer_header.store(true);

            std::string http_resp;
            if (req.rfind("GET /v1/models", 0) == 0)
            {
                const std::string body = R"({"data":[{"id":"gpt-4o-mini"},{"id":"gpt-5"}]})";
                http_resp = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                            std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
            }
            else if (req.rfind("POST /v1/chat/completions", 0) == 0)
            {
                // Simulate Responses-only endpoint returning 404 on chat/completions
                const std::string body = R"({"error":{"message":"use /v1/responses"}})";
                http_resp = "HTTP/1.1 404 Not Found\r\nContent-Type: application/json\r\nContent-Length: " +
                            std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
            }
            else if (req.rfind("POST /v1/responses", 0) == 0)
            {
                responses_hits.fetch_add(1);
                const std::string scene_doc =
                    "```json\n"
                    "{\n"
                    "  \"name\": \"Mock Responses Neon Shrine\",\n"
                    "  \"render\": {\"framegraph\": true, \"bloom\": true, \"ssao\": true, \"exposure\": 1.2},\n"
                    "  \"materials\": [\n"
                    "    {\"name\": \"SolGold\", \"base_color\": [1.0, 0.8, 0.3, 1.0], \"metallic\": 1.0, \"roughness\": 0.15}\n"
                    "  ],\n"
                    "  \"entities\": [\n"
                    "    {\"name\": \"MainCamera\", \"transform\": {\"position\": [0, 2.2, 6.0], \"look_at\": [0, 0.6, 0]}, \"camera\": {\"fov\": 50}},\n"
                    "    {\"name\": \"Sun\", \"transform\": {\"euler\": [-45, 30, 0]}, \"light\": {\"type\": \"directional\", \"intensity\": 3.6}},\n"
                    "    {\"name\": \"Floor\", \"mesh\": {\"primitive\": \"plane\", \"size\": 12, \"material\": \"SolGold\"}},\n"
                    "    {\"name\": \"CenterOrb\", \"transform\": {\"position\": [0, 1.0, 0]}, \"mesh\": {\"primitive\": \"sphere\", \"size\": 0.9, \"material\": \"SolGold\"}},\n"
                    "    {\"name\": \"MagicFX\", \"transform\": {\"position\": [0, 0.4, 0]}, \"components\": {\"particle_emitter\": {\"preset\": \"Magic\", \"emission_rate\": 35}}}\n"
                    "  ]\n"
                    "}\n"
                    "```";
                nlohmann::json rdoc;
                rdoc["id"] = "resp_61sol_test";
                rdoc["output"] = nlohmann::json::array({
                    nlohmann::json{
                        {"type", "message"},
                        {"content", nlohmann::json::array({
                            nlohmann::json{{"type", "output_text"}, {"text", scene_doc}}
                        })}
                    }
                });
                const std::string body = rdoc.dump();
                http_resp = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                            std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
            }
            else
            {
                http_resp = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
            }

            ::send(cfd, http_resp.data(), http_resp.size(), 0);
            ::close(cfd);
        }
    });

    AI::AiSceneGenerator gen;
    AI::LlmConfig &cfg = gen.client().config();
    cfg.base_url = "http://127.0.0.1:" + std::to_string(port);
    cfg.api_key = "test-local-bearer-token";
    cfg.model = "gpt-5";
    cfg.protocol = AI::WireProtocol::Auto;
    cfg.allow_fallback_domains = false;
    cfg.allow_local_config = false;
    cfg.timeout_seconds = 10;

    std::vector<std::string> discovered;
    std::string best_model;
    CHECK(gen.client().listModels(discovered, &best_model));
    CHECK(best_model == "gpt-5");

    const std::string out_dir = "/tmp/genesis_v8_ai_test_scenes";
    std::error_code ec;
    std::filesystem::remove_all(out_dir, ec);

    AI::SceneGenerationRequest req;
    req.prompt = "Create a golden neon shrine with magic particles";
    req.asset_root = GENESIS_ASSET_DIR;
    req.output_dir = out_dir;
    req.mode = AI::GenerationBackendMode::RemoteStrict;

    AI::SceneGenerationResult res = gen.generate(req);
    stop_server.store(true);
    if (server_thread.joinable()) server_thread.join();
    ::close(listen_fd);

    CHECK(res.ok);
    CHECK(res.used_remote_llm);
    CHECK(saw_bearer_header.load());
    CHECK(responses_hits.load() == 1);
    CHECK(res.entity_count >= 5);
    CHECK(ResourceIO::fileExists(res.saved_path));
}

TEST(ai_studio, local_host_gateway_discovery_and_live_generation)
{
    AI::AiSceneGenerator gen;
    const AI::LlmConfig &cfg = gen.client().config();
    CHECK(!cfg.base_url.empty());
    CHECK(!cfg.model.empty());
    std::fprintf(stdout,
                 "  [AI-Discovery] gateway='%s' model='%s' auth_src='%s' has_token=%d extra_headers=%zu\n",
                 cfg.base_url.c_str(), cfg.model.c_str(), cfg.auth_source.c_str(),
                 (!cfg.api_key.empty() || !cfg.secondary_bearer_token.empty()) ? 1 : 0,
                 cfg.extra_headers.size());

    gen.client().config().timeout_seconds = 60;

    const std::string out_dir = "/tmp/genesis_v8_live_ai_test";
    std::error_code ec;
    std::filesystem::remove_all(out_dir, ec);

    AI::SceneGenerationRequest req;
    req.prompt = "创建一个赛博朋克霓虹超跑展厅，地面是深色高反射镜面，中央停放一辆布加迪超跑，四周有青色和洋红色霓虹灯柱以及漂浮光粒";
    req.asset_root = GENESIS_ASSET_DIR;
    req.output_dir = out_dir;
    req.mode = AI::GenerationBackendMode::Auto;

    AI::SceneGenerationResult res = gen.generate(req);
    CHECK(res.ok);
    CHECK(res.entity_count >= 6);
    CHECK(ResourceIO::fileExists(res.saved_path));
    std::fprintf(stdout,
                 "  [AI-LiveGen] used_remote=%d model='%s' elapsed=%.1fms entities=%zu mats=%zu path='%s'\n",
                 res.used_remote_llm ? 1 : 0, res.model_used.c_str(), res.elapsed_ms,
                 res.entity_count, res.material_count, res.saved_path.c_str());
}

//==========================================================================
// 3. Visual Pipeline Graph Compiler, Culling & Serialization Tests
//==========================================================================

TEST(pipeline_graph, presets_cycle_rejection_culling_and_roundtrip)
{
    Render::PipelineGraph pg;
    for (int i = 0; i < (int)Render::PipelinePreset::Count; ++i)
    {
        pg.loadPreset((Render::PipelinePreset)i);
        std::string err;
        CHECK(pg.compile(&err));
        CHECK(pg.liveNodeCount() >= 3);
        CHECK(pg.culledNodeCount() == 0);
    }

    // Add an unconnected orphan blur node -> must be automatically culled!
    pg.loadPreset(Render::PipelinePreset::CinematicPbr);
    const uint32_t live_before = pg.liveNodeCount();
    const uint32_t orphan_blur = pg.addNode(Render::GraphNodeKind::GaussianBlur, Math::Vec2(400.0f, 320.0f));
    CHECK(pg.compile());
    CHECK(pg.liveNodeCount() == live_before);
    CHECK(pg.culledNodeCount() == 1);
    CHECK(!pg.findNode(orphan_blur)->live);

    // Solo preview on the orphan node makes it live!
    pg.setSoloNode(orphan_blur);
    CHECK(pg.compile());
    CHECK(pg.findNode(orphan_blur)->live);
    pg.setSoloNode(0);
    CHECK(pg.compile());

    // Cycle rejection: connect two post nodes A -> B, then verify B -> A is rejected
    const uint32_t node_a = pg.addNode(Render::GraphNodeKind::ColorGrade, Math::Vec2(500.0f, 100.0f));
    const uint32_t node_b = pg.addNode(Render::GraphNodeKind::ChromaticAberration, Math::Vec2(700.0f, 100.0f));
    std::string reason;
    CHECK(pg.addLink(node_a, 0, node_b, 0, &reason));
    CHECK(!pg.addLink(node_b, 0, node_a, 0, &reason)); // cycle rejected!

    // Incompatible pin rejection: ShadowMap output -> DepthBuffer input (SSAO depth slot 0)
    uint32_t shadow_id = 0, ssao_id = 0;
    for (const auto &n : pg.nodes())
    {
        if (n.kind == Render::GraphNodeKind::DirectionalShadow) shadow_id = n.id;
        if (n.kind == Render::GraphNodeKind::SSAO) ssao_id = n.id;
    }
    if (shadow_id && ssao_id)
        CHECK(!pg.addLink(shadow_id, 0, ssao_id, 0, &reason));

    // JSON roundtrip persistence
    const std::string json_text = pg.saveToJson();
    Render::PipelineGraph loaded;
    std::string lerr;
    CHECK(loaded.loadFromJson(json_text, &lerr));
    CHECK(loaded.nodes().size() == pg.nodes().size());
    CHECK(loaded.links().size() == pg.links().size());
    CHECK(loaded.liveNodeCount() == pg.liveNodeCount());
    CHECK(loaded.loadFromJson(R"({"nodes":[{"id":1,"type":"hybrid_trace"},{"id":2,"type":"viewport_output"}],
        "links":[{"from_node":1,"to_node":2}]})", &lerr));
    CHECK(loaded.nodes()[0].pos.x != loaded.nodes()[1].pos.x);
    CHECK(!loaded.loadFromJson(R"({"nodes":[{"id":1,"type":"viewport_output"}],
        "links":[{"from_node":99,"to_node":1}]})", &lerr));
}

TEST(ai_scene_generator, async_thread_safety_and_chinese_slug)
{
    AI::AiSceneGenerator gen;
    AI::SceneGenerationRequest req;
    req.prompt = "创建一个翡翠圣殿庭院，中央悬浮金色圆环与篝火粒子";
    req.asset_root = GENESIS_ASSET_DIR;
    req.output_dir = "/tmp/genesis_v8_async_test";
    req.mode = AI::GenerationBackendMode::LocalSynthesizer;

    CHECK(gen.startAsync(req));
    // Hammer UI-thread accessors concurrently while worker thread runs
    for (int i = 0; i < 200 && gen.isBusy(); ++i)
    {
        (void)gen.client().hasCredentials();
        (void)gen.client().config().base_url.size();
        (void)gen.client().config().model.size();
    }

    // Also verify synchronous generate() while/after async job is 100% thread-safe
    AI::SceneGenerationRequest sync_req = req;
    sync_req.prompt = "赛博霓虹超跑展厅";
    AI::SceneGenerationResult sync_res = gen.generate(sync_req);
    CHECK(sync_res.ok);
    CHECK(sync_res.saved_path.find("hypercar_showroom_") != std::string::npos ||
          sync_res.saved_path.find("cyber_neon_") != std::string::npos ||
          sync_res.saved_path.find("neon") != std::string::npos);

    gen.waitIdle();
    AI::SceneGenerationResult async_res;
    CHECK(gen.pollCompleted(async_res));
    CHECK(async_res.ok);
    CHECK(async_res.entity_count >= 5);
}

//==========================================================================
// 4. Multi-Backend GPU E2E Tests (OpenGL / Vulkan / Metal / WebGPU)
//==========================================================================

TEST_GPU(scene_v2_gpu, ai_generated_scene_loads_renders_and_roundtrips)
{
    if (!g_available) return;

    const std::string json_text = AI::AiSceneGenerator::synthesizeSemanticSceneJson(
        "Cyberpunk showroom with glowing neon torus, gold and jade spheres, directional shadow, and magic particles",
        GENESIS_ASSET_DIR);
    CHECK(!json_text.empty());

    TestEngine te;
    CHECK(te.init(192, 128, false, false));

    Scene::LoadResult lr = Scene::loadFromText(te.engine, json_text, GENESIS_ASSET_DIR, "ai_gpu_test");
    CHECK(lr.ok);
    CHECK(lr.entities >= 6);
    CHECK(lr.particle_emitters >= 1);

    // Step world + particles and capture rendered image
    te.engine.tick();
    Image img1;
    CHECK(te.capture(img1));
    CHECK(img1.valid());
    CHECK(img1.averageLuminance() > 0.02f);

    // Save loaded world back to Schema v2 JSON and reload into a fresh engine
    const std::string saved_json = Scene::saveToText(te.engine, GENESIS_ASSET_DIR, "Roundtrip Scene");
    CHECK(!saved_json.empty());

    TestEngine te2;
    CHECK(te2.init(192, 128, false, false));
    Scene::LoadResult lr2 = Scene::loadFromText(te2.engine, saved_json, GENESIS_ASSET_DIR, "roundtrip_gpu_test");
    CHECK(lr2.ok);
    CHECK(lr2.entities >= 6);

    te2.engine.tick();
    Image img2;
    CHECK(te2.capture(img2));
    CHECK(img2.valid());
    CHECK(img2.averageLuminance() > 0.02f);
}

TEST_GPU(pipeline_graph_gpu, presets_split_wipe_and_solo_execute_on_gpu)
{
    if (!g_available) return;

    TestEngine te;
    CHECK(te.init(192, 128, false, false));

    // Build a bright high-contrast 3D test stage
    te.addCamera(Math::Vec3(0.0f, 1.4f, 4.2f), Math::Vec3(0.0f, 0.4f, 0.0f), 48.0f);
    te.addDirectionalLight(Math::normalize(Math::Vec3(-0.4f, -0.7f, -0.5f)),
                           Math::Color(1.0f, 0.96f, 0.90f, 1.0f), 3.8f);

    auto floor_m = std::make_shared<ModelData>();
    floor_m->meshes.push_back(Procedural::makePlane(10.0f, 10.0f));
    MaterialData fm;
    fm.name = "floor";
    fm.base_color_factor = Math::Color(0.22f, 0.25f, 0.32f, 1.0f);
    fm.roughness_factor = 0.35f;
    floor_m->materials.push_back(fm);
    te.addMesh(floor_m, Math::Vec3(0.0f, 0.0f, 0.0f), 1.0f, "floor");

    auto hero_m = std::make_shared<ModelData>();
    hero_m->meshes.push_back(Procedural::makeTorus(0.75f, 0.24f, 32, 18));
    MaterialData hm;
    hm.name = "emissive_gold";
    hm.base_color_factor = Math::Color(1.0f, 0.75f, 0.25f, 1.0f);
    hm.emissive_factor = Math::Color(1.8f, 0.8f, 0.2f, 1.0f);
    hm.metallic_factor = 0.9f;
    hm.roughness_factor = 0.2f;
    hero_m->materials.push_back(hm);
    te.addMesh(hero_m, Math::Vec3(0.0f, 0.75f, 0.0f), 1.0f, "torus");

    Render::RenderSystem &rs = te.engine.render();
    rs.settings().use_pipeline_graph = true;
    rs.settings().framegraph = true;
    rs.settings().shadows_enabled = true;

    // 1. Cinematic PBR preset
    rs.pipelineGraph().loadPreset(Render::PipelinePreset::CinematicPbr);
    Image img_pbr;
    CHECK(te.capture(img_pbr));
    CHECK(img_pbr.valid());
    CHECK(img_pbr.averageLuminance() > 0.03f);

    // Verify per-node GPU output textures are populated for editor thumbnails
    uint32_t live_textures_found = 0;
    for (const auto &n : rs.pipelineGraph().nodes())
    {
        if (n.live && n.kind != Render::GraphNodeKind::DirectionalShadow &&
            n.kind != Render::GraphNodeKind::ViewportOutput)
        {
            if (rs.pipelineNodeTexture(n.id) != nullptr) ++live_textures_found;
        }
    }
    CHECK(live_textures_found >= 2);

    // 2. Retro Cyber CRT preset must produce visibly distinct stylized output
    rs.pipelineGraph().loadPreset(Render::PipelinePreset::RetroCyberCrt);
    Image img_crt;
    CHECK(te.capture(img_crt));
    CHECK(img_crt.valid());
    CHECK(img_crt.meanAbsDifference(img_pbr) > 0.005f);

    // 3. Split-Screen Wipe preset + Solo Node preview
    rs.pipelineGraph().loadPreset(Render::PipelinePreset::SplitNeonVsPbr);
    Image img_split;
    CHECK(te.capture(img_split));
    CHECK(img_split.valid());

    for (const auto &n : rs.pipelineGraph().nodes())
    {
        if (n.kind == Render::GraphNodeKind::SobelEdge)
        {
            rs.pipelineGraph().setSoloNode(n.id);
            break;
        }
    }
    Image img_solo;
    CHECK(te.capture(img_solo));
    CHECK(img_solo.valid());
    CHECK(img_solo.meanAbsDifference(img_split) > 0.005f);
    rs.pipelineGraph().setSoloNode(0);
}

TEST_GPU(pipeline_graph_gpu, ping_pong_rt_pooling_and_node_params_drive_gpu)
{
    if (!g_available) return;

    TestEngine te;
    CHECK(te.init(192, 128, false, false));

    te.addCamera(Math::Vec3(0.0f, 1.4f, 4.2f), Math::Vec3(0.0f, 0.4f, 0.0f), 48.0f);
    te.addDirectionalLight(Math::normalize(Math::Vec3(-0.4f, -0.7f, -0.5f)),
                           Math::Color(1.0f, 0.96f, 0.90f, 1.0f), 3.8f);

    auto hero_m = std::make_shared<ModelData>();
    hero_m->meshes.push_back(Procedural::makeSphere(0.85f, 32, 16));
    hero_m->meshes[0].material_index = 0;
    MaterialData hm;
    hm.name = "bright_orb";
    hm.base_color_factor = Math::Color(0.85f, 0.45f, 0.20f, 1.0f);
    hm.emissive_factor = Math::Color(2.2f, 1.1f, 0.3f, 1.0f);
    hm.metallic_factor = 0.8f;
    hm.roughness_factor = 0.2f;
    hero_m->materials.push_back(hm);
    te.addMesh(hero_m, Math::Vec3(0.0f, 0.55f, 0.0f), 1.0f, "orb");

    Render::RenderSystem &rs = te.engine.render();
    rs.settings().use_pipeline_graph = true;
    rs.settings().framegraph = true;

    // 1. Verify Ping-Pong RT register allocation on 4-stage full-screen chain (RetroCyberCrt):
    //    keep_node_textures=false -> strictly 2 pooled RTs; keep_node_textures=true -> 4 RTs;
    //    both must produce bit-identical pixels!
    rs.pipelineGraph().loadPreset(Render::PipelinePreset::RetroCyberCrt);
    rs.settings().pipeline_graph_keep_node_textures = false;
    Image img_pooled;
    CHECK(te.capture(img_pooled));
    CHECK_EQ(rs.pipelineGraph().lastPeakTransientTargets(), 2u);

    rs.settings().pipeline_graph_keep_node_textures = true;
    Image img_retained;
    CHECK(te.capture(img_retained));
    CHECK_EQ(rs.pipelineGraph().lastPeakTransientTargets(), 4u);
    CHECK(img_pooled.maxAbsDifference(img_retained) == 0.0f);
    rs.settings().pipeline_graph_keep_node_textures = false;

    // 2. Verify ScenePass Shading mode (Cook-Torrance vs Unlit) & Bloom Intensity drive GPU pixels
    rs.pipelineGraph().loadPreset(Render::PipelinePreset::CinematicPbr);
    Image img_lit;
    CHECK(te.capture(img_lit));

    Render::GraphNode *scn_node = nullptr;
    Render::GraphNode *blm_node = nullptr;
    for (auto &n : rs.pipelineGraph().nodes())
    {
        if (n.kind == Render::GraphNodeKind::ScenePass) scn_node = &n;
        if (n.kind == Render::GraphNodeKind::Bloom) blm_node = &n;
    }
    CHECK(scn_node != nullptr);
    CHECK(blm_node != nullptr);

    if (scn_node)
    {
        scn_node->mode = 2; // Unlit
        Image img_unlit;
        CHECK(te.capture(img_unlit));
        CHECK(img_unlit.meanAbsDifference(img_lit) > 0.004f);
        scn_node->mode = 0;
    }

    if (blm_node)
    {
        blm_node->params.z = 0.0f; // Zero bloom glow
        Image img_no_bloom;
        CHECK(te.capture(img_no_bloom));
        blm_node->params.z = 2.0f; // Strong bloom glow
        Image img_hi_bloom;
        CHECK(te.capture(img_hi_bloom));
        CHECK(img_hi_bloom.averageLuminance() > img_no_bloom.averageLuminance() + 0.005f);
    }

    // 3. Verify TwoWayBlend divider toggle (params.y = 0 hides split line)
    rs.pipelineGraph().loadPreset(Render::PipelinePreset::SplitNeonVsPbr);
    Image img_with_line;
    CHECK(te.capture(img_with_line));
    CHECK_EQ(rs.pipelineGraph().lastPeakTransientTargets(), 3u); // Branching DAG reuses Sobel slot for Blend!
    for (auto &n : rs.pipelineGraph().nodes())
    {
        if (n.kind == Render::GraphNodeKind::TwoWayBlend) n.params.y = 0.0f;
    }
    Image img_no_line;
    CHECK(te.capture(img_no_line));
    CHECK(img_no_line.maxAbsDifference(img_with_line) > 0.05f);
}

TEST_GPU(pipeline_inspector, actual_pass_outputs_across_render_paths)
{
    if (!g_available) return;
    TestEngine te;
    if (!te.init(128, 96)) return;
    te.addCamera({0, 1, 4}, {0, 0, 0});
    te.addDirectionalLight({-1, -1, -1}, Math::Color::white(), 3);
    auto model = std::make_shared<ModelData>();
    model->meshes.push_back(Procedural::makeBox(1, 1, 1));
    te.addMesh(model, {0,0,0}, 1, "object");
    auto &rs = te.engine.render();
    auto &settings = rs.settings();
    auto &pg = rs.pipelineGraph();
    pg.loadPreset(Render::PipelinePreset::CinematicPbr);
    auto custom = std::make_shared<Render::CommandBuffer>("test custom draw");
    custom->clearRenderTarget(true, Math::Color(0.25f, 0.5f, 0.75f), false);
    rs.addCustomCommandBuffer(custom);
    auto readPreview = [&](const Render::PassPreview &pass)
    {
        Image pixels;
        pixels.width = pass.thumbnail->width();
        pixels.height = pass.thumbnail->height();
        pixels.rgba.resize(size_t(pixels.width) * pixels.height * 4);
        auto *device = te.engine.device();
        auto *read = device->createCommandBuffer(RHI::CommandBufferUsage::OneTimeSubmit);
        CHECK(read != nullptr);
        if (read)
        {
            CHECK(read->readImagePixels(pass.thumbnail->color(), 0, 0, pixels.rgba.data(), uint32_t(pixels.rgba.size())));
            device->destroyCommandBuffer(read);
        }
        return pixels;
    };
    for (int path = 0; path < 4; ++path)
    {
        settings.pipeline_mode = path == 3 ? Render::PipelineMode::Custom : Render::PipelineMode::Forward;
        settings.use_pipeline_graph = path == 2;
        settings.framegraph = path == 1;
        rs.inspectPasses(false);
        Image baseline, inspected;
        CHECK(te.capture(baseline));
        rs.inspectPasses(true);
        CHECK(te.capture(inspected));
        CHECK(inspected.meanAbsDifference(baseline) < 0.003f);
        CHECK(!rs.passPreviews().empty());
        bool depth = false, horizontal = false, vertical = false, custom_draw = false;
        for (const auto &pass : rs.passPreviews())
        {
            CHECK(pass.thumbnail && pass.thumbnail->valid());
            if (pass.depth && pass.thumbnail && path < 3 && pass.attachment.find("camera") != std::string::npos)
            {
                const Image pixels = readPreview(pass);
                CHECK(pixels.luminance(0, 0) > 0.9f);
                CHECK(pixels.luminance(pixels.width / 2, pixels.height / 2) < 0.1f);
            }
            depth |= pass.depth;
            horizontal |= pass.pass.find("blurH") != std::string::npos || pass.pass == "bloom_blur_h";
            vertical |= pass.pass.find("blurV") != std::string::npos || pass.pass == "bloom_blur_v";
            custom_draw |= pass.pass == custom->name();
        }
        if (path < 3) CHECK(depth);
        if (path == 1 || path == 2) CHECK(horizontal && vertical);
        if (path == 3) CHECK(custom_draw);
    }

    settings.pipeline_mode = Render::PipelineMode::Forward;
    settings.use_pipeline_graph = true;
    auto editorTarget = rs.createRenderTexture("editor.view", 32, 32, false, false);
    auto editorCommands = std::make_shared<Render::CommandBuffer>("editor independent view");
    editorCommands->setRenderTarget(editorTarget);
    editorCommands->clearRenderTarget(true, Math::Color(0.1f, 0.85f, 0.1f), false);
    rs.setEditorViewCommands(editorCommands);
    auto checkEditorView = [&] {
        size_t count = 0;
        for (const auto &pass : rs.passPreviews())
            if (pass.pass == editorCommands->name())
            {
                ++count;
                CHECK(readPreview(pass).averageChannel(1) > 0.7f);
            }
        CHECK_EQ(count, size_t(1));
    };
    for (uint32_t i = 0; i < uint32_t(Render::PipelinePreset::Count); ++i)
    {
        pg.loadPreset(Render::PipelinePreset(i));
        Image img;
        CHECK(te.capture(img));
        checkEditorView();
        if (i == uint32_t(Render::PipelinePreset::MaterialGlow))
        {
            // The composite attachment is already tone mapped. Its preview and
            // the displayed frame should differ only by half-float rounding.
            Image composite, output;
            for (const auto &pass : rs.passPreviews())
            {
                auto *node = pg.findNode(pass.node);
                if (!node || pass.depth || !pass.thumbnail) continue;
                if (node->kind == Render::GraphNodeKind::HdrComposite) composite = readPreview(pass);
                if (node->kind == Render::GraphNodeKind::ViewportOutput) output = readPreview(pass);
            }
            CHECK(composite.valid() && output.valid());
            CHECK(composite.meanAbsDifference(output) < .001f);
            CHECK(std::abs(output.averageLuminance() - img.averageLuminance()) < .001f);
        }
    }
    for (auto kind : {Render::GraphNodeKind::RayTrace, Render::GraphNodeKind::HybridTrace,
                      Render::GraphNodeKind::CustomCommands, Render::GraphNodeKind::GaussianSplats,
                      Render::GraphNodeKind::CameraCommands})
    {
        pg.clear();
        auto source = pg.addNode(kind, {});
        if (kind == Render::GraphNodeKind::GaussianSplats)
        {
            pg.findNode(source)->asset = assetPath("splats/genesis_gaussians.ply");
            pg.findNode(source)->params.y = 1.0f;
        }
        if (kind == Render::GraphNodeKind::CameraCommands)
        {
            auto overlay = std::make_shared<Render::CommandBuffer>("HUD");
            overlay->drawRect(0, 0, 128, 96, Math::Color(1, 0, 0));
            rs.addCommandBuffer(Render::CameraEvent::Overlay, overlay);
        }
        auto fx = pg.addNode(Render::GraphNodeKind::PostProcess, {});
        pg.findNode(fx)->mode = int(Render::PostEffect::Grayscale);
        auto output = pg.addNode(Render::GraphNodeKind::ViewportOutput, {});
        CHECK(pg.addLink(source, 0, fx, 0));
        CHECK(pg.addLink(fx, 0, output, 0));
        Image img;
        CHECK(te.capture(img));
        checkEditorView();
        CHECK_MSG(rs.pipelineSourceError().empty(), rs.pipelineSourceError().c_str());
        if (kind == Render::GraphNodeKind::HybridTrace || kind == Render::GraphNodeKind::RayTrace ||
            kind == Render::GraphNodeKind::GaussianSplats)
        {
            CHECK(rs.passRoutes().size() == 1);
            if (!rs.passRoutes().empty())
            {
                const auto &r = rs.passRoutes().front();
                CHECK(r.node == source);
                CHECK(r.feature.support != RHI::Support::Unavailable);
                CHECK(r.feature.implementation != RHI::Implementation::None);
                CHECK((r.feature.cause == RHI::Cause::None) == (r.feature.support == RHI::Support::Full));
                CHECK(r.feature.support == RHI::Support::Full || *r.reason());
            }
        }
        else CHECK(rs.passRoutes().empty());
        CHECK(img.averageLuminance() > 0.01f);
        CHECK(std::abs(img.averageChannel(0) - img.averageChannel(2)) < 0.01f);
        bool source_preview = false;
        for (const auto &p : rs.passPreviews()) source_preview |= p.node == source && p.thumbnail;
        CHECK(source_preview);
        if (kind == Render::GraphNodeKind::HybridTrace)
        {
            bool found_normal = false, found_trace = false;
            for (const auto &pass : rs.passPreviews())
            {
                if (pass.pass == "hybrid.gbuffer.normal" && pass.thumbnail)
                {
                    found_normal = true;
                    const Image pixels = readPreview(pass);
                    uint8_t r, g, b, a;
                    pixels.at(pixels.width / 2, pixels.height / 2, r, g, b, a);
                    CHECK(r > 115 && r < 140 && g > 115 && g < 140 && b > 240);
                    CHECK(pixels.luminance(0, 0) < 0.01f);
                }
                found_trace |= pass.attachment == "hybrid.trace";
            }
            CHECK(found_normal && found_trace);
            auto &world = te.engine.world();
            auto move = [&](float x) {
                world.getComponent<ECS::TransformComponent>(world.findEntity("object"))->setPosition({x, 0, 0});
                Image moved;
                CHECK(te.capture(moved));
                CHECK_MSG(rs.pipelineSourceError().empty(), rs.pipelineSourceError().c_str());
                return moved;
            };
            const auto shifted = move(1.2f);
            CHECK(shifted.meanAbsDifference(img) > 0.002f);
            te.addMesh(model, {-1,0,0}, 0.7f, "second");
            const auto pair = move(0);
            const auto shiftedPair = move(1.2f);
            CHECK(shiftedPair.meanAbsDifference(pair) > 0.002f);
            CHECK(move(0).meanAbsDifference(pair) < 0.003f);
        }
    }
    rs.inspectPasses(false);
    Image final_image;
    CHECK(te.capture(final_image));
    CHECK(rs.passPreviews().empty());
}

TEST_GPU(pipeline_inspector, routes_without_previews_and_forward_recovery)
{
    if (!g_available) return;
    TestEngine te;
    if (!te.init(128, 96)) { CHECK(false); return; }
    te.addCamera({0, 1, 4}, {0, 0, 0});
    auto &rs = te.engine.render();
    rs.settings().use_pipeline_graph = true;
    auto &pg = rs.pipelineGraph();
    rs.inspectRoutes(true);
    rs.inspectPasses(false);
    pg.clear();
    const auto source = pg.addNode(Render::GraphNodeKind::HybridTrace, {});
    const auto output = pg.addNode(Render::GraphNodeKind::ViewportOutput, {});
    CHECK(pg.addLink(source, 0, output, 0));
    Image img;
    CHECK(te.capture(img));
    CHECK(rs.passPreviews().empty());
    CHECK(rs.passRoutes().size() == 1);
    if (!rs.passRoutes().empty())
    {
        const auto &route = rs.passRoutes().front();
        CHECK(route.feature.support == RHI::Support::Unavailable && route.node == source);
        CHECK(route.feature.cause == RHI::Cause::SceneInput);
        CHECK(route.feature.implementation == RHI::Implementation::None);
        CHECK(std::string(route.reason()).find("visible indexed mesh") != std::string::npos);
    }
    pg.clear();
    CHECK(te.capture(img));
    CHECK(std::string(rs.stats().requested_pipeline) == "visual_graph");
    CHECK(std::string(rs.stats().effective_pipeline) == "forward");
    CHECK(!rs.stats().pipeline_fallback.empty() && rs.passRoutes().empty());
    CHECK(rs.pipelineSourceError().empty());
    pg.loadPreset(Render::PipelinePreset::CinematicPbr);
    CHECK(te.capture(img));
    CHECK(std::string(rs.stats().effective_pipeline) == "visual_graph");
    CHECK(rs.stats().pipeline_fallback.empty() && rs.passPreviews().empty());
}
