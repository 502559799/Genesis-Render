/*
 * Genesis Render - demo application entry point.
 *
 * Command line:
 *   --backend gl|vulkan|metal  rendering backend (default gl)
 *   --scene NAME               showcase | lua | commandbuffer | empty
 *   --script FILE.lua          attach an extra Lua script (start/tick hooks)
 *   --lab NAME                 open a feature lab: material | commandbuffer |
 *                              custom | text | inspector
 *   --headless                 hidden window, no presentation (CI friendly)
 *   --frames N                 exit after N frames
 *   --screenshot PATH.png      capture a frame to disk and exit
 *   --showcase DIR             render a labelled set of proof images (headless)
 *   --width / --height         window size (default 1280x720)
 *   --validation               enable backend validation (Vulkan layers,
 *                              GL error checks, Metal API validation)
 *   --no-ui / --no-script      skip ImGui / Lua
 *   --asset-dir PATH           asset root (default: GENESIS_ASSET_DIR)
 *   --selftest                 drive every scene / panel / interaction path
 *                              for a few frames and exit (non-zero on errors)
 *   --tour                     scripted walkthrough of the features (~16 s)
 *   --record DIR               save every frame to DIR/frame_NNNN.png with a
 *                              fixed time step (--record-fps, default 15);
 *                              with --tour records the whole walkthrough
 */
#include "demo_app.hpp"

#include "foundation_layer/genesis_log.hpp"
#include "resource/procedural_mesh.hpp"
#include "resource/resource_types.hpp"

#include <sys/stat.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#endif

using namespace Genesis;
using Demo::DemoOptions;

namespace
{
    void printUsage()
    {
        std::printf(
            "usage: genesis_demo [--backend gl|vulkan|metal|webgpu] [--scene NAME] [--package FILE.gpkg]\n"
            "                    [--script file.lua|file.js] [--model FILE.glb|FILE.gltf]\n"
            "                    [--lab model|material|commandbuffer|custom|text|inspector|physics|gaussian|package|game|animation|animation3d|particles|raytracing|media|codec|apis|framegraph|profiler|filesystem|import]\n"
            "                    [--splat FILE.ply|FILE.splat|FILE.spz] [--gaussian-compute auto|cpu|gpu]\n"
            "                    [--reimport-all] [--import-asset res://PATH]\n"
            "                    [--headless] [--frames N] [--screenshot out.png] [--showcase DIR]\n"
            "                    [--width W] [--height H] [--validation] [--no-ui] [--no-script]\n"
            "                    [--asset-dir DIR] [--selftest] [--tour] [--record DIR [--record-fps F]]\n"
            "                    [--hybrid-compare] [--hybrid-center-x OFFSET] [--disable-hybrid-effect shadows|ao|reflections|gi|denoise] (repeatable)\n"
            "                    [--fixed-dt SECONDS]  deterministic simulation/capture time step\n"
            "\n"
            "  scenes   showcase       C++ scene: models, material library, labels, monitor\n"
            "           lua            scene built entirely by assets/scripts/scene_builder.lua\n"
            "           commandbuffer  showcase + assets/scripts/commandbuffer_demo.lua\n"
            "           physics        rigid bodies / colliders / hinge playground\n"
            "           game           Cascade physics mini-game loaded from a .gpkg package\n"
            "           gaussian       3D gaussian splat viewer\n"
            "           package        scene loaded from a .gpkg package\n"
            "           animation      2D sprite sheets + 3D compute vertex animation\n"
            "           animation3d    keyframes, AnimationTree, skinning, root motion and ragdoll\n"
            "           particles      deterministic 3D particle emitters, collision and transparency\n"
            "           raytracing     GPU compute ray tracer page\n"
            "           hybrid_rt      shared-mesh GBuffer + BVH shadows/RTAO/reflections + denoise\n"
            "           flappy_bird    deterministic multi-backend CommandBuffer mini-game\n"
            "           gomoku         15x15 human-vs-AI board game\n"
            "           media          libavcodec video + SDL audio playback\n"
            "           result         GLB PBR viewer + four reference spheres (default)\n"
            "           framegraph     dynamic FrameGraph pipeline: shadows/SSAO/Bloom + Lit/SSS/Cloth/Unlit\n"
            "           webgpu         backend-parity validation scene (GLB + all material models)\n"
            "           vision         macOS camera + MediaPipe 7-model vision + gesture/face particle FX\n"
            "           audio          Godot-style AudioServer + MP3/DSP/2D/3D spatial + audio-reactive particles\n"
            "           asset_pipeline Godot-style runtime Asset Pipeline + FileSystem & Import verification stage\n"
            "           ai_studio      AI Native chat-to-scene studio (LLM + .scene.json)\n"
            "           graph_studio   Visual drag-and-drop node graph pipeline editor\n"
            "           empty          camera, sun and sky only\n"
            "  --audio FILE.mp3|FILE.wav                   load audio file into Audio Studio (--scene audio)\n"
            "  --audio-preset 0..6                         select built-in audio track preset\n"
            "  --vision-effect gesture|face|both           select particle effect mode for --scene vision\n"
            "  --vision-source auto|camera|photo|synthetic select video input source for --scene vision\n"
            "  --vision-photo  fist|palm|four|victory|pointing|thumb_up|portrait|lenna|FILE\n"
            "  --vision-pose   auto|fist|palm|fire|blink   select synthetic studio actor pose\n"
            "  --vision-backend mediapipe|apple            select vision inference backend\n"
            "  --ai-prompt TEXT                            generate & load a scene from TEXT when starting ai_studio\n"
            "  --graph-preset NAME                         pbr | split | dreamy | cyber | path/to/file.graph.json\n"
            "  --showcase DIR  headless: render labelled PNGs that each isolate one capability\n");
    }

