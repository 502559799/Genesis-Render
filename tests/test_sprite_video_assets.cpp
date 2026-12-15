/*
 * Genesis Render - video & sequence-frame asset pipeline tests
 */
#include "test_framework.hpp"
#include "test_gpu_utils.hpp"
#include "animation/animation_system.hpp"
#include "assets/asset_pipeline.hpp"
#include "audio/audio_server.hpp"
#include "game/game_ui.hpp"
#include "imgui.h"
#include "reflection/engine_bindings.hpp"
#include "resource/resource_types.hpp"

#include "external/json.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <initializer_list>
#include <string>
#include <thread>
#include <vector>

using namespace Genesis;

namespace
{
    struct TempAssetDir
    {
        std::filesystem::path root;

        TempAssetDir()
        {
            const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
            root = std::filesystem::temp_directory_path() /
                   ("genesis_video_sprite_" + std::to_string(stamp));
            std::error_code ec;
            std::filesystem::create_directories(root, ec);
        }
        ~TempAssetDir()
        {
            std::error_code ec;
            std::filesystem::remove_all(root, ec);
        }
        std::string path(const std::string &rel) const
        {
            return (root / rel).string();
        }
    };

    bool writeSolidPng(const std::string &path, uint8_t r, uint8_t g, uint8_t b)
    {
        std::vector<uint8_t> rgba(64 * 64 * 4);
        for (size_t i = 0; i < rgba.size(); i += 4)
        {
            rgba[i] = r;
            rgba[i + 1] = g;
            rgba[i + 2] = b;
            rgba[i + 3] = 255;
        }
        return ResourceIO::writeImagePNG(path, 64, 64, rgba.data());
    }
} // namespace

TEST(asset_pipeline_sprite, sequence_manifest_imports_atlas_and_descriptor)
{
    TempAssetDir dir;
    std::vector<std::string> frames;
    for (int i = 0; i < 4; ++i)
    {
        const std::string name = "frame_" + std::to_string(i + 1) + ".png";
        CHECK(writeSolidPng(dir.path(name), (uint8_t)(40 + i * 40), 120, 200));
        frames.push_back(name);
    }

    nlohmann::json manifest;
    manifest["format"] = "genesis_sprite_sequence_v1";
    manifest["frames"] = frames;
    manifest["columns"] = 2;
    manifest["rows"] = 2;
    manifest["fps"] = 12.0;
    manifest["loop"] = true;
    const std::string manifest_path = dir.path("demo.sprite.json");
    const std::string manifest_text = manifest.dump(2);
    CHECK(ResourceIO::writeFile(manifest_path, manifest_text.data(), manifest_text.size()));

    Assets::AssetPipeline pipe;
    CHECK(pipe.initialize(dir.root.string(), false));
    const std::string vpath = "res://demo.sprite.json";
    const Assets::AssetRecord *rec = pipe.findAsset(vpath);
    CHECK(rec != nullptr);
    if (!rec) return;
    CHECK(rec->import_type == Assets::ImportResourceType::SpriteSequence);
    CHECK(pipe.reimport(vpath));

    rec = pipe.findAsset(vpath);
    CHECK(rec != nullptr);
    if (!rec) return;
    CHECK(rec->state == Assets::ImportState::UpToDate);
    CHECK(!rec->artifact_path.empty());
    CHECK(rec->artifact_path.size() > 5 &&
          rec->artifact_path.substr(rec->artifact_path.size() - 5) == ".gtex");
    CHECK(!rec->secondary_artifact.empty());

    Assets::GtexContainer gtex;
    CHECK(pipe.loadGtexContainer(vpath, gtex));
    CHECK(gtex.width == 128);
    CHECK(gtex.height == 128);
    CHECK(gtex.layers == 1);
    CHECK(gtex.rgba8_slices.size() == (size_t)128 * 128 * 4);

    std::string seq_text;
    CHECK(ResourceIO::readFileText(rec->secondary_artifact, seq_text));
    const auto seq = nlohmann::json::parse(seq_text);
    CHECK(seq.value("format", "") == "genesis_sprite_sequence_v1");
    CHECK(seq.value("frame_count", 0) == 4);
    CHECK(seq.value("columns", 0) == 2);
    CHECK(seq.value("rows", 0) == 2);
    CHECK(seq.contains("frame_rects") && seq["frame_rects"].size() == 4);
    CHECK(seq.value("atlas", "").size() > 0);

    // A frame dependency change must mark the parent sequence dirty.
    const std::string frame_path = dir.path(frames[0]);
    const auto generation = rec->import_generation;
    CHECK(writeSolidPng(frame_path, 255, 0, 0));
    pipe.pollChanges(true);
    rec = pipe.findAsset(vpath);
    CHECK(rec != nullptr);
    if (rec) CHECK(rec->state == Assets::ImportState::UpToDate && rec->import_generation > generation);
    CHECK(pipe.loadGtexContainer(vpath, gtex));
    CHECK(!gtex.rgba8_slices.empty() && gtex.rgba8_slices[0] == 255);
}

