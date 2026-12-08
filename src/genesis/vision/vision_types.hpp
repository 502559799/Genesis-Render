/*
 * Genesis Render - Vision subsystem shared data types.
 *
 * Unifies MediaPipe Tasks graph outputs (478-point Face Landmarker, 52 ARKit
 * Blendshapes, 21-point 2D/3D Hand Landmarker, 8-class Gesture Recognizer)
 * with temporal hysteresis / edge-triggered expression events and optional
 * Apple Vision native backend observations.
 */
#ifndef __GENESIS_VISION_TYPES_HPP__
#define __GENESIS_VISION_TYPES_HPP__

#include "foundation_layer/math/math.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace Genesis
{
    namespace Vision
    {
        // Tightly packed RGBA8 image (row 0 = top).
        struct ImageView
        {
            const uint8_t *rgba = nullptr;
            uint32_t width = 0;
            uint32_t height = 0;
            uint32_t stride = 0; // bytes per row; 0 means width * 4
        };

        // Rotated rectangle in normalized image coordinates [0, 1]
        // (mirrors MediaPipe NormalizedRect).
        struct Rect
        {
            float x_center = 0.5f;
            float y_center = 0.5f;
            float width = 1.0f;
            float height = 1.0f;
            float rotation = 0.0f; // radians, clockwise in image space (y down)

            bool valid() const { return width > 0.0f && height > 0.0f; }
        };

        struct Landmark
        {
            float x = 0.0f; // normalized image coordinates [0, 1]
            float y = 0.0f;
            float z = 0.0f; // relative depth in image-width units (or metres for world)
        };

        struct Point2
        {
            float x = 0.0f;
            float y = 0.0f;
        };

        struct Detection
        {
            Rect rect; // axis-aligned bounding box in normalized image coords
            float score = 0.0f;
            std::vector<Point2> keypoints; // relative keypoints (normalized)
        };

        // 52 ARKit-compatible blendshape coefficients emitted by MediaPipe's
        // face_blendshapes.tflite model (exact model output order).
        enum FaceBlendshapeIndex : int
        {
            kBlendshapeNeutral = 0,
            kBlendshapeBrowDownLeft = 1,
            kBlendshapeBrowDownRight = 2,
            kBlendshapeBrowInnerUp = 3,
            kBlendshapeBrowOuterUpLeft = 4,
            kBlendshapeBrowOuterUpRight = 5,
            kBlendshapeCheekPuff = 6,
            kBlendshapeCheekSquintLeft = 7,
            kBlendshapeCheekSquintRight = 8,
            kBlendshapeEyeBlinkLeft = 9,
            kBlendshapeEyeBlinkRight = 10,
            kBlendshapeJawOpen = 25,
            kBlendshapeMouthFunnel = 32,
            kBlendshapeMouthPucker = 38,
            kBlendshapeMouthSmileLeft = 44,
            kBlendshapeMouthSmileRight = 45,
        };

        constexpr int kBlendshapeCount = 52;
        constexpr int kFaceLandmarkCount = 478;
        constexpr int kHandLandmarkCount = 21;
        constexpr int kGestureCount = 8;

        enum class VisionBackend : int
        {
            MediaPipeTFLite = 0, // Self-contained 7-model MediaPipe TFLite graph (cross-platform)
            AppleVision = 1,     // Optional macOS Vision.framework hardware backend
        };

        struct FaceResult
        {
            bool valid = false;
            Rect rect;
            float presence = 0.0f;
            std::vector<Landmark> landmarks;              // 478 normalized landmarks (MediaPipe) or contour points
            std::vector<std::vector<Point2>> contours;    // Optional explicit contour polylines (Apple Vision)
            std::vector<float> blendshapes;               // 52 neural ARKit blendshape coefficients

            // Observation validity flags (prevents false blink triggers when an eye contour is occluded/missing).
            bool mouth_observed = false;
            bool left_eye_observed = false;
            bool right_eye_observed = false;

            // Key anatomical anchors in normalized image coordinates [0, 1].
            Point2 mouth_center{0.5f, 0.62f};
            Point2 left_eye_center{0.42f, 0.42f};
            Point2 right_eye_center{0.58f, 0.42f};
            float face_scale = 0.22f; // isotropic face size relative to min(width, height)

            // Filtered continuous expression signals [0, 1].
            float jaw_open = 0.0f;
            float eye_blink_left = 0.0f;
            float eye_blink_right = 0.0f;
            float smile = 0.0f;

            // Hysteresis state & edge-triggered events for particle emitters.
            bool mouth_open = false;
            bool mouth_open_event = false;
            bool blink_left_event = false;
            bool blink_right_event = false;
            bool blink = false; // blink_left_event || blink_right_event
        };

        struct GesturePrediction
        {
            int index = 0;
            std::string label = "None";
            float score = 0.0f;
            std::array<float, kGestureCount> scores{};
        };

        struct HandResult
        {
            bool valid = false;
            Rect rect;
            float presence = 0.0f;
            float handedness = 0.5f; // probability of right hand [0, 1]
            std::string handedness_label = "Unknown";
            std::vector<Landmark> landmarks;       // 21 normalized image landmarks
            std::vector<Landmark> world_landmarks; // 21 metric 3D world landmarks (metres)
            GesturePrediction gesture;

            // Aspect-ratio-invariant (isotropic pixel-space) geometric metrics in [0, 1]:
            float openness = 0.5f;        // 0 = tight fist, 1 = wide open palm
            float pinch = 0.0f;           // thumb-index pinch proximity [0, 1]
            float fist_score = 0.0f;      // geometric closed-fist confidence [0, 1]
            float open_palm_score = 0.0f; // geometric open-palm confidence [0, 1]
            Point2 palm_center{0.5f, 0.5f};
            float palm_size = 0.12f;      // isotropic palm diameter relative to min(width, height)
        };

        struct VisionSettings
        {
            VisionBackend backend = VisionBackend::MediaPipeTFLite;
            bool enable_face = true;
            bool enable_face_landmarks = true;
            bool enable_expressions = true;
            bool enable_hands = true;
            bool enable_gestures = true;
            int max_faces = 1;
            int max_hands = 2;
            float min_face_confidence = 0.5f;
            float min_hand_confidence = 0.5f;
            float min_presence_confidence = 0.45f;

            // Expression hysteresis & blink edge-trigger thresholds.
            float mouth_open_enter = 0.28f;
            float mouth_open_exit = 0.17f;
            float blink_enter = 0.45f;
            float blink_exit = 0.28f;
            int blink_cooldown_frames = 4;

            // Detector cadence (1 = every frame; >1 uses MediaPipe ROI landmark tracking between detections).
            int face_detect_interval = 5;
            int hand_detect_interval = 4;
        };

        struct VisionStats
        {
            double preprocess_ms = 0.0;
            double face_ms = 0.0;
            double hands_ms = 0.0;
            double total_ms = 0.0;
            int frame_index = 0;
            int face_detections = 0;
            int hand_detections = 0;
            VisionBackend active_backend = VisionBackend::MediaPipeTFLite;
        };

        struct VisionResult
        {
            std::vector<FaceResult> faces;
            std::vector<HandResult> hands;

            // Primary convenience signals for particle systems & HUD.
            bool has_face = false;
            bool has_hand = false;
            std::string primary_gesture = "None";
            float primary_gesture_score = 0.0f;
            float primary_openness = 0.5f;
            Point2 primary_palm{0.5f, 0.5f};
            float palm_size = 0.0f;

            VisionStats stats;
            bool mirror = false;
        };

        const char *gestureLabel(int index);
        const char *blendshapeName(int index);
        const char *visionBackendName(VisionBackend backend);
        bool isAppleVisionBackendAvailable();

    } // namespace Vision
} // namespace Genesis

#endif /* __GENESIS_VISION_TYPES_HPP__ */