    DemoOptions parseArgs(int argc, char **argv, bool &exit_now, bool &parse_error)
    {
        DemoOptions o;
        exit_now = false;
        parse_error = false;
        bool scene_explicit = false;
        for (int i = 1; i < argc; ++i)
        {
            std::string a = argv[i];
            auto next = [&](const char *fallback) -> std::string { return (i + 1 < argc) ? argv[++i] : fallback; };
            if (a == "--backend")
            {
                std::string v = next("gl");
                if (v == "vulkan" || v == "vk") o.backend = RHI::BackendType::Vulkan;
                else if (v == "metal" || v == "mtl") o.backend = RHI::BackendType::Metal;
                else if (v == "webgpu" || v == "wgpu" || v == "web") o.backend = RHI::BackendType::WebGPU;
                else if (v == "gl" || v == "opengl") o.backend = RHI::BackendType::OpenGL;
                else
                {
                    GEN_LOG_ERROR("unknown backend '%s' (expected gl | vulkan | metal | webgpu)", v.c_str());
                    parse_error = exit_now = true;
                }
            }
            else if (a == "--headless") o.headless = true;
            else if (a == "--validation") o.validation = true;
            else if (a == "--no-ui") o.enable_ui = false;
            else if (a == "--no-script") o.enable_script = false;
            else if (a == "--frames") o.frames = (uint32_t)std::atoi(next("0").c_str());
            else if (a == "--width") o.width = (uint32_t)std::atoi(next("1280").c_str());
            else if (a == "--height") o.height = (uint32_t)std::atoi(next("720").c_str());
            else if (a == "--screenshot") o.screenshot = next("");
            else if (a == "--showcase") o.showcase_dir = next("docs/images");
            else if (a == "--asset-dir") o.asset_dir = next(GENESIS_ASSET_DIR);
            else if (a == "--script") o.script = next("");
            else if (a == "--package") o.package = next("");
            else if (a == "--model") o.model = next("");
            else if (a == "--splat")
            {
                o.splat = next("");
                if (o.splat.empty()) { GEN_LOG_ERROR("--splat requires a file"); parse_error = exit_now = true; }
                if (!scene_explicit) o.scene = Demo::SceneKind::Gaussian;
            }
            else if (a == "--gaussian-compute")
            {
                const auto value = next("");
                if (value == "auto") o.gaussian_compute = Render::GaussianComputeMode::Auto;
                else if (value == "cpu") o.gaussian_compute = Render::GaussianComputeMode::Cpu;
                else if (value == "gpu") o.gaussian_compute = Render::GaussianComputeMode::Gpu;
                else { GEN_LOG_ERROR("--gaussian-compute expects auto, cpu or gpu"); parse_error = exit_now = true; }
            }
            else if (a == "--lab") o.lab = next("");
            else if (a == "--reimport-all") o.reimport_all_on_start = true;
            else if (a == "--import-asset") o.import_asset_on_start = next("");
            else if (a == "--ai-prompt") o.ai_prompt = next("");
            else if (a == "--graph-preset") o.graph_preset = next("");
            else if (a == "--selftest") o.selftest = true;
            else if (a == "--tour") o.tour = true;
            else if (a == "--record") o.record_dir = next("");
            else if (a == "--record-fps") o.record_fps = (float)std::atof(next("15").c_str());
            else if (a == "--fixed-dt") o.fixed_delta_time = (float)std::atof(next("0").c_str());
            else if (a == "--hybrid-center-x")
            {
                const auto value = next("");
                char *end = nullptr;
                o.hybrid_center_x = std::strtof(value.c_str(), &end);
                if (end == value.c_str() || *end || !std::isfinite(o.hybrid_center_x) ||
                    std::fabs(o.hybrid_center_x) > 0.8f)
                {
                    GEN_LOG_ERROR("hybrid center offset must be between -0.8 and 0.8");
                    parse_error = exit_now = true;
                }
            }
            else if (a == "--hybrid-compare") o.hybrid_settings.compare_raster = true;
            else if (a == "--disable-hybrid-effect")
            {
                const auto name = next("");
                auto &settings = o.hybrid_settings;
                if (name == "shadows") settings.shadows = false;
                else if (name == "ao") settings.ambient_occlusion = false;
                else if (name == "reflections") settings.reflections = false;
                else if (name == "gi") settings.diffuse_gi = false;
                else if (name == "denoise") settings.denoise = false;
                else
                {
                    GEN_LOG_ERROR("unknown hybrid effect '%s'", name.c_str());
                    parse_error = exit_now = true;
                }
            }
            else if (a == "--scene")
            {
                scene_explicit = true;
                std::string v = next("result");
                if (!Demo::sceneFromName(v, o.scene))
                    GEN_LOG_WARN("unknown scene '%s' (showcase | lua | commandbuffer | physics | game | gaussian | package | animation | raytracing | hybrid_rt | flappy_bird | gomoku | media | result | vision | audio | asset_pipeline | video_sprite | empty)", v.c_str());
            }
            else if (a == "--audio" || a == "--audio-file")
            {
                o.audio_options.initial_audio_path = next("");
                if (!scene_explicit) o.scene = Demo::SceneKind::Audio;
            }
            else if (a == "--audio-preset")
            {
                o.audio_options.preset_index = std::atoi(next("0").c_str());
                if (!scene_explicit) o.scene = Demo::SceneKind::Audio;
            }
            else if (a == "--vision-effect" || a == "--vision-mode")
            {
                std::string v = next("both");
                if (v == "gesture" || v == "hand" || v == "hands")
                    o.vision_options.effect = Vision::VisionEffectMode::Gesture;
                else if (v == "face" || v == "expression" || v == "expressions")
                    o.vision_options.effect = Vision::VisionEffectMode::Face;
                else
                    o.vision_options.effect = Vision::VisionEffectMode::Both;
            }
            else if (a == "--vision-source")
            {
                std::string v = next("auto");
                if (v == "camera" || v == "webcam" || v == "live")
                    o.vision_options.source = Demo::VisionInputMode::LiveCamera;
                else if (v == "photo" || v == "image" || v == "sample")
                    o.vision_options.source = Demo::VisionInputMode::PhotoBenchmark;
                else if (v == "synthetic" || v == "actor" || v == "pattern")
                    o.vision_options.source = Demo::VisionInputMode::SyntheticActor;
                else
                    o.vision_options.source = Demo::VisionInputMode::Auto;
            }
            else if (a == "--vision-photo")
            {
                o.vision_options.photo_preset = next("fist");
                o.vision_options.source = Demo::VisionInputMode::PhotoBenchmark;
            }
            else if (a == "--vision-pose")
            {
                std::string v = next("auto");
                o.vision_options.source = Demo::VisionInputMode::SyntheticActor;
                if (v == "fist" || v == "gather")
                    o.vision_options.pose = Vision::SyntheticPoseMode::ClosedFist;
                else if (v == "palm" || v == "open" || v == "spread")
                    o.vision_options.pose = Vision::SyntheticPoseMode::OpenPalm;
                else if (v == "fire" || v == "mouth")
                    o.vision_options.pose = Vision::SyntheticPoseMode::MouthFire;
                else if (v == "blink" || v == "notes" || v == "wink")
                    o.vision_options.pose = Vision::SyntheticPoseMode::EyeBlinkNotes;
                else
                    o.vision_options.pose = Vision::SyntheticPoseMode::AutoChoreography;
            }
            else if (a == "--vision-backend")
            {
                std::string v = next("mediapipe");
                if (v == "apple" || v == "native")
                    o.vision_options.backend = Vision::VisionBackend::AppleVision;
                else
                    o.vision_options.backend = Vision::VisionBackend::MediaPipeTFLite;
            }
            else if (a == "--help" || a == "-h")
            {
                printUsage();
                exit_now = true;
            }
            else GEN_LOG_WARN("unknown argument '%s' (see --help)", a.c_str());
        }
        if (!o.package.empty() && !scene_explicit) o.scene = Demo::SceneKind::Package;
        if (!o.screenshot.empty() && o.frames == 0) o.frames = 3;
        return o;
    }