TEST(asset_pipeline_sprite, numbered_frames_auto_group)
{
    TempAssetDir dir;
    for (int i = 1; i <= 3; ++i)
        CHECK(writeSolidPng(dir.path("blast_" + std::to_string(i) + ".png"), 200, 80, 20));

    Assets::AssetPipeline pipe;
    CHECK(pipe.initialize(dir.root.string(), false));
    const std::string vpath = "res://blast_1.png";
    // Numbered frames are still Texture2D by default, but can be imported as
    // a sequence explicitly (the importer discovers its siblings).
    CHECK(pipe.setAssetImportType(vpath, Assets::ImportResourceType::SpriteSequence, false, true));
    const Assets::AssetRecord *rec = pipe.findAsset(vpath);
    CHECK(rec != nullptr);
    if (rec)
    {
        CHECK(rec->import_type == Assets::ImportResourceType::SpriteSequence);
        CHECK(rec->state == Assets::ImportState::UpToDate);
        std::string seq_text;
        if (ResourceIO::readFileText(rec->secondary_artifact, seq_text))
        {
            const auto seq = nlohmann::json::parse(seq_text);
            CHECK(seq.value("frame_count", 0) == 3);
        }
    }
}

TEST(asset_pipeline_video, video_stream_import_descriptor)
{
    CHECK(Assets::defaultImportTypeForPath("media/sample.mp4") == Assets::ImportResourceType::VideoStream);
    Assets::ImportResourceType parsed = Assets::ImportResourceType::Keep;
    CHECK(Assets::parseImportResourceType("video", parsed));
    CHECK(parsed == Assets::ImportResourceType::VideoStream);

    const std::string sample = gpu_test::assetPath("media/sample.mp4");
    CHECK(ResourceIO::fileExists(sample));

    TempAssetDir dir;
    const std::string copy_path = dir.path("sample.mp4");
    std::vector<uint8_t> bytes;
    CHECK(ResourceIO::readFile(sample, bytes) && !bytes.empty());
    CHECK(ResourceIO::writeFile(copy_path, bytes.data(), bytes.size()));

    Assets::AssetPipeline pipe;
    CHECK(pipe.initialize(dir.root.string(), false));
    const std::string vpath = "res://sample.mp4";
    CHECK(pipe.reimport(vpath));
    const Assets::AssetRecord *rec = pipe.findAsset(vpath);
    CHECK(rec != nullptr);
    if (!rec) return;
    CHECK(rec->import_type == Assets::ImportResourceType::VideoStream);
    CHECK(!rec->artifact_path.empty());
    CHECK(rec->artifact_path.size() > 9 &&
          rec->artifact_path.substr(rec->artifact_path.size() - 10) == ".gvid.json");

    std::string vid_text;
    CHECK(ResourceIO::readFileText(rec->artifact_path, vid_text));
    const auto vid = nlohmann::json::parse(vid_text);
    CHECK(vid.value("format", "") == "genesis_imported_video_v1");
    CHECK(vid.contains("info"));
    CHECK(vid.contains("params"));
#if GENESIS_ENABLE_FFMPEG
    CHECK(vid["info"].value("decoded_probe", false));
    CHECK(vid["info"].value("has_audio", false));
#endif
    if (vid["info"].value("decoded_probe", false))
    {
        CHECK(vid["info"].value("width", 0) > 0);
        CHECK(vid["info"].value("height", 0) > 0);
        CHECK(!rec->secondary_artifact.empty());
    }
}

TEST(video_sprite, rtti_component_aliases)
{
    Reflect::registerEngineTypes();
    CHECK(Reflect::findComponent("Video") != nullptr);
    CHECK(Reflect::findComponent("video") != nullptr);
    CHECK(Reflect::findComponent("VideoPlayer") != nullptr);
    CHECK(Reflect::findComponent("SpriteAnimation") != nullptr);
    CHECK(Reflect::findComponent("Sprite") != nullptr);
    CHECK(Reflect::findComponent("FrameAnimation") != nullptr);
    CHECK(Reflect::findComponent("SequenceFrameAnimation") != nullptr);
    CHECK(Reflect::findComponent("SpriteSequence") != nullptr);
    CHECK(Reflect::findComponent("frame_animation") != nullptr);
}

