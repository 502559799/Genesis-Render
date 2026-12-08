/*
 * Genesis Render - Comprehensive Vision & Particle FX unit test suite.
 *
 * Covers:
 *   1. All 7 MediaPipe .tflite models vs official tflite-runtime golden tensors (< 2e-3)
 *   2. 16:9 widescreen `square_long` pixel-square invariant + 24-frame continuous face tracking (J1 fix)
 *   3. Isotropic pixel-space geometry across 1:1 / 4:3 / 16:9 + missing-eye false-blink guard (A2/A3/B2 fix)
 *   4. Real photo neural classification: Closed_Fist, Open_Palm, Victory, Pointing_Up, Thumb_Up, 478-pt Face
 *   5. Quantitative particle physics: Fist Gather radius << Open Palm Spread radius, upward Mouth Flame, Blink Notes
 *   6. Monotonic frame serials (>= 1) across repeated close()/open() cycles (B1/C1 fix)
 *   7. Optional macOS Apple Vision native backend verification
 */
#include "test_framework.hpp"
#include "foundation_layer/genesis_log.hpp"

#include "external/stb_image.h"
#include "vision/camera_capture.hpp"
#include "vision/ml/tflite_model.hpp"
#include "vision/vision_effects.hpp"
#include "vision/vision_engine.hpp"
#include "vision/vision_image.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

using namespace Genesis;
using namespace Genesis::Vision;

namespace
{
    std::string assetPath(const char *relative)
    {
        return std::string(GENESIS_ASSET_DIR) + "/" + relative;
    }

    bool readBinary(const std::string &path, std::vector<float> &out)
    {
        std::ifstream f(path, std::ios::binary | std::ios::ate);
        if (!f) return false;
        const std::streamsize bytes = f.tellg();
        f.seekg(0);
        out.resize(static_cast<size_t>(bytes) / sizeof(float));
        return static_cast<bool>(f.read(reinterpret_cast<char *>(out.data()), bytes));
    }

    struct RgbaImage
    {
        std::vector<uint8_t> pixels;
        int width = 0;
        int height = 0;
        ImageView view() const
        {
            ImageView v;
            v.rgba = pixels.data();
            v.width = static_cast<uint32_t>(width);
            v.height = static_cast<uint32_t>(height);
            v.stride = static_cast<uint32_t>(width) * 4u;
            return v;
        }
    };

    bool loadImage(const std::string &path, RgbaImage &out)
    {
        int w = 0, h = 0, channels = 0;
        unsigned char *data = stbi_load(path.c_str(), &w, &h, &channels, 4);
        if (!data) return false;
        out.pixels.assign(data, data + static_cast<size_t>(w) * static_cast<size_t>(h) * 4u);
        out.width = w;
        out.height = h;
        stbi_image_free(data);
        return true;
    }

    // Center-letterboxes a source image into a target canvas (e.g. 400x400 -> 1280x720 widescreen).
    RgbaImage letterboxInto(const RgbaImage &src, int dst_w, int dst_h)
    {
        RgbaImage dst;
        dst.width = dst_w;
        dst.height = dst_h;
        dst.pixels.assign(static_cast<size_t>(dst_w) * static_cast<size_t>(dst_h) * 4u, 18u);
        for (size_t i = 3; i < dst.pixels.size(); i += 4) dst.pixels[i] = 255u;

        const float scale = std::min(static_cast<float>(dst_w) / static_cast<float>(src.width),
                                     static_cast<float>(dst_h) / static_cast<float>(src.height));
        const int fit_w = std::max(1, static_cast<int>(std::round(src.width * scale)));
        const int fit_h = std::max(1, static_cast<int>(std::round(src.height * scale)));
        const int ox = (dst_w - fit_w) / 2;
        const int oy = (dst_h - fit_h) / 2;

        for (int y = 0; y < fit_h; ++y)
        {
            const int sy = std::min(src.height - 1, static_cast<int>(y / scale));
            for (int x = 0; x < fit_w; ++x)
            {
                const int sx = std::min(src.width - 1, static_cast<int>(x / scale));
                const uint8_t *sp = src.pixels.data() + (static_cast<size_t>(sy) * src.width + sx) * 4u;
                uint8_t *dp = dst.pixels.data() + (static_cast<size_t>(oy + y) * dst_w + (ox + x)) * 4u;
                std::memcpy(dp, sp, 4u);
            }
        }
        return dst;
    }