    //======================================================================
    // --showcase: a reproducible set of proof images, one per capability.
    //
    // Each shot renders offscreen (RenderSystem::renderAndCapture) and is
    // written to docs/images/<backend>_<name>.png by the engine's own PNG
    // writer, so the artefacts are produced by the code under test.
    //======================================================================
    struct ShowcaseRig
    {
        Engine engine;
        bool ok = false;

        bool init(const DemoOptions &options, uint32_t w, uint32_t h)
        {
            EngineConfig cfg;
            cfg.app_name = "genesis-showcase";
            cfg.asset_dir = options.asset_dir;
            cfg.width = w;
            cfg.height = h;
            cfg.backend = options.backend;
            cfg.headless = true;
            cfg.enable_ui = false;
            cfg.enable_script = false;
            cfg.vsync = false;
            cfg.max_frames = 0;
            ok = engine.initialize(cfg);
            return ok;
        }

        void addModel(const std::shared_ptr<ModelData> &model, const Math::Vec3 &pos, float scale,
                      const std::string &name)
        {
            ECS::World &world = engine.world();
            ECS::Entity e = world.createEntity(name);
            ECS::TransformComponent t;
            t.position = pos;
            t.scale = Math::Vec3(scale);
            world.addComponent<ECS::TransformComponent>(e, t);
            ECS::MeshComponent m;
            m.model = model;
            m.pick_id = e.id + 1;
            world.addComponent<ECS::MeshComponent>(e, m);
            std::vector<uint32_t> gpu = engine.render().scene().uploadModel(*model, name);
            Render::RenderSystem::EntityMeshBinding binding;
            binding.entity = e;
            binding.mesh_indices = gpu;
            engine.render().bindEntityMeshes(binding);
        }

