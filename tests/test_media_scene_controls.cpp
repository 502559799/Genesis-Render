/*
 * Genesis Render - authored media controls and scene compatibility
 */
#include "test_framework.hpp"
#include "test_gpu_utils.hpp"
#include "external/json.hpp"
#include "reflection/engine_bindings.hpp"
#include "scene/scene_loader.hpp"

using namespace Genesis;

TEST(video_sprite, media_rtti_controls_and_path_reset)
{
    Reflect::registerEngineTypes();
    ECS::VideoComponent v;
    const auto video = Reflect::refRaw(&v);
    CHECK(video.valid());
    if (!video.valid()) return;
    const auto *mode = video.type->findProperty("play_mode");
    CHECK(mode && mode->enum_names.size() == 2);
    CHECK(Reflect::setProperty(video, "play_mode", "loop") && v.loop);
    CHECK(Reflect::setProperty(video, "play_mode", "once") && !v.loop);
    CHECK(Reflect::setProperty(video, "play_audio", true) && v.audio_enabled);
    CHECK(Reflect::setProperty(video, "audio_enabled", false) && !v.audio_enabled);
    CHECK(Reflect::setProperty(video, "volume", 0.25f) && v.volume == 0.25f);
    CHECK(Reflect::setProperty(video, "bus", "Music") && v.bus == "Music");
    CHECK(Reflect::setProperty(video, "max_dimension", 720) && v.max_dimension == 720);
    CHECK(Reflect::setProperty(video, "rotation_degrees", 45.f) && v.rotation_degrees == 45.f);
    CHECK(Reflect::setProperty(video, "z_index", -3) && v.z_index == -3);
    for (const char *name : {"fps", "has_audio", "last_frame_id", "tree_visible"})
    {
        Reflect::Value out;
        CHECK(Reflect::getProperty(video, name, out));
        CHECK(!Reflect::setProperty(video, name, 1));
    }

    CHECK(Reflect::setProperty(video, "path", "one.mp4"));
    CHECK(Reflect::setProperty(video, "initial_frame", 12));
    v.frame_id = v.last_frame_id = 37;
    CHECK(Reflect::setProperty(video, "video_path", "one.mp4"));
    CHECK(v.frame_id == 37 && v.initial_frame == 12);
    CHECK(Reflect::setProperty(video, "frame", 0));
    CHECK(v.frame_id == 0 && v.last_frame_id == 37 && v.initial_frame == 12);
    CHECK(Reflect::setProperty(video, "frame_id", 9) && v.frame_id == 9);
    CHECK(Reflect::setProperty(video, "video", "two.mp4"));
    CHECK(v.path == "two.mp4" && v.initial_frame == 0 && v.frame_id == 0 && v.last_frame_id == 0);

    ECS::SpriteAnimationComponent sp;
    const auto sprite = Reflect::refRaw(&sp);
    for (const char *name : {"sequence", "sequence_animation"})
    {
        const auto *alias = Reflect::findComponent(name);
        CHECK(alias && alias->type == sprite.type);
    }
    CHECK(Reflect::setProperty(sprite, "initial_frame", 2));
    CHECK(sp.initial_frame == 2 && sp.frame == 2 && sp.frame_id == 2);
    sp.last_frame = sp.last_frame_id = 2;
    CHECK(Reflect::setProperty(sprite, "frame_id", 0));
    CHECK(sp.initial_frame == 2 && sp.frame == 0 && sp.last_frame_id == 2);
    CHECK(Reflect::setProperty(sprite, "frame", 3) && sp.frame_id == 3);
    CHECK(Reflect::setProperty(sprite, "sequence_animation", "new.sprite.json"));
    CHECK(sp.sequence == "new.sprite.json" && sp.initial_frame == 0 && sp.frame == 0 && sp.frame_id == 0);
    CHECK(sp.last_frame == 0 && sp.last_frame_id == 0);
    CHECK(Reflect::setProperty(sprite, "z_index", 4) && sp.z_index == 4);
    CHECK(Reflect::setProperty(sprite, "rotation_degrees", -90.f) && sp.rotation_degrees == -90.f);
}