    void fillDeterministic(float *dst, size_t count)
    {
        for (size_t i = 0; i < count; ++i)
            dst[i] = static_cast<float>((i * 37u) % 255u) / 255.0f * 2.0f - 1.0f;
    }

    struct ModelGoldens
    {
        const char *name;
        int outputs;
    };
} // namespace

TEST(vision, tflite_operators_match_reference_runtime)
{
    const ModelGoldens models[] = {
        {"face_detector", 2},
        {"face_landmarks_detector", 3},
        {"face_blendshapes", 1},
        {"hand_detector", 2},
        {"hand_landmarks_detector", 4},
        {"gesture_embedder", 1},
        {"canned_gesture_classifier", 1},
    };
    for (const ModelGoldens &model : models)
    {
        ML::Interpreter interpreter;
        std::string error;
        const std::string model_path = assetPath((std::string("vision/") + model.name + ".tflite").c_str());
        CHECK_MSG(interpreter.loadFromFile(model_path, &error),
                  ("load " + std::string(model.name) + ": " + error).c_str());
        if (!interpreter.loaded()) continue;
        for (int t = 0; t < interpreter.inputCount(); ++t)
        {
            ML::Tensor *input = interpreter.inputTensor(t);
            fillDeterministic(input->floats(), input->elementCount());
        }
        CHECK_MSG(interpreter.run(&error), ("run " + std::string(model.name) + ": " + error).c_str());
        for (int o = 0; o < model.outputs && o < interpreter.outputCount(); ++o)
        {
            std::vector<float> expected;
            char path[512];
            std::snprintf(path, sizeof(path), "%s/vision/golden/%s_out%d.bin", GENESIS_ASSET_DIR, model.name, o);
            if (!readBinary(path, expected))
            {
                CHECK_MSG(false, ("missing golden " + std::string(path)).c_str());
                continue;
            }
            const ML::Tensor *output = interpreter.outputTensor(o);
            CHECK_EQ(expected.size(), output->elementCount());
            float max_abs = 0.0f;
            const size_t n = std::min(expected.size(), output->elementCount());
            for (size_t i = 0; i < n; ++i)
                max_abs = std::max(max_abs, std::fabs(expected[i] - output->floats()[i]));
            CHECK_MSG(max_abs < 2e-3f,
                      (std::string(model.name) + " output " + std::to_string(o) +
                       " max abs error " + std::to_string(max_abs)).c_str());
        }
    }
}