        void addCamera(const Math::Vec3 &pos, const Math::Vec3 &target, float fov)
        {
            ECS::World &world = engine.world();
            ECS::Entity e = world.createEntity("camera");
            ECS::TransformComponent t;
            t.position = pos;
            t.rotation = Math::Quat::lookRotation(target - pos, Math::Vec3(0, 1, 0));
            world.addComponent<ECS::TransformComponent>(e, t);
            ECS::CameraComponent cam;
            cam.fov_degrees = fov;
            cam.near_plane = 0.05f;
            cam.far_plane = 200.0f;
            world.addComponent<ECS::CameraComponent>(e, cam);
        }

        void addDirectional(const Math::Vec3 &dir, float intensity, const Math::Color &color)
        {
            ECS::World &world = engine.world();
            ECS::Entity e = world.createEntity("sun");
            ECS::TransformComponent t;
            t.rotation = Math::Quat::lookRotation(dir, Math::Vec3(0, 1, 0));
            world.addComponent<ECS::TransformComponent>(e, t);
            ECS::LightComponent l;
            l.type = ECS::LightType::Directional;
            l.color = color;
            l.intensity = intensity;
            world.addComponent<ECS::LightComponent>(e, l);
        }

        void addPoint(const Math::Vec3 &pos, float intensity, const Math::Color &color)
        {
            ECS::World &world = engine.world();
            ECS::Entity e = world.createEntity("point");
            ECS::TransformComponent t;
            t.position = pos;
            world.addComponent<ECS::TransformComponent>(e, t);
            ECS::LightComponent l;
            l.type = ECS::LightType::Point;
            l.color = color;
            l.intensity = intensity;
            l.range = 20.0f;
            world.addComponent<ECS::LightComponent>(e, l);
        }

        // `per_frame` re-records per-frame content (debug lines) before every frame.
        bool shoot(const std::string &path, const std::function<void()> &per_frame = nullptr)
        {
            for (int i = 0; i < 2; ++i) // settle transforms / IBL
            {
                if (per_frame) per_frame();
                engine.tick();
            }
            if (per_frame) per_frame();
            if (!engine.saveScreenshot(path))
            {
                GEN_LOG_ERROR("[showcase] failed to write %s", path.c_str());
                return false;
            }
            GEN_LOG_INFO("[showcase] wrote %s", path.c_str());
            return true;
        }
    };