TEST(asset_pipeline_sprite, pattern_range_padding_and_invalid_input)
{
    TempAssetDir dir;
    CHECK(writeSolidPng(dir.path("image_0005.png"), 255, 0, 0));
    CHECK(writeSolidPng(dir.path("image_0006.png"), 0, 255, 0));
    Assets::AssetPipeline pipe;
    const auto file = dir.path("anim.sprite.json");
    auto manifest = [&](const std::string &text) {
        CHECK(ResourceIO::writeFile(file, text.data(), text.size()));
    };
    manifest(R"({"pattern":"image_%04d.png","start":5,"end":6,"padding":2,"fps":18,"loop":false})");
    CHECK(pipe.initialize(dir.root.string(), false));
    CHECK(pipe.reimport(file));
    const auto *rec = pipe.findAsset(file);
    CHECK(rec != nullptr);
    if (!rec) return;
    CHECK(rec->metadata.value("fps", 0) == 18);
    CHECK(!rec->metadata.value("loop", true));
    CHECK(rec->metadata.value("frame_count", 0) == 2);
    Assets::GtexContainer atlas;
    CHECK(pipe.loadGtexContainer(file, atlas));
    CHECK(atlas.width == 136 && atlas.height == 68);
    if (atlas.rgba8_slices.size() >= 136 * 4)
    {
        CHECK(atlas.rgba8_slices[67 * 4] == 255);
        CHECK(atlas.rgba8_slices[68 * 4 + 1] == 255);
    }
    for (const auto *bad : {R"({"pattern":"%s.png","count":2})",
                            R"({"pattern":"image_%04d.png","start":5,"count":3})",
                            R"({"pattern":"image_%04d.png","count":999999999})",
                            R"({"frames":["image_0005.png"],"columns":100000})",
                            R"({"frames":[]})"})
    {
        manifest(bad);
        std::string error;
        CHECK(!pipe.reimport(file, &error));
        CHECK(!error.empty());
    }
}

TEST(video_sprite, sprite_large_steps_reverse_pingpong_and_once)
{
    ECS::SpriteAnimationComponent sp;
    sp.frame_count = 8;
    sp.start_frame = 2;
    sp.end_frame = 6;
    auto step = [&](float dt) { Animation::AnimationSystem::advanceSprite(sp, dt, 10, true); };
    step(100.25f);
    CHECK(sp.frame == 4 && std::fabs(sp.time - 0.05f) < 1e-5f);
    sp.play_mode = ECS::SpritePlayMode::Reverse;
    step(0.25f);
    CHECK(sp.frame == 6);
    sp.play_mode = ECS::SpritePlayMode::PingPong;
    step(100.2f);
    CHECK(sp.frame == 4 && sp.pingpong_dir == -1);
    sp.play_mode = ECS::SpritePlayMode::Once;
    step(20);
    CHECK(sp.frame == 6 && !sp.playing);
    sp.frame_id = 3;
    step(10);
    CHECK(sp.frame == 3);
    sp.speed = 0;
    sp.playing = true;
    step(20);
    CHECK(sp.frame == 3);
    sp.speed = 1;
    sp.end_frame = sp.start_frame;
    sp.play_mode = ECS::SpritePlayMode::PingPong;
    step(100);
    CHECK(sp.frame == 2);
}

TEST_GPU(video_sprite, sequence_descriptor_frame_selection)
{
    gpu_test::TestEngine te;
    if (!te.init(160, 160)) return;
    auto &world = te.engine.world();
    const auto e = world.createEntity("sequence");
    auto &sp = world.addComponent<ECS::SpriteAnimationComponent>(e);
    sp.sequence = gpu_test::assetPath("textures/sequence_demo/demo.sprite.json");
    sp.screen_position = Math::Vec3(0, 0, 0);
    sp.playing = false;
    gpu_test::Image a, b;
    CHECK(te.capture(a));
    CHECK(sp.frame_count == 6);
    sp.frame_id = 5;
    CHECK(te.capture(b));
    CHECK(sp.frame == 5 && te.engine.animation().sprites() == 1);
    CHECK(a.valid() && b.valid() && a.rgba != b.rgba);
    sp.flip_h = true;
    CHECK(te.capture(a));
    CHECK(a.rgba != b.rgba);
}