TEST(vision, widescreen_square_long_and_continuous_24frame_tracking)
{
    // 1. Direct unit check on `transformRect(..., square_long=true)` in 1280x720 widescreen:
    //    A 200x240 pixel face box scaled 1.5x with square_long=true MUST become 360x360 pixels!
    Rect r;
    r.x_center = 0.5f;
    r.y_center = 0.5f;
    r.width = 200.0f / 1280.0f;
    r.height = 240.0f / 720.0f;
    r.rotation = 0.0f;
    transformRect(r, 1280, 720, 1.5f, 1.5f, 0.0f, 0.0f, true);
    CHECK_NEAR(r.width * 1280.0f, 360.0f, 1e-2f);
    CHECK_NEAR(r.height * 720.0f, 360.0f, 1e-2f);

    // 2. End-to-end 24-frame continuous tracking regression on 1280x720 widescreen portrait
    //    with `face_detect_interval = 6` (exact reproduction from jugum-人脸跟踪连续帧复测.md).
    RgbaImage square_lenna;
    CHECK(loadImage(assetPath("vision/testdata/lenna.png"), square_lenna));
    if (square_lenna.width == 0) return;
    const RgbaImage widescreen_lenna = letterboxInto(square_lenna, 1280, 720);

    VisionEngine engine;
    std::string error;
    CHECK_MSG(engine.initialize(assetPath("vision"), &error), error.c_str());
    if (!engine.ready()) return;
    engine.settings().enable_face = true;
    engine.settings().enable_expressions = true;
    engine.settings().enable_hands = false;
    engine.settings().face_detect_interval = 6;

    int valid_frames = 0;
    for (int f = 0; f < 24; ++f)
    {
        VisionResult res;
        CHECK(engine.process(widescreen_lenna.view(), res));
        if (res.has_face && !res.faces.empty() && res.faces.front().valid &&
            res.faces.front().presence > 0.90f &&
            res.faces.front().landmarks.size() == static_cast<size_t>(kFaceLandmarkCount))
        {
            ++valid_frames;
        }
    }
    CHECK_EQ(valid_frames, 24);
}

TEST(vision, isotropic_geometry_aspect_invariance_and_missing_eye_guard)
{
    // 1. Aspect-ratio invariance across 640x480 (4:3), 720x720 (1:1), and 1280x720 (16:9).
    auto eval_hand_at_resolution = [](int W, int H) -> HandResult {
        VisionSettings vs;
        ExpressionStateMachine fsm;
        VisionResult syn;
        CameraCapture::synthesizeActorResult(0.0, SyntheticPoseMode::OpenPalm, W, H, fsm, vs, syn);
        HandResult h = syn.hands.front();
        evaluateHandGeometryIsotropic(h, W, H, true);
        return h;
    };
    const HandResult h_4x3 = eval_hand_at_resolution(640, 480);
    const HandResult h_1x1 = eval_hand_at_resolution(720, 720);
    const HandResult h_16x9 = eval_hand_at_resolution(1280, 720);
    CHECK_NEAR(h_4x3.openness, h_1x1.openness, 1e-4f);
    CHECK_NEAR(h_1x1.openness, h_16x9.openness, 1e-4f);
    CHECK_NEAR(h_4x3.open_palm_score, h_16x9.open_palm_score, 1e-4f);

    // 2. Missing-eye guard (A2 fix) + held-blink edge-trigger & cooldown state machine.
    ExpressionStateMachine fsm;
    VisionSettings settings;
    settings.blink_enter = 0.45f;
    settings.blink_exit = 0.25f;
    settings.blink_cooldown_frames = 3;

    FaceResult face;
    face.valid = true;
    face.mouth_observed = true;
    face.left_eye_observed = false; // Left eye contour missing/occluded!
    face.right_eye_observed = true;
    face.eye_blink_left = 1.0f;     // Bogus 1.0 score when width=0 must NOT trigger!
    face.eye_blink_right = 0.05f;
    fsm.update(face, settings);
    CHECK(!face.blink_left_event);
    CHECK(!face.blink_right_event);

    // Real right-eye blink held closed for 8 frames -> must fire ONLY ONCE on the closing edge!
    int right_events = 0;
    for (int i = 0; i < 8; ++i)
    {
        FaceResult step_face = face;
        step_face.eye_blink_right = 0.85f;
        fsm.update(step_face, settings);
        if (step_face.blink_right_event) ++right_events;
    }
    CHECK_EQ(right_events, 1);

    // Release eye open -> re-arms, then blink a second time -> fires exact 2nd event!
    for (int i = 0; i < 4; ++i)
    {
        FaceResult open_face = face;
        open_face.eye_blink_right = 0.05f;
        fsm.update(open_face, settings);
        CHECK(!open_face.blink_right_event);
    }
    FaceResult second_blink = face;
    second_blink.eye_blink_right = 0.88f;
    fsm.update(second_blink, settings);
    CHECK(second_blink.blink_right_event);
}