    // Standard "material grid" scene: 6 columns of increasing metallic x
    // 4 rows of decreasing roughness, one directional light.  This is the
    // classic PBR proof image and it is fully procedural (no downloaded asset).
    void buildMaterialGridScene(ShowcaseRig &rig, const DemoOptions &options, bool with_ibl)
    {
        ModelData grid = Procedural::makeMaterialGrid(6, 4, 1.15f, 0.45f);
        rig.addModel(std::make_shared<ModelData>(grid), Math::Vec3(0, 0, 0), 1.0f, "material_grid");
        rig.addCamera(Math::Vec3(0, 0.4f, 7.2f), Math::Vec3(0, 0, 0), 42.0f);
        rig.addDirectional(Math::normalize(Math::Vec3(-0.45f, -0.55f, -0.7f)), 3.2f, Math::Color(1, 0.97f, 0.92f));

        Render::RenderSettings &s = rig.engine.render().settings();
        s.show_skybox = false;
        s.ambient_color = Math::Color(0.02f, 0.02f, 0.03f);
        s.ambient_intensity = 1.0f;
        s.tonemap_mode = Render::TonemapMode::Aces;
        s.exposure = 1.15f;
        s.gamma = 2.2f;
        s.use_ibl = with_ibl;
        s.frustum_culling = true;
        if (with_ibl)
        {
            Render::RenderSystem::IblBakeSettings cfg;
            cfg.cubemap_size = 128;
            cfg.irradiance_size = 32;
            cfg.prefiltered_size = 128;
            cfg.brdf_lut_size = 128;
            cfg.prefilter_samples = 128;
            std::string hdr = ResourceIO::joinPath(options.asset_dir, "textures/sky_equirect.hdr");
            bool baked = ResourceIO::fileExists(hdr) ? rig.engine.render().bakeIBL(hdr, cfg)
                                                     : rig.engine.render().bakeProceduralIBL(cfg);
            if (!baked) GEN_LOG_ERROR("[showcase] IBL bake failed");
        }
    }