TEST_GPU(video_sprite, duration_ranges_bounce_and_instance_override)
{
    TempAssetDir dir;
    CHECK(writeSolidPng(dir.path("red.png"), 255, 0, 0));
    const std::string text = R"({"atlas":"red.png","columns":4,"rows":1,"frame_count":4,
                                   "durations":[0.125,0.25,0.5,0.125],"fps":8})";
    const auto descriptor = dir.path("timed.gseq.json");
    CHECK(ResourceIO::writeFile(descriptor, text.data(), text.size()));
    gpu_test::TestEngine te;
    if (!te.init(128, 128)) return;
    auto &w = te.engine.world();
    auto &s = w.addComponent<ECS::SpriteAnimationComponent>(w.createEntity("timed"));
    s.sequence = descriptor;
    s.fps = -1;
    auto step = [&](float dt) { te.engine.animation().update(w, dt); };
    step(1000.125f);
    CHECK(s.frame == 1 && s.time == 0);
    step(0.125f);
    CHECK(s.frame == 1 && s.time == 0.125f);
    s.frame_id = 0;
    s.play_mode = ECS::SpritePlayMode::Reverse;
    step(.125f);
    CHECK(s.frame == 3);
    step(.125f);
    CHECK(s.frame == 2);
    s.start_frame = 1;
    s.play_mode = ECS::SpritePlayMode::PingPong;
    s.pingpong_dir = 1;
    s.frame_id = 1;
    step(1375.875f); // 1000 periods of [1,2,3,2], then start of the reverse leg
    CHECK(s.frame == 2 && s.pingpong_dir == -1);
    step(.5f);
    CHECK(s.frame == 1 && s.pingpong_dir == 1);
    s.play_mode = ECS::SpritePlayMode::Once;
    step(1);
    CHECK(!s.playing && s.frame == 3);
    s.frame_id = 1;
    s.fps = 8;
    s.playing = true;
    step(.125f);
    CHECK(s.frame == 2);
}

TEST_GPU(video_sprite, shared_overlay_order_rotation_and_visibility)
{
    TempAssetDir dir;
    CHECK(writeSolidPng(dir.path("red.png"), 255, 0, 0));
    CHECK(writeSolidPng(dir.path("green.png"), 0, 255, 0));
    gpu_test::TestEngine te;
    if (!te.init(160, 160)) return;
    auto &w = te.engine.world();
    const auto entity = w.createEntity("shared");
    auto &s = w.addComponent<ECS::SpriteAnimationComponent>(entity);
    auto &v = w.addComponent<ECS::VideoComponent>(entity);
    s.texture = dir.path("red.png");
    v.poster = dir.path("green.png");
    s.size = v.size = 96;
    s.columns = s.rows = s.frame_count = 1;
    s.screen_position = v.screen_position = {32, 32, 0};
    gpu_test::Image frame;
    auto red = [&] {
        if (!te.capture(frame) || !frame.valid()) return false;
        uint8_t r, g, b, a;
        frame.at(35, 35, r, g, b, a);
        return r > 200 && g < 20;
    };
    CHECK(!red());
    Animation::AnimationSystem::MediaPreview a, b;
    CHECK(te.engine.animation().mediaPreview(w, entity, a, true));
    CHECK(te.engine.animation().mediaPreview(w, entity, b, false));
    CHECK(a.texture && b.texture && a.texture != b.texture);
    s.z_index = 1;
    CHECK(red());
    s.rotation_degrees = 45;
    CHECK(!red());
    s.rotation_degrees = 0;
    s.tree_visible = false;
    CHECK(!red());
    CHECK(!te.engine.animation().mediaPreview(w, entity, b, false));
    s.tree_visible = true;
    v.tree_visible = false;
    v.z_index = 2;
    CHECK(red());
    CHECK(!te.engine.animation().mediaPreview(w, entity, a, true));
}

TEST_GPU(video_sprite, screen_images_preserve_display_rgb)
{
    TempAssetDir dir;
    const std::string path = dir.path("midtones.png");
    CHECK(writeSolidPng(path, 110, 193, 69)); // pure primaries cannot detect a second gamma conversion
    gpu_test::TestEngine te;
    if (!te.init(192, 64, false, true)) return;
    auto &world = te.engine.world();
    auto &animation = te.engine.animation();
    auto &render = te.engine.render();
    const auto entity = world.createEntity("image");
    auto &sprite = world.addComponent<ECS::SpriteAnimationComponent>(entity);
    auto &video = world.addComponent<ECS::VideoComponent>(entity);
    sprite.texture = video.poster = path;
    sprite.columns = sprite.rows = sprite.frame_count = 1;
    sprite.size = video.size = 64;
    sprite.screen_position = {0, 0, 0};
    video.screen_position = {64, 0, 0};
    // Warm the world path first: an animation-local cache keyed only by
    // filename would reuse the sRGB sampler for subsequent screen draws.
    sprite.screen_space = false;
    video.visible = false;
    gpu_test::Image frame;
    CHECK(te.capture(frame));
    auto worldTexture = render.scene().textures().acquirePath(path, true);
    CHECK(worldTexture.valid() && worldTexture.srgb);
    sprite.screen_space = true;
    video.visible = true;
    te.engine.gameUI().begin();
    te.engine.gameUI().image(path, 128, 0, 64, 64);
    CHECK(te.capture(frame));
    if (!frame.valid()) return;
    Animation::AnimationSystem::MediaPreview image;
    CHECK(animation.mediaPreview(world, entity, image, false));
    CHECK(image.texture != worldTexture.texture);
    for (unsigned x : {32u, 96u, 160u})
    {
        uint8_t r, g, b, a;
        frame.at(x, 32, r, g, b, a);
        CHECK(std::abs(r - 110) <= 2 && std::abs(g - 193) <= 2 && std::abs(b - 69) <= 2);
    }
}

