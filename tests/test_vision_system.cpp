#include "test_framework.hpp"
#include "vision/vision_system.hpp"

using namespace Genesis;

TEST(vision, replay_is_not_a_device_and_expires_before_scripts)
{
    ECS::World w;
    auto e = w.createEntity("Front");
    auto &camera = w.addComponent<ECS::CameraCaptureComponent>(e);
    w.addComponent<ECS::FaceTrackerComponent>(e);
    auto &other = w.addComponent<ECS::FaceTrackerComponent>(w.createEntity("Other"));
    other.source = "Missing";
    auto *system = w.scheduler().addSystem<Vision::VisionSystem>(nullptr, false);
    CHECK(!system->allowCamera(w, "unused"));
    CHECK(system->order() < 50);
    w.update(0.01f);
    CHECK(camera.status == "offline" && !camera.live);
    Vision::CameraFrame frame;
    frame.width = frame.height = 4;
    CHECK(!system->submitReplay(frame, {}));
    frame.rgba.resize(64);
    Vision::VisionResult result;
    auto &sample = result.faces.emplace_back();
    result.has_face = sample.valid = sample.mouth_observed = true;
    sample.mouth_center = {0.3f, 0.5f};
    sample.blendshapes.resize(Vision::kBlendshapeCount);
    sample.blendshapes[Vision::kBlendshapeMouthPucker] = 0.8f;
    CHECK(system->submitReplay(frame, result));
    w.update(0.01f);
    CHECK(camera.status == "replay" && !camera.live && camera.frame_id == 1);
    const auto &primary = *w.getComponent<ECS::FaceTrackerComponent>(e);
    CHECK(primary.tracked && primary.puckering && !other.tracked);
    CHECK_NEAR(primary.mouth_position.x, 0.7f, 1e-5f);
    w.update(0.26f);
    CHECK(!primary.tracked && !primary.puckering);
    CHECK(system->submitReplay(frame, result));
    w.update(0.01f);
    CHECK(primary.tracked);
    camera.enabled = false;
    w.update(0.01f);
    CHECK(camera.status == "disabled" && !primary.tracked && !camera.frame_id);
}

TEST(vision, camera_consent_is_not_inherited_after_world_clear)
{
    ECS::World w;
    Vision::VisionSystem system(nullptr, true);
    CHECK(!system.allowCamera(w, "unused"));
    w.addComponent<ECS::CameraCaptureComponent>(w.createEntity("First"));
    CHECK(system.allowCamera(w, "unused"));
    // Never tick while authorized: this test must not touch hardware.
    w.clear();
    auto &replacement = w.addComponent<ECS::CameraCaptureComponent>(w.createEntity("Replacement"));
    system.update(w, 0);
    CHECK(!system.cameraAllowed() && replacement.status == "consent");
    w.addComponent<ECS::CameraCaptureComponent>(w.createEntity("Conflicting"));
    CHECK(!system.allowCamera(w, "unused"));
    system.update(w, 0);
    CHECK(Vision::VisionSystem::requested(w) == nullptr);
}