    int runShowcase(const DemoOptions &options)
    {
        const std::string &dir = options.showcase_dir;
        const std::string be = options.backend == RHI::BackendType::Vulkan ? "vk" : options.backend == RHI::BackendType::Metal ? "mtl" : "gl";
        auto path = [&](const std::string &name) { return ResourceIO::joinPath(dir, be + "_" + name + ".png"); };
        int failures = 0;

        //--------------------------------------------------------------
        // 1-4: PBR material grid under the two direct-light BRDF models,
        //      with and without image based lighting.
        //--------------------------------------------------------------
        {
            struct Variant { const char *name; Render::ShadingMode shading; bool ibl; };
            const Variant variants[] = {
                {"pbr_grid_cook_torrance_direct", Render::ShadingMode::CookTorrance, false},
                {"pbr_grid_blinn_phong_direct", Render::ShadingMode::BlinnPhong, false},
                {"pbr_grid_cook_torrance_ibl", Render::ShadingMode::CookTorrance, true},
                {"pbr_grid_blinn_phong_ibl", Render::ShadingMode::BlinnPhong, true},
            };
            for (const Variant &v : variants)
            {
                ShowcaseRig rig;
                if (!rig.init(options, 512, 384)) { ++failures; continue; }
                buildMaterialGridScene(rig, options, v.ibl);
                rig.engine.render().settings().shading_mode = v.shading;
                if (!rig.shoot(path(v.name))) ++failures;
            }
        }

        //--------------------------------------------------------------
        // 5-7: tone mapping operators on the same scene
        //--------------------------------------------------------------
        {
            struct Tone { const char *name; Render::TonemapMode mode; float exposure; };
            const Tone tones[] = {
                {"tonemap_none", Render::TonemapMode::None, 1.0f},
                {"tonemap_reinhard", Render::TonemapMode::Reinhard, 1.6f},
                {"tonemap_aces", Render::TonemapMode::Aces, 1.15f},
            };
            for (const Tone &t : tones)
            {
                ShowcaseRig rig;
                if (!rig.init(options, 512, 384)) { ++failures; continue; }
                buildMaterialGridScene(rig, options, true);
                rig.engine.render().settings().tonemap_mode = t.mode;
                rig.engine.render().settings().exposure = t.exposure;
                if (!rig.shoot(path(t.name))) ++failures;
            }
        }

        //--------------------------------------------------------------
        // 8: skybox + HDR environment (procedural gradient fallback or the
        //    baked cubemap, whichever the asset dir provides)
        //--------------------------------------------------------------
        {
            ShowcaseRig rig;
            if (rig.init(options, 512, 384))
            {
                buildMaterialGridScene(rig, options, true);
                Render::RenderSettings &s = rig.engine.render().settings();
                s.show_skybox = true;
                s.sky_mode = Render::SkyMode::Cubemap;
                s.env_intensity = 0.55f;
                if (!rig.shoot(path("skybox_ibl_env"))) ++failures;
            }
            else ++failures;
        }

        //--------------------------------------------------------------
        // 9: wireframe + debug gizmos (RHI push constant path)
        //--------------------------------------------------------------
        {
            ShowcaseRig rig;
            if (rig.init(options, 512, 384))
            {
                buildMaterialGridScene(rig, options, false);
                rig.engine.render().settings().wireframe = false;
                Render::RenderSystem &rs = rig.engine.render();
                auto gizmos = [&rs]()
                {
                    rs.drawBox(Math::AABB{Math::Vec3(-3.6f, -2.0f, -0.6f), Math::Vec3(3.6f, 2.0f, 0.6f), true},
                               Math::Color(1.0f, 0.85f, 0.2f));
                    rs.drawSphere(Math::Vec3(0, 0, 0), 2.6f, Math::Color(0.3f, 1.0f, 0.6f), 28);
                };
                if (!rig.shoot(path("debug_gizmos"), gizmos)) ++failures;
            }
            else ++failures;
        }

        //--------------------------------------------------------------
        // 10-12: imported models (glTF / GLB / FBX) close-ups
        //--------------------------------------------------------------
        {
            struct ModelShot { const char *file; const char *name; float scale; Math::Vec3 cam; };
            const ModelShot shots[] = {
                {"models/result.glb", "model_glb_result", 2.2f, Math::Vec3(1.8f, 1.0f, 2.6f)},
                {"models/result (1).glb", "model_glb_result_1", 2.2f, Math::Vec3(1.8f, 1.0f, 2.6f)},
                {"models/DamagedHelmet.glb", "model_glb_damaged_helmet", 1.0f, Math::Vec3(0, 0.1f, 3.2f)},
                {"models/genesis_sphere.glb", "model_glb_sphere", 1.0f, Math::Vec3(0, 0.2f, 3.4f)},
                {"models/genesis_test_cube.fbx", "model_fbx_cube", 1.6f, Math::Vec3(1.4f, 1.1f, 2.6f)},
                {"models/genesis_test_sphere.fbx", "model_fbx_sphere", 1.6f, Math::Vec3(1.2f, 0.9f, 2.6f)},
                {"models/genesis_torus.gltf", "model_gltf_torus", 1.0f, Math::Vec3(0, 1.4f, 3.6f)},
                {"models/genesis_cube_textured.gltf", "model_gltf_textured_cube", 1.0f, Math::Vec3(1.6f, 1.4f, 3.0f)},
            };
            for (const ModelShot &shot : shots)
            {
                std::string full = ResourceIO::joinPath(options.asset_dir, shot.file);
                if (!ResourceIO::fileExists(full))
                {
                    GEN_LOG_WARN("[showcase] missing asset %s - skipped", full.c_str());
                    continue;
                }
                ShowcaseRig rig;
                if (!rig.init(options, 384, 384)) { ++failures; continue; }
                std::shared_ptr<ModelData> model = ResourceIO::loadModel(full);
                if (!model) { ++failures; continue; }
                rig.addModel(model, Math::Vec3(0, 0, 0), shot.scale, shot.name);
                rig.addCamera(shot.cam, Math::Vec3(0, 0, 0), 45.0f);
                rig.addDirectional(Math::normalize(Math::Vec3(-0.5f, -0.45f, -0.75f)), 3.5f, Math::Color(1, 0.98f, 0.94f));
                rig.addPoint(Math::Vec3(2.2f, 1.6f, 2.0f), 14.0f, Math::Color(0.45f, 0.7f, 1.0f));
                Render::RenderSettings &s = rig.engine.render().settings();
                s.show_skybox = true;
                s.sky_mode = Render::SkyMode::Procedural;
                s.env_intensity = 0.25f;
                s.use_ibl = false;
                s.ambient_color = Math::Color(0.03f, 0.035f, 0.05f);
                s.ambient_intensity = 1.0f;
                s.tonemap_mode = Render::TonemapMode::Aces;
                s.exposure = 1.25f;
                s.gamma = 2.2f;
                if (!rig.shoot(path(shot.name))) ++failures;
            }
        }

        GEN_LOG_INFO("[showcase] done: %d failure(s), images in %s/", failures, dir.c_str());
        return failures == 0 ? 0 : 1;
    }

#if defined(__EMSCRIPTEN__)
    //======================================================================
    // Browser main loop.
    //
    // emscripten_set_main_loop_arg(..., simulate_infinite_loop=1) unwinds the
    // native call stack out of main(), so the DemoApp / timer must live on the
    // heap (not in main()'s frame, whose C++ locals are destroyed during that
    // unwind).  The browser drives frames from requestAnimationFrame, and the
    // WebGPU async callbacks are pumped with emscripten_sleep (Asyncify) inside
    // the RHI rather than a blocking busy loop.
    //======================================================================
    struct WebDemoContext
    {
        Demo::DemoApp *app = nullptr;
        Platform::Timer timer;
    };