TEST_GPU(video_sprite, screen_media_below_lua_after_post_and_game_ui)
{
    TempAssetDir dir;
    CHECK(writeSolidPng(dir.path("white.png"), 255, 255, 255));
    gpu_test::TestEngine te;
    if (!te.init(144, 80, false, true)) return;
    auto &world = te.engine.world();
    auto &render = te.engine.render();
    auto &settings = render.settings();
    settings.show_skybox = false;
    settings.post_effect = Render::PostEffect::Invert;
    const auto entity = world.createEntity("media");
    auto &sprite = world.addComponent<ECS::SpriteAnimationComponent>(entity);
    auto &video = world.addComponent<ECS::VideoComponent>(entity);
    sprite.texture = video.poster = dir.path("white.png");
    sprite.columns = sprite.rows = sprite.frame_count = 1;
    sprite.size = video.size = 144;
    video.screen_position = {0, 0, 0};
    video.tint = Math::Color::blue();
    sprite.screen_position = {24, 0, 0};
    sprite.tint = Math::Color::red();
    sprite.z_index = video.z_index + 1; // collected before the video, drawn after it
    world.addComponent<ECS::ScriptComponent>(world.createEntity("ui")).inline_code = R"(
        local fx = CommandBuffer.new("effect")
        function start() renderer:addCommandBuffer("after_post", fx) end
        function tick()
            fx:clear()
            fx:drawRect(48, 0, 96, 80, color(0, 1, 0, 1))
            game_ui:begin()
            game_ui:panel(96, 0, 48, 80, color(1, 0, 1, 1), color(0, 0, 0, 0), 0)
        end
    )";

    using Event = Render::CameraEvent;
    auto checkLayers = [&] {
        // Six overlapping bands: each layer must win over all earlier layers.
        render.immediate(Event::AfterPost).drawRect(72, 0, 72, 80, {0, 1, 1, 1});
        render.immediate(Event::Overlay).drawRect(120, 0, 24, 80, {1, 1, 0, 1});
        gpu_test::Image frame;
        CHECK(te.capture(frame));
        CHECK(te.engine.collectScriptErrors().empty());
        CHECK(render.immediate(Event::AfterPost).empty() && render.immediate(Event::Overlay).empty());
        CHECK_EQ(render.stats().batched_quads, 6u); // no duplicate media or event replay
        if (!frame.valid()) return;
        auto pixel = [&](uint32_t x, int red, int green, int blue) {
            uint8_t r, g, b, a;
            frame.at(x, 40, r, g, b, a);
            return std::abs(r - red) < 10 && std::abs(g - green) < 10 && std::abs(b - blue) < 10;
        };
        CHECK(pixel(12, 0, 0, 255));    // video poster
        CHECK(pixel(36, 255, 0, 0));    // sprite
        CHECK(pixel(60, 0, 255, 0));    // injected AfterPost
        CHECK(pixel(84, 0, 255, 255));  // immediate AfterPost
        CHECK(pixel(108, 255, 0, 255)); // GameUI
        CHECK(pixel(132, 255, 255, 0)); // immediate Overlay
    };
    checkLayers();
    auto preview = render.createRenderTexture("game view", 144, 80, false, false);
    CHECK(preview && preview->valid());
    render.setGameViewTarget(preview);
    render.setLogicalViewportSize(144, 80);
    checkLayers();
    render.setGameViewTarget({});
    render.setLogicalViewportSize(0, 0);
    settings.framegraph = true;
    checkLayers();
    settings.framegraph = false;
    settings.use_pipeline_graph = true;
    auto checkGraph = [&](std::initializer_list<Event> events, bool screen_text = false) {
        auto &graph = render.pipelineGraph();
        graph.clear();
        auto source = graph.addNode(Render::GraphNodeKind::ScenePass, {});
        if (screen_text)
        {
            const auto labels = graph.addNode(Render::GraphNodeKind::ScreenText, {});
            CHECK(graph.addLink(source, 0, labels, 0));
            source = labels;
        }
        for (auto event : events)
        {
            const auto layer = graph.addNode(Render::GraphNodeKind::CameraCommands, {});
            graph.findNode(layer)->mode = int(event);
            CHECK(graph.addLink(source, 0, layer, 0));
            source = layer;
        }
        const auto output = graph.addNode(Render::GraphNodeKind::ViewportOutput, {});
        CHECK(graph.addLink(source, 0, output, 0));
        CHECK(graph.compile());
        checkLayers();
    };
    checkGraph({});
    checkGraph({}, true);
    checkGraph({Event::AfterPost});
    checkGraph({Event::Overlay});
    checkGraph({Event::AfterPost, Event::Overlay});
    settings.use_pipeline_graph = false;
    settings.pipeline_mode = Render::PipelineMode::Custom;
    auto custom = std::make_shared<Render::CommandBuffer>();
    custom->clearRenderTarget(true, Math::Color::black(), false);
    render.addCustomCommandBuffer(custom);
    checkLayers();
    render.setSuppressPresentOverlays(true);
    gpu_test::Image hidden;
    CHECK(te.capture(hidden) && hidden.averageLuminance() < 0.01f);
    CHECK_EQ(render.stats().batched_quads, 0u);
    const auto &items = te.engine.animation().screenItems();
    CHECK(items.size() == 2 && items.front().video && !items.back().video);
}