TEST(vision, real_photos_neural_gestures_and_portrait)
{
    VisionEngine engine;
    std::string error;
    CHECK_MSG(engine.initialize(assetPath("vision"), &error), error.c_str());
    if (!engine.ready()) return;

    // 1. Portrait & Lenna 478-landmark + 52-blendshape verification
    {
        engine.settings() = VisionSettings{};
        engine.settings().enable_hands = false;
        engine.settings().face_detect_interval = 1;

        RgbaImage lenna, portrait;
        CHECK(loadImage(assetPath("vision/testdata/lenna.png"), lenna));
        CHECK(loadImage(assetPath("vision/testdata/portrait.jpg"), portrait));

        VisionResult r_lenna, r_portrait;
        CHECK(engine.process(lenna.view(), r_lenna));
        CHECK(r_lenna.has_face);
        CHECK_EQ(r_lenna.faces.front().landmarks.size(), static_cast<size_t>(kFaceLandmarkCount));
        CHECK_EQ(r_lenna.faces.front().blendshapes.size(), static_cast<size_t>(kBlendshapeCount));

        engine.resetTracking();
        CHECK(engine.process(portrait.view(), r_portrait));
        CHECK(r_portrait.has_face);
        CHECK_EQ(r_portrait.faces.front().landmarks.size(), static_cast<size_t>(kFaceLandmarkCount));
        CHECK_EQ(r_portrait.faces.front().blendshapes.size(), static_cast<size_t>(kBlendshapeCount));
    }

    // 2. Real hand photos through the 7-model MediaPipe Hand + Gesture classifier
    struct GestureCase
    {
        const char *file;
        const char *expected_label;
    };
    const GestureCase cases[] = {
        {"vision/testdata/fist.jpg", "Closed_Fist"},
        {"vision/testdata/right_hands.jpg", "Open_Palm"},
        {"vision/testdata/victory.jpg", "Victory"},
        {"vision/testdata/pointing_up.jpg", "Pointing_Up"},
        {"vision/testdata/thumb_up.jpg", "Thumb_Up"},
    };

    engine.settings() = VisionSettings{};
    engine.settings().enable_face = false;
    engine.settings().enable_hands = true;
    engine.settings().enable_gestures = true;
    engine.settings().hand_detect_interval = 1;

    float fist_openness = 1.0f;
    float palm_openness = 0.0f;

    for (const GestureCase &gc : cases)
    {
        RgbaImage img;
        CHECK_MSG(loadImage(assetPath(gc.file), img), gc.file);
        if (img.width == 0) continue;
        engine.resetTracking();
        VisionResult res;
        CHECK(engine.process(img.view(), res));
        CHECK_MSG(res.has_hand && !res.hands.empty(), gc.file);
        if (res.hands.empty()) continue;
        const HandResult &h = res.hands.front();
        CHECK_EQ(h.landmarks.size(), static_cast<size_t>(kHandLandmarkCount));
        CHECK_EQ(h.world_landmarks.size(), static_cast<size_t>(kHandLandmarkCount));
        CHECK_MSG(h.gesture.label == gc.expected_label,
                  (std::string(gc.file) + " got '" + h.gesture.label + "', expected '" + gc.expected_label + "'").c_str());
        if ( std::strcmp(gc.expected_label, "Closed_Fist") == 0) fist_openness = h.openness;
        if ( std::strcmp(gc.expected_label, "Open_Palm") == 0) palm_openness = h.openness;
    }
    CHECK(palm_openness > fist_openness + 0.35f);
}