    // Build JS source as ordinary C++ strings (avoids EM_ASM preprocessor
    // argument splitting on the commas inside JS object literals) and execute.
    inline std::string webJsQuote(const std::string &s)
    {
        std::string out = "\"";
        for (char c : s)
        {
            switch (c)
            {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': break;
            default: out += c; break;
            }
        }
        out += "\"";
        return out;
    }

    inline void webEval(const std::string &js) { emscripten_run_script(js.c_str()); }

    void webDemoFrame(void *user)
    {
        WebDemoContext *ctx = static_cast<WebDemoContext *>(user);
        if (!ctx || !ctx->app)
        {
            emscripten_cancel_main_loop();
            return;
        }
        // Mirror the native while-loop body exactly: engine frame first, then
        // demo logic / shortcut handling with the frame delta.
        const bool alive = ctx->app->engine.tick();
        if (!alive)
        {
            webEval("(function(){window.__genesis=window.__genesis||{};"
                    "window.__genesis.alive=false;window.__genesis.stopped=true;})();");
            emscripten_cancel_main_loop();
            return;
        }
        const float dt = static_cast<float>(ctx->timer.tick());
        ctx->app->handleShortcuts();
        ctx->app->tick(ctx->app->options.fixed_delta_time > 0 ? ctx->app->options.fixed_delta_time : dt);

        // Lightweight DOM/JS health hook for headless CDP verification (canvas
        // compositing can be unavailable in new-headless SwiftShader, so tests
        // poll this counter rather than relying on a composited screenshot).
        const unsigned long long n = ctx->app->engine.frameCount();
        char js[768];
        std::snprintf(
            js, sizeof(js),
            "(function(){window.__genesis=window.__genesis||{ready:true};"
            "window.__genesis.alive=true;window.__genesis.frames=%llu;"
            "window.__genesis.dt=%.4f;"
            "if(%llu>1){var l=document.getElementById('loading');"
            "if(l&&!l.classList.contains('hidden')){"
            "var t=document.getElementById('title');if(t)t.textContent='Running';"
            "l.classList.add('hidden');}}})();",
            n, static_cast<double>(dt), n);
        webEval(js);
    }

    int runEmscriptenDemo(DemoOptions options)
    {
        if (options.headless) setenv("SDL_AUDIODRIVER", "dummy", 1);

        // The web build only contains the WebGPU backend and presents to the
        // real #canvas surface (not a headless capture target).
        options.backend = RHI::BackendType::WebGPU;
        options.headless = false;
        options.asset_dir = "/assets"; // MEMFS mount produced by --preload-file
        options.screenshot.clear();
        options.showcase_dir.clear();
        options.record_dir.clear();
        options.frames = 0;
        // Replace the desktop default scene with the asset-light WebGPU parity
        // scene; keep any other scene explicitly selected via Module.arguments.
        if (options.scene == Demo::SceneKind::ResultGlb)
            options.scene = Demo::SceneKind::WebGPUShowcase;

        // Intentionally never deleted: its lifetime is the page's, and it must
        // survive the simulate-infinite-loop stack unwind out of main().
        Demo::DemoApp *app = new Demo::DemoApp();
        app->options = options;
        if (!app->initialize())
        {
            GEN_LOG_ERROR("[web] demo initialisation failed");
            emscripten_run_script(
                "var s=document.getElementById('status');"
                "if(s){s.textContent='Engine initialisation failed - see console.';}");
            return 1;
        }

        WebDemoContext *ctx = new WebDemoContext();
        ctx->app = app;

        std::string device_name;
        if (auto *dev = app->engine.device())
            device_name = dev->info().device_name;
        const std::string dev_js = webJsQuote(device_name);
        webEval(
            "(function(){var d=" + dev_js + ";"
            "window.__genesis={ready:true,alive:true,frames:0,backend:'webgpu',device:d};"
            "console.log('[genesis] WebGPU device:',d);"
            "var st=document.getElementById('status');"
            "if(st)st.textContent='Requesting first frame…';})();");

        // fps<=0 -> browser requestAnimationFrame; simulate_infinite_loop=1.
        emscripten_set_main_loop_arg(webDemoFrame, ctx, 0, 1);
        return 0; // unreachable: main() is unwound by the emscripten runtime
    }
#endif // __EMSCRIPTEN__

} // namespace