TEST_GPU(video_sprite, screen_media_clear_lifetime_and_editor_canvas)
{
    TempAssetDir dir;
    CHECK(writeSolidPng(dir.path("white.png"), 255, 255, 255));
    gpu_test::TestEngine te;
    if (!te.init(96, 96)) return;
    auto &world = te.engine.world();
    auto &render = te.engine.render();
    auto &animation = te.engine.animation();
    render.settings().show_skybox = false;
    const auto entity = world.createEntity("poster");
    auto &video = world.addComponent<ECS::VideoComponent>(entity);
    video.poster = dir.path("white.png");
    video.screen_position = {0, 0, 0};
    video.size = 96;
    animation.update(world, 0);
    animation.update(world, 0); // the latest update replaces the unrendered snapshot
    render.immediate(Render::CameraEvent::AfterPost).clear();
    render.immediate(Render::CameraEvent::Overlay).clear();
    render.clearCommandBuffers();
    gpu_test::Image image;
    auto capture = [&] { return render.renderAndCapture(world, 0, image.rgba, image.width, image.height); };
    CHECK(capture() && image.averageLuminance() > 0.95f);
    CHECK_EQ(render.stats().batched_quads, 1u);
    CHECK(capture() && image.averageLuminance() < 0.01f); // no new animation update
    CHECK_EQ(animation.screenItems().size(), 1u);

    render.setSuppressPresentOverlays(true);
    render.setPostPresentCallback([](RHI::RHICommandBuffer *, const Render::TargetRef &, void *) {}, nullptr);
    render.setEditorCanvasOnly();
    CHECK(te.engine.tick() && render.stats().editor_skipped_main);
    CHECK_EQ(render.stats().batched_quads, 0u);
    Animation::AnimationSystem::MediaPreview preview;
    CHECK(animation.mediaPreview(world, entity, preview, true) && preview.texture);
    CHECK_EQ(animation.screenItems().size(), 1u);
}

