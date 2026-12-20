#include "test_framework.hpp"
#include "vision/vision_stream.hpp"

#include <chrono>
#include <cstdlib>
#include <thread>

using namespace Genesis;
using namespace Genesis::Vision;

TEST(VisionStream, MirrorCropAndNeuralExpressions)
{
    VisionResult result;
    auto &face = result.faces.emplace_back();
    face.valid = result.has_face = true;
    face.presence = 0.94f;
    face.mouth_center = {0.35f, 0.62f};
    face.mouth_observed = face.mouth_open = face.blink = true;
    face.jaw_open = 0.7f;
    face.smile = 0.3f;
    face.landmarks.resize(kFaceLandmarkCount);
    face.landmarks[13] = {0.35f, 0.6f, -0.02f};
    face.landmarks[14] = {0.35f, 0.64f, -0.04f};
    face.landmarks[33] = {0.25f, 0.4f, 0};
    face.landmarks[263] = {0.45f, 0.4f, 0};
    face.landmarks[10] = {0.35f, 0.2f, 0};
    face.landmarks[152] = {0.35f, 0.8f, 0};
    face.blendshapes.resize(kBlendshapeCount);
    face.blendshapes[32] = 0.85f; // mouthFunnel is not mouthPucker
    face.blendshapes[38] = 0.5f;

    ECS::FaceTrackerComponent out;
    out.source = "front";
    out.pucker_threshold = 0.6f;
    updateFace(out, result, 42, true, 2, 1);
    CHECK(out.tracked && out.mouth_open && out.blink && !out.puckering);
    CHECK_EQ(out.frame_id, 42u);
    CHECK_EQ(out.confidence, face.presence);
    CHECK_EQ(out.smile, face.smile);
    CHECK_EQ(out.jaw_open, face.jaw_open);
    CHECK_EQ(out.pucker, 0.5f);
    CHECK_EQ(out.funnel, 0.85f);
    CHECK_EQ(out.blendshapes, face.blendshapes);
    CHECK_EQ(out.landmarks.size(), size_t(kFaceLandmarkCount));
    CHECK_NEAR(out.mouth_position.x, 0.8f, 1e-5);
    CHECK_NEAR(out.mouth_position.y, 0.62f, 1e-5);
    CHECK_NEAR(out.mouth_position.z, -0.06f, 1e-5);
    CHECK_NEAR(out.face_direction.x, 0, 1e-5);
    CHECK_NEAR(out.face_direction.y, 0, 1e-5);
    CHECK_NEAR(out.face_direction.z, 1, 1e-5);

    face.blendshapes[38] = 0.6f;
    face.landmarks[263].z = 0.1f;
    face.landmarks[152].z = 0.15f;
    updateFace(out, result, 43, false, 2, 2);
    CHECK(out.puckering);
    const auto normal = out.face_direction;
    CHECK_NEAR(Math::length(normal), 1, 1e-5);
    CHECK_NEAR(normal.x / normal.z, 0.5f, 1e-5);
    CHECK_NEAR(normal.y / normal.z, 0.5f, 1e-5);
    updateFace(out, result, 43, true, 2, 1);
    CHECK(!out.blink);
    CHECK_NEAR(out.face_direction.x, -normal.x, 1e-5);
    CHECK_NEAR(out.face_direction.y, normal.y, 1e-5);
    CHECK_NEAR(out.face_direction.z, normal.z, 1e-5);

    face.blendshapes.clear();
    updateFace(out, result, 44, false, 1, 1);
    CHECK(!out.puckering && out.pucker == 0 && out.funnel == 0);
    CHECK(out.mouth_open); // Jaw state must never synthesize a pucker.
    updateFace(out, {}, 45, false, 1, 1);
    CHECK(!out.tracked && !out.blink && !out.mouth_open && !out.puckering);
    CHECK(out.landmarks.empty() && out.blendshapes.empty());
    CHECK(out.confidence == 0 && out.jaw_open == 0 && out.smile == 0);
    CHECK(out.mouth_position == Math::Vec3{} && out.face_direction == Math::Vec3{});
    CHECK_EQ(out.source, "front");
    CHECK_EQ(out.pucker_threshold, 0.6f);
}