//======================================================================
int main(int argc, char **argv)
{
    Logger::instance().setMinLevel(LogLevel::Info);
    Logger::instance().setColorOutput(true);

    bool exit_now = false, parse_error = false;
    DemoOptions options = parseArgs(argc, argv, exit_now, parse_error);
    if (exit_now) return parse_error ? 2 : 0;

#if defined(__EMSCRIPTEN__)
    // The web build only ships the WebGPU backend and presents to #canvas;
    // force it before the backendAvailable() gate (the desktop default is GL).
    options.backend = RHI::BackendType::WebGPU;
    options.headless = false;
#endif

    GEN_LOG_INFO("=== Genesis Render demo (%s backend) ===", RHI::backendTypeName(options.backend));

    if (!RHI::backendAvailable(options.backend))
    {
        GEN_LOG_ERROR("the %s backend is not compiled in for this platform", RHI::backendTypeName(options.backend));
        return 2;
    }

#if defined(__EMSCRIPTEN__)
    // Browser: heap-owned app + requestAnimationFrame main loop; never enters
    // the blocking native while / showcase / record paths below.
    return runEmscriptenDemo(options);
#endif

    if (!options.showcase_dir.empty()) return runShowcase(options);

    Demo::DemoApp app;
    app.options = options;
    if (!app.initialize())
    {
        GEN_LOG_ERROR("demo initialisation failed");
        return 1;
    }

    if (options.selftest)
    {
        int errors = app.selfTest();
        app.shutdown();
        return errors == 0 ? 0 : 4;
    }

    if (!options.record_dir.empty())
    {
        mkdir(options.record_dir.c_str(), 0755);
        const float dt = 1.0f / std::max(1.0f, options.record_fps);
        const uint32_t count = options.frames ? options.frames
                                              : (uint32_t)(Demo::DemoApp::kTourSeconds * std::max(1.0f, options.record_fps));
        for (int i = 0; i < 3; ++i) app.engine.tick(); // IBL bake, script start
        if (options.scene == Demo::SceneKind::Gaussian) app.tick(0.0f);
        uint32_t written = 0;
        for (uint32_t i = 0; i < count; ++i)
        {
            char name[64];
            std::snprintf(name, sizeof(name), "frame_%04u.png", i);
            if (app.engine.saveScreenshot(ResourceIO::joinPath(options.record_dir, name))) ++written;
            app.tick(dt);
        }
        GEN_LOG_INFO("recorded %u frames to %s at %.1f fps", written, options.record_dir.c_str(), options.record_fps);
    }
    else if (!options.screenshot.empty())
    {
        // Warm up (script start, IBL bake, first frames) then capture offscreen.
        Platform::Timer timer;
        for (uint32_t i = 0; i + 1 < options.frames; ++i)
        {
            app.engine.tick();
            app.tick(options.fixed_delta_time > 0.0f ? options.fixed_delta_time : (float)timer.tick());
        }
        if (app.engine.saveScreenshot(options.screenshot))
        {
            if (options.scene == Demo::SceneKind::Gaussian)
            {
                const auto &stats = app.engine.render().lastGaussianStats();
                GEN_LOG_INFO("[3DGS] %s, %zu inputs, %zu submitted %s", stats.used_gpu_compute ? "GPU" : "CPU",
                             stats.total, stats.drawn, stats.diagnostic.c_str());
            }
            GEN_LOG_INFO("screenshot written to %s", options.screenshot.c_str());
        }
        else
            GEN_LOG_ERROR("screenshot capture failed");
    }
    else
    {
        Platform::Timer timer;
        while (app.engine.tick())
        {
            float dt = (float)timer.tick();
            app.handleShortcuts();
            app.tick(options.fixed_delta_time > 0.0f ? options.fixed_delta_time : dt);
        }
    }

    app.shutdown();
    GEN_LOG_INFO("demo finished: %llu frames, %u warnings, %u errors", (unsigned long long)app.engine.frameCount(),
                 Logger::instance().warningCount(), Logger::instance().errorCount());
    return Logger::instance().errorCount() > 0 ? 3 : 0;
}