TEST_GPU(video_sprite, world_media_tracks_current_view_transform_and_depth)
{
    TempAssetDir dir;
    const auto red = dir.path("red.png");
    CHECK(writeSolidPng(red, 255, 0, 0));
    gpu_test::TestEngine te;
    if (!te.init(160, 160)) return;
    auto &world = te.engine.world();
    auto &settings = te.engine.render().settings();
    settings.show_skybox = false;
    settings.framegraph = false;
    te.addCamera({0, 0, 4}, {0, 0, 0}, 60);
    const auto camera = world.findEntity("camera");
    const auto e = world.createEntity("media");
    world.addComponent<ECS::TransformComponent>(e);
    auto &sp = world.addComponent<ECS::SpriteAnimationComponent>(e);
    sp.texture = red;
    sp.columns = sp.rows = sp.frame_count = 1;
    sp.size = 1;
    sp.screen_space = false;
    sp.depth_test = true;
    gpu_test::Image img;
    auto redAt = [&](uint32_t x) {
        if (!img.valid()) return false;
        uint8_t r, g, b, a;
        img.at(x, 80, r, g, b, a);
        return r > 150 && g < 30 && b < 30;
    };
    CHECK(te.capture(img) && redAt(80));
    world.getComponent<ECS::TransformComponent>(camera)->setPosition({1, 0, 4});
    // An editor drawScene() has its own view and does not run the main
    // camera's overlay events. Check both targets from the very same frame.
    auto &render = te.engine.render();
    auto target = render.createRenderTexture("media.editor", 160, 160);
    auto view = std::make_shared<Render::CommandBuffer>("media independent view");
    view->setRenderTarget(target);
    view->clearRenderTarget(true, Math::Color(0, 0, 0, 1), true);
    view->setCamera({0, 0, 4}, {0, 0, 0}, 60);
    view->drawScene();
    render.setEditorViewCommands(view);
    CHECK(te.capture(img) && redAt(45) && !redAt(80));
    auto *device = te.engine.device();
    auto *read = device->createCommandBuffer(RHI::CommandBufferUsage::OneTimeSubmit);
    CHECK(read != nullptr);
    if (read)
    {
        CHECK(read->readImagePixels(target->color(), 0, 0, img.rgba.data(), uint32_t(img.rgba.size())));
        device->destroyCommandBuffer(read);
        CHECK(redAt(80) && !redAt(45));
    }
    render.setEditorViewCommands(nullptr);
    world.getComponent<ECS::TransformComponent>(e)->setPosition({1, 0, 0});
    CHECK(te.capture(img) && redAt(80) && !redAt(45));
    world.getComponent<ECS::TransformComponent>(e)->setEulerDegrees(0, 90, 0);
    sp.billboard = false;
    CHECK(te.capture(img) && !redAt(80));
    sp.billboard = true;
    CHECK(te.capture(img) && redAt(80));

    MaterialData green;
    green.base_color_factor = Math::Color(0, 1, 0, 1);
    te.addMesh(Procedural::wrapMesh(Procedural::makeBox(1, 1, 1), green, "green"),
               {1, 0, 1}, 1, "occluder");
    CHECK(te.capture(img) && !redAt(80));
    sp.depth_test = false;
    CHECK(te.capture(img) && redAt(80));
    // The poster uses the same world-space path, even without FFmpeg.
    sp.visible = false;
    auto &video = world.addComponent<ECS::VideoComponent>(e);
    video.screen_space = false;
    video.poster = red;
    video.size = 1;
    settings.framegraph = true;
    video.depth_test = true;
    CHECK(te.capture(img) && !redAt(80));
    video.depth_test = false;
    CHECK(te.capture(img) && redAt(80));
    video.visible = false;
    CHECK(te.capture(img) && !redAt(80));
}

#if GENESIS_ENABLE_FFMPEG
TEST_GPU(video_sprite, live_audio_seek_zero_and_imgui_source_replacement)
{
    gpu_test::TestEngine te;
    if (!te.init(192, 192, true)) return;
    auto &engine = te.engine;
    auto &world = engine.world();
    const auto e = world.createEntity("movie");
    auto &v = world.addComponent<ECS::VideoComponent>(e);
    const auto sample = gpu_test::assetPath("media/sample.mp4");
    const char *external = std::getenv("GENESIS_TEST_VIDEO");
    TempAssetDir tmp;
    const std::string alternate = external && *external ? external : tmp.path("replacement.mp4");
    if (!external || !*external) std::filesystem::copy_file(sample, alternate);
    v.path = sample;
    v.loop = true;
    v.playing = false;
    v.initial_frame = 40;
    v.max_dimension = 160;
    int switches = 0;
    bool replace = false;
    engine.setUiDrawCallback([&](Engine &eng) {
        Animation::AnimationSystem::MediaPreview image;
        if (!eng.animation().mediaPreview(world, e, image, true)) return;
        ImGui::GetForegroundDrawList()->AddImage((ImTextureID)image.texture, {0, 0}, {100, 80});
        if (replace && v.has_video)
        {
            // Same order as dragging a file onto the inspector after the
            // canvas has already recorded its old ImTextureID.
            v.path = v.path == sample ? alternate : sample;
            v.initial_frame = v.frame_id = v.last_frame_id = 0;
            replace = false;
            ++switches;
        }
    });
    auto until = [&](auto ready) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!ready() && v.last_error.empty() && std::chrono::steady_clock::now() < deadline)
        {
            if (!engine.tick()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(4));
        }
        return ready();
    };
    auto peak = [&] {
        float maximum = 0;
        for (auto f : engine.audio().mixFramesToVector(128))
            maximum = std::max(maximum, std::abs(f.left));
        return maximum;
    };
    CHECK(until([&] { return v.has_video; }));
    CHECK(v.width == 160 && v.height == 90 && v.has_audio && v.frame_id == 40);
    CHECK_NEAR(v.position, 40.f / 30, 0.001);
    v.frame_id = 0;
    CHECK(until([&] { return v.position == 0 && v.uploaded_frames >= 2; }));
    CHECK(v.frame_id == 0 && !v.playing);
    const auto id = v.playback_id;
    v.playing = true;
    v.audio_enabled = true;
    CHECK(until([&] { return peak() > .001f; }));
    CHECK(engine.audio().activeVoiceCount() == 1);
    v.audio_enabled = false;
    engine.tick();
    CHECK(engine.audio().activeVoiceCount() == 0 && peak() == 0);
    v.audio_enabled = true;
    CHECK(until([&] { return peak() > .001f; }));
    v.volume = 0;
    engine.tick();
    CHECK(engine.audio().activeVoiceCount() == 0 && peak() == 0);
    v.volume = .5f;
    CHECK(until([&] { return peak() > .001f; }));
    v.tree_visible = false;
    engine.tick();
    CHECK(engine.audio().activeVoiceCount() == 0 && peak() == 0);
    v.tree_visible = true;
    CHECK(until([&] { return engine.audio().activeVoiceCount() == 1; }));
    CHECK(v.playback_id == id);
    v.playing = false;
    engine.tick();
    CHECK(engine.audio().activeVoiceCount() == 0);
    for (int i = 1; i <= 8; ++i)
    {
        replace = true;
        CHECK(until([&] { return switches == i && v.has_video; }));
        CHECK(std::max(v.width, v.height) == 160 && v.last_error.empty());
        if (i == 1)
        {
            v.playing = true;
            v.speed = 2;
            CHECK(until([&] { return v.position > 1.6f; }));
            const auto frames = v.uploaded_frames;
            CHECK(until([&] { return v.position > 2.1f; }));
            CHECK(v.uploaded_frames > frames);
            GEN_LOG_INFO("[VideoTest] replacement %dx%d at %.3fs, %llu uploads, audio=%d",
                         v.width, v.height, v.position, (unsigned long long)v.uploaded_frames, int(v.has_audio));
            v.playing = false;
        }
    }
    engine.setUiDrawCallback({});
    world.clear();
    for (int i = 0; i < 5; ++i) engine.tick();
    CHECK(engine.audio().activeVoiceCount() == 0);
}