TEST(VisionStream, HandSelectionVelocityAndLoss)
{
    VisionResult result;
    result.hands.resize(2);
    auto &hand = result.hands[1];
    hand.valid = result.has_hand = true;
    hand.presence = 0.9f;
    hand.handedness_label = "Left";
    hand.gesture.label = "Victory";
    hand.pinch = 0.23f;
    hand.openness = 0.67f;
    hand.landmarks.resize(kHandLandmarkCount);
    hand.landmarks[8] = {0.25f, 0.35f, 0.1f};

    ECS::HandTrackerComponent out;
    out.hand_index = 1;
    out.source = "front";
    updateHand(out, result, 1, true, 1, 2, 0.1f);
    CHECK(out.tracked);
    CHECK_EQ(out.confidence, hand.presence);
    CHECK_EQ(out.gesture, "Victory");
    CHECK_EQ(out.handedness, "Left");
    CHECK_EQ(out.pinch, hand.pinch);
    CHECK_EQ(out.openness, hand.openness);
    CHECK_EQ(out.landmarks.size(), size_t(kHandLandmarkCount));
    if (!out.landmarks.empty()) CHECK_NEAR(out.landmarks.front().y, -0.5f, 1e-5);
    CHECK_NEAR(out.index_tip.x, 0.75f, 1e-5);
    CHECK_NEAR(out.index_tip.y, 0.2f, 1e-5);
    CHECK(out.velocity == Math::Vec3{});

    hand.landmarks[8] = {0.35f, 0.45f, 0.08f};
    updateHand(out, result, 4, true, 1, 2, 0.1f);
    CHECK_EQ(out.frame_id, 4u);
    CHECK_NEAR(out.velocity.x, -1, 1e-5);
    CHECK_NEAR(out.velocity.y, 2, 1e-5);
    CHECK_NEAR(out.velocity.z, -0.2f, 1e-5);
    updateHand(out, result, 4, false, 1, 1, 0.1f); // Remap is not motion.
    CHECK(out.velocity == Math::Vec3{});
    updateHand(out, result, 5, true, 1, 2, 0);
    CHECK(out.velocity == Math::Vec3{});
    hand.handedness_label = "Right";
    updateHand(out, result, 6, false, 1, 1, 0.1f);
    CHECK(out.velocity == Math::Vec3{});

    updateHand(out, {}, 7, false, 1, 1, 0.1f);
    CHECK(!out.tracked && out.gesture.empty() && out.handedness.empty());
    CHECK(out.confidence == 0 && out.pinch == 0 && out.openness == 0);
    CHECK(out.index_tip == Math::Vec3{} && out.velocity == Math::Vec3{} && out.landmarks.empty());
    CHECK_EQ(out.source, "front");
    CHECK_EQ(out.hand_index, 1);
    updateHand(out, result, 8, true, 1, 2, 0.1f);
    CHECK(out.tracked && out.velocity == Math::Vec3{});
    hand.landmarks.resize(8);
    updateHand(out, result, 9, true, 1, 2, 0.1f);
    CHECK(!out.tracked && out.landmarks.empty());
    out.hand_index = -1;
    updateHand(out, result, 10, true, 1, 2, 0.1f);
    CHECK(!out.tracked);
}

TEST(VisionStream, PreflightErrorsDoNotPublishOrTouchCamera)
{
    StreamConfig config;
    config.device = -1; // Rejected before native device discovery on every platform.
    CameraFrame frame;
    frame.serial = 91;
    frame.rgba = {10, 20, 30, 255};
    VisionResult result;
    result.primary_gesture = "sentinel";
    uint64_t serial = 88;
    std::string status;
    auto check_error = [&](const char *reason) {
        VisionStream stream(config);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        do
        {
            CHECK(!stream.poll(frame, result, serial, status));
            if (status != "starting") break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (std::chrono::steady_clock::now() < deadline);
        CHECK_MSG(status.find(reason) != std::string::npos, status);
        CHECK(!stream.poll(frame, result, serial, status));
        CHECK_EQ(frame.serial, 91u);
        CHECK_EQ(frame.rgba.size(), 4u);
        CHECK_EQ(result.primary_gesture, "sentinel");
        CHECK_EQ(serial, 88u);
    };
    check_error("device");
    for (int i = 0; i < 8; ++i) { VisionStream immediately_closed(config); }

    // /dev/null is not a directory: model loading must fail before any TCC request.
    config.device = 0;
    config.face = true;
    config.model_dir = "/dev/null";
    const char *disabled = std::getenv("GENESIS_DISABLE_CAMERA");
    check_error(disabled && disabled[0] == '1' ? "disabled" : "model");
}
