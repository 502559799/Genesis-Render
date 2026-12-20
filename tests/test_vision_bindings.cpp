// CPU-only: exercise the script API with synthetic component data, without a camera or engine.
#include "test_framework.hpp"
#include "reflection/engine_bindings.hpp"
#include "script/script_system.hpp"
#include "vision/vision_components.hpp"
#include "vision/vision_types.hpp"

#include <initializer_list>

using namespace Genesis;

TEST(vision, component_schema_and_runtime_fields)
{
    Reflect::registerEngineTypes();
    auto check = [](const char *name, const Reflect::ObjectRef &obj,
                    std::initializer_list<const char *> config, std::initializer_list<const char *> runtime,
                    std::initializer_list<const char *> methods)
    {
        const auto *binding = Reflect::findComponent(name);
        const auto *type = Reflect::Registry::instance().find(name);
        CHECK(type && type == obj.type && binding && binding->type == type);
        if (!type) return;
        for (const char *key : config)
        {
            const auto *prop = type->findProperty(key);
            CHECK_MSG(prop && !prop->readOnly(), std::string(name) + "." + key);
        }
        for (const char *key : runtime)
        {
            const auto *prop = type->findProperty(key);
            CHECK_MSG(prop && prop->readOnly(), std::string(name) + "." + key);
            Reflect::Value value;
            CHECK(Reflect::getProperty(obj, key, value));
            CHECK(!Reflect::setProperty(obj, key, value));
        }
        for (const char *key : methods)
            CHECK_MSG(type->findMethod(key), std::string(name) + ":" + key);
    };

    ECS::CameraCaptureComponent capture;
    ECS::FaceTrackerComponent face;
    ECS::HandTrackerComponent hand;
    check("CameraCapture", Reflect::refRaw(&capture),
          {"enabled", "device", "width", "height", "fps", "inference_fps", "mirror", "background"},
          {"tree_visible", "live", "status", "frame_id", "frame_width", "frame_height"}, {});
    check("FaceTracker", Reflect::refRaw(&face), {"enabled", "source", "pucker_threshold"},
          {"tracked", "puckering", "mouth_open", "blink", "confidence", "pucker", "funnel", "jaw_open",
           "smile", "mouth_position", "face_direction", "landmarks", "blendshapes", "frame_id"},
          {"blendshape", "landmark"});
    check("HandTracker", Reflect::refRaw(&hand), {"enabled", "source", "hand_index"},
          {"tracked", "confidence", "pinch", "openness", "gesture", "handedness", "index_tip", "velocity",
           "landmarks", "frame_id"}, {"landmark"});
}

TEST(vision, lua_node_get_and_single_sample_reads)
{
    ECS::World world;
    const auto entity = world.createEntity("vision");
    auto &capture = world.addComponent<ECS::CameraCaptureComponent>(entity);
    auto &face = world.addComponent<ECS::FaceTrackerComponent>(entity);
    auto &hand = world.addComponent<ECS::HandTrackerComponent>(entity);
    capture.enabled = false;
    capture.status = "denied";
    face.landmarks = {Math::Vec3(1, 2, 3), Math::Vec3(4, 5, 6)};
    face.blendshapes.resize(Vision::kBlendshapeMouthPucker + 1);
    face.blendshapes[Vision::kBlendshapeMouthPucker] = 0.75f;
    hand.landmarks = {Math::Vec3(7, 8, 9)};
    hand.frame_id = 4294967297ULL;

    Script::ScriptSystem script;
    const auto saved = Reflect::context();
    Reflect::context() = {nullptr, &world, nullptr, nullptr};
    const bool ok = script.initialize(&world, nullptr, nullptr) && script.executeString(R"lua(
        local node = world:find("vision")
        local cap = node:get("CameraCapture")
        local face = node:get("FaceTracker")
        local hand = node:get("HandTracker")
        cap.enabled = true
        assert(cap.enabled and not cap.live and cap.status == "denied")
        face.pucker_threshold = 0.5
        hand.hand_index = 1
        assert(hand.frame_id == 4294967297)
        assert(not pcall(function() cap.live = true end))
        assert(not pcall(function() face.pucker = 1 end))
        assert(not pcall(function() hand.landmarks = {} end))
        assert(face:blendshape("mouthPucker") == 0.75)
        assert(face:blendshape("noseSneerRight") == nil and face:blendshape("unknown") == nil)
        assert(face:landmark(0).x == 1 and face:landmark(1).z == 6 and face:landmark(2) == nil)
        assert(hand:landmark(0).y == 8 and hand:landmark(1) == nil)
        for _, tracker in ipairs({face, hand}) do
            assert(tracker:landmark(-1) == nil and tracker:landmark(4294967296) == nil)
            assert(tracker:landmark() == nil and tracker:landmark("0") == nil)
            assert(tracker:landmark(0.5) == nil and tracker:landmark(math.huge) == nil)
            local points = tracker.landmarks
            points[1].x = -1
            assert(tracker:landmark(0).x ~= -1)
        end
        local empty = world:create("empty"):add("FaceTracker")
        assert(empty:landmark(0) == nil and empty:blendshape("mouthPucker") == nil)
        assert(face.pucker_threshold == 0.5 and face:landmark(1).z == 6)
    )lua", "@vision_bindings.lua");
    Reflect::context() = saved;
    CHECK_MSG(ok, script.errors().empty() ? "Vision Lua bindings" : script.errors().back());
    CHECK(capture.enabled && !capture.live && capture.status == "denied");
    CHECK(hand.hand_index == 1);
}