TEST_GPU(video_sprite, asynchronous_play_pause_restart_and_release)
{
    gpu_test::TestEngine te;
    if (!te.init(192, 108)) return;
    auto &world = te.engine.world();
    const auto e = world.createEntity("movie");
    auto &v = world.addComponent<ECS::VideoComponent>(e);
    v.path = gpu_test::assetPath("media/sample.mp4");
    v.screen_position = Math::Vec3(0, 0, 0);
    v.size = 192;
    v.speed = 3;
    v.autoplay = v.playing = false;
    auto until = [&](auto ready) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
        while (!ready() && v.last_error.empty() && std::chrono::steady_clock::now() < deadline)
        {
            te.engine.tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return ready();
    };
    CHECK(until([&] { return v.has_video; }));
    CHECK(v.uploaded_frames == 1 && v.width == 320 && v.height == 180);
    gpu_test::Image first, later;
    CHECK(te.capture(first));
    CHECK(first.averageLuminance() > 0.2f);
    v.playing = true;
    CHECK(until([&] { return v.position > 1.3f; }));
    auto serial = v.uploaded_frames;
    CHECK(until([&] { return v.position > 1.9f; }));
    CHECK(v.uploaded_frames > serial);
    CHECK(te.capture(later));
    CHECK(later.valid() && later.rgba != first.rgba);
    v.playing = false;
    for (int i = 0; i < 4; ++i) te.engine.tick();
    serial = v.uploaded_frames;
    for (int i = 0; i < 12; ++i) te.engine.tick();
    CHECK(v.uploaded_frames == serial);
    v.playing = true;
    CHECK(until([&] { return !v.playing; }));
    v.playing = true;
    v.loop = true;
    CHECK(until([&] { return v.position < 1 && v.uploaded_frames > serial; }));
    CHECK(until([&] { return v.position > 2; }));
    CHECK(until([&] { return v.position < 1; }));
    CHECK(v.playing && v.last_error.empty());
    GEN_LOG_INFO("[VideoTest] uploads=%llu, paused uploads=0", (unsigned long long)v.uploaded_frames);
    const auto old_id = v.playback_id;
    world.removeComponent<ECS::VideoComponent>(e);
    auto &replacement = world.addComponent<ECS::VideoComponent>(e);
    replacement.path = gpu_test::assetPath("media/sample.mp4");
    replacement.playing = false;
    te.engine.tick();
    CHECK(replacement.playback_id != old_id && replacement.position == 0);
    replacement.visible = false;
    replacement.path.clear();
    te.engine.tick();
    CHECK(!replacement.decoding && !replacement.has_video && replacement.playback_id == 0);
    CHECK(replacement.uploaded_frames == 0 && replacement.width == 0 && replacement.height == 0);
    world.removeComponent<ECS::VideoComponent>(e);
    for (int i = 0; i < 5; ++i) te.engine.tick();
}
#endif