TEST_GPU(video_sprite, media_scene_aliases_and_placement)
{
    gpu_test::TestEngine te;
    if (!te.init(128, 128)) return;
    auto &world = te.engine.world();
    const char *scene = R"({"entities":[
        {"name":"player","components":{
            "video_player":{"video_path":"res://media/sample.mp4","play_audio":true,"volume":0.375,
                "bus":"Music","max_dimension":480,"play_mode":"loop","speed":1.5,"frame_id":7,
                "screen_position":[13,19],"size":234,"rotation_degrees":22.5,"z_index":-4,
                "playing":false,"autoplay":true,"visible":false,"flip_h":true,"keep_aspect":false},
            "sequence_animation":{"sequence":"textures/sequence_demo/demo.sprite.json","frame":3,
                "screen_position":[31,42,1],"size":99,"rotation_degrees":-15,"z_index":5,"flip_v":true}
        }},
        {"name":"alternate","components":{
            "video":{"video":"ext://clip.mp4","audio_enabled":false,"play_audio":true,
                     "max_dimension":-1,"frame":-5,"screen_space":false,"depth_test":true},
            "sequence":{"texture":"builtin:soft","frame_count":8,"play_mode":"pingpong","frame_id":2}
        }},
        {"name":"legacy","components":{
            "sprite":{"texture":"builtin:soft","frame_count":4,"frame":1,"loop":false},
            "sequence_animation":{"sequence":"ignored.sprite.json"}
        }},
        {"name":"short","components":{
            "sequence":"textures/sequence_demo/demo.sprite.json",
            "video":{"path":"media/sample.mp4","initial_frame":13}
        }}
    ]})";
    CHECK(Scene::loadFromText(te.engine, scene, GENESIS_ASSET_DIR).ok);
    auto check = [&]() {
        const auto player = world.findEntity("player");
        const auto *v = world.getComponent<ECS::VideoComponent>(player);
        const auto *sp = world.getComponent<ECS::SpriteAnimationComponent>(player);
        CHECK(v && sp);
        if (!v || !sp) return;
        CHECK(v->path == gpu_test::assetPath("media/sample.mp4"));
        CHECK(v->audio_enabled && v->volume == 0.375f && v->bus == "Music" && v->max_dimension == 480);
        CHECK(v->loop && v->speed == 1.5f && v->autoplay && !v->playing);
        CHECK(v->initial_frame == 7 && v->frame_id == 7 && v->last_frame_id == 7);
        CHECK(v->screen_position.x == 13 && v->screen_position.y == 19 && v->size == 234);
        CHECK(v->rotation_degrees == 22.5f && v->z_index == -4 && !v->visible && v->flip_h && !v->keep_aspect);
        CHECK(sp->sequence == gpu_test::assetPath("textures/sequence_demo/demo.sprite.json"));
        CHECK(sp->use_sequence_loop && sp->fps < 0 && sp->flip_v);
        CHECK(sp->initial_frame == 3 && sp->frame_id == 3 && sp->frame == 3 && sp->last_frame_id == 3 && sp->last_frame == 3);
        CHECK(sp->screen_position.x == 31 && sp->screen_position.y == 42 && sp->screen_position.z == 1);
        CHECK(sp->size == 99 && sp->rotation_degrees == -15 && sp->z_index == 5);

        const auto other = world.findEntity("alternate");
        const auto *clip = world.getComponent<ECS::VideoComponent>(other);
        const auto *sheet = world.getComponent<ECS::SpriteAnimationComponent>(other);
        CHECK(clip && clip->path == "ext://clip.mp4" && !clip->audio_enabled && !clip->screen_space && clip->depth_test);
        CHECK(clip && clip->initial_frame == 0 && clip->max_dimension == 0);
        CHECK(sheet && sheet->play_mode == ECS::SpritePlayMode::PingPong && sheet->initial_frame == 2);
        const auto *old = world.getComponent<ECS::SpriteAnimationComponent>(world.findEntity("legacy"));
        CHECK(old && old->sequence.empty() && !old->loop && old->initial_frame == 1);
        const auto shorthand = world.findEntity("short");
        const auto *manifest = world.getComponent<ECS::SpriteAnimationComponent>(shorthand);
        const auto *movie = world.getComponent<ECS::VideoComponent>(shorthand);
        CHECK(manifest && manifest->sequence == sp->sequence && manifest->use_sequence_loop);
        CHECK(movie && movie->path == v->path && movie->frame_id == 13 && movie->last_frame_id == 13);
    };
    check();
    const auto saved = Scene::saveToText(te.engine, GENESIS_ASSET_DIR);
    world.clear();
    CHECK(Scene::loadFromText(te.engine, saved, GENESIS_ASSET_DIR).ok);
    check();
}

TEST_GPU(video_sprite, media_scene_authored_and_pending_frames)
{
    gpu_test::TestEngine te;
    if (!te.init(128, 128)) return;
    auto &world = te.engine.world();
    const auto entity = world.createEntity("media");
    auto &v = world.addComponent<ECS::VideoComponent>(entity);
    auto &sp = world.addComponent<ECS::SpriteAnimationComponent>(entity);
    v.initial_frame = 9;
    sp.initial_frame = 2;
    v.frame_id = v.last_frame_id = 43;
    sp.frame = sp.frame_id = sp.last_frame = sp.last_frame_id = 3;
    v.tree_visible = sp.tree_visible = false;
    v.has_audio = true;
    v.fps = 30.f;
    v.position = 1.5f;
    auto capture = [&]() {
        const auto doc = nlohmann::json::parse(Scene::saveToText(te.engine));
        for (const auto &node : doc.at("entities"))
            if (node.at("name") == "media") return node.at("components");
        return nlohmann::json::object();
    };
    const auto saved = capture();
    const auto &video = saved.at("video");
    const auto &sprite = saved.at("sprite");
    CHECK(video.at("frame") == 9 && sprite.at("frame") == 2);
    CHECK(video.at("visible") == true && sprite.at("visible") == true);
    for (const char *key : {"tree_visible", "frame_id", "last_frame_id", "last_frame"})
        CHECK(!video.contains(key) && !sprite.contains(key));
    CHECK(!video.contains("fps") && !video.contains("has_audio") && !video.contains("position"));

    v.frame_id = sp.frame_id = 0;
    const auto zero = capture();
    CHECK(zero.at("video").at("frame") == 0 && zero.at("sprite").at("frame") == 0);
    v.frame_id = 18;
    sp.frame_id = sp.last_frame_id;
    sp.frame = 1;
    const auto pending = capture();
    CHECK(pending.at("video").at("frame") == 18 && pending.at("sprite").at("frame") == 1);
    CHECK(v.initial_frame == 9 && sp.initial_frame == 2);
}