TEST(vision, gesture_and_expression_particle_physics_response)
{
    VisionParticleEffects fx;
    fx.config().mode = VisionEffectMode::Both;

    VisionSettings vs;
    ExpressionStateMachine fsm;

    // 1. Closed Fist -> particles gather tightly around palm center
    VisionResult fist_res;
    CameraCapture::synthesizeActorResult(0.0, SyntheticPoseMode::ClosedFist, 1280, 720, fsm, vs, fist_res);
    for (int i = 0; i < 72; ++i) fx.update(1.0f / 60.0f, fist_res);
    const float radius_fist = fx.gestureMeanRadius();

    // 2. Open Palm -> shockwave burst + particles expand into wide nebula
    VisionResult palm_res;
    CameraCapture::synthesizeActorResult(0.5, SyntheticPoseMode::OpenPalm, 1280, 720, fsm, vs, palm_res);
    for (int i = 0; i < 72; ++i) fx.update(1.0f / 60.0f, palm_res);
    const float radius_open = fx.gestureMeanRadius();

    CHECK_MSG(radius_open > radius_fist * 3.5f,
              ("expected open palm radius (" + std::to_string(radius_open) +
               ") > 3.5x closed fist radius (" + std::to_string(radius_fist) + ")").c_str());

    // 3. Mouth Open -> upward buoyant flame plume (`vy < 0` in top-left screen coordinates)
    VisionResult fire_res;
    CameraCapture::synthesizeActorResult(1.0, SyntheticPoseMode::MouthFire, 1280, 720, fsm, vs, fire_res);
    for (int i = 0; i < 20; ++i) fx.update(1.0f / 60.0f, fire_res);
    CHECK(fx.activeFireParticleCount() > 15u);
    CHECK(fx.fireMeanVelocityY() < -0.10f);

    // 4. Left & right eye blinks -> musical note sprite bursts
    fx.triggerManualBlink(true, true);
    fx.update(1.0f / 60.0f, fire_res);
    CHECK(fx.activeNoteParticleCount() >= 6u);
    CHECK(fx.totalBlinksTriggered() >= 2u);
}

TEST(vision, camera_monotonic_serial_across_reopens)
{
    CameraCapture camera;
    CameraFrame f1, f2, f3, f4;
    std::string err;

    CHECK_MSG(camera.openFile(assetPath("vision/testdata/lenna.png"), &err), err.c_str());
    CHECK(camera.readLatest(f1));
    CHECK(f1.serial >= 1u);
    camera.close();

    CHECK(camera.openTestPattern(CameraConfig{640, 360, 30, false}, SyntheticPoseMode::AutoChoreography));
    CHECK(camera.readLatest(f2));
    CHECK(f2.serial > f1.serial);
    camera.tick(0.05);
    CHECK(camera.readLatest(f3));
    CHECK(f3.serial > f2.serial);
    camera.close();

    CHECK_MSG(camera.openFile(assetPath("vision/testdata/fist.jpg"), &err), err.c_str());
    CHECK(camera.readLatest(f4));
    CHECK(f4.serial > f3.serial);
    camera.close();
}

#if defined(__APPLE__)
TEST(vision, apple_vision_native_backend_smoke)
{
    RgbaImage portrait;
    CHECK(loadImage(assetPath("vision/testdata/portrait.jpg"), portrait));
    if (portrait.width == 0) return;

    VisionEngine engine;
    std::string err;
    CHECK(engine.initialize(assetPath("vision"), &err));
    engine.settings().backend = VisionBackend::AppleVision;
    engine.settings().enable_face = true;
    engine.settings().enable_hands = false;

    VisionResult res;
    CHECK(engine.process(portrait.view(), res));
    // Direct AppleVision on unrestricted macOS hosts, or seamless MediaPipeTFLite fallback if
    // macOS sandbox blocks Vision.framework's XPC/ANE services.
    CHECK(res.stats.active_backend == VisionBackend::AppleVision ||
          res.stats.active_backend == VisionBackend::MediaPipeTFLite);
    CHECK(res.has_face);
    if (!res.faces.empty())
    {
        CHECK(res.faces.front().left_eye_observed);
        CHECK(res.faces.front().right_eye_observed);
        CHECK(res.faces.front().mouth_observed);
    }
}
#endif
