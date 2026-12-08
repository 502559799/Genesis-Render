/*
 * Genesis Render - Dual-core Vision Engine (MediaPipe 7-model TFLite + Apple Vision).
 *
 * Graph topology (MediaPipe master):
 *   1) Face Landmarker + Blendshapes:
 *      face_detector (BlazeFace, 128x128)
 *        -> face_landmarks_detector (478 landmarks + iris + presence, 256x256)
 *        -> face_blendshapes (52 neural ARKit coefficients from 146 landmarks)
 *   2) Hand Landmarker + Gesture Recognizer:
 *      hand_detector (BlazePalm, 192x192)
 *        -> hand_landmarks_detector (21 2D landmarks + 21 3D world landmarks + handedness, 224x224)
 *        -> gesture_embedder + canned_gesture_classifier (8 neural gesture classes)
 *   3) Isotropic pixel-space geometric evaluators & hysteresis state machine:
 *      Guarantees aspect-ratio invariance across 1:1 / 4:3 / 16:9 frames and
 *      prevents false blink triggers when eye contours are missing or held shut.
 */
#ifndef __GENESIS_VISION_ENGINE_HPP__
#define __GENESIS_VISION_ENGINE_HPP__

#include "vision/vision_types.hpp"

#include <memory>
#include <string>

namespace Genesis
{
    namespace Vision
    {
        // Aspect-ratio-invariant geometric evaluators operating in isotropic pixel
        // coordinates (image_width x image_height). Exposed for unit verification
        // and shared across MediaPipe TFLite, Apple Vision, and synthetic tests.
        void evaluateHandGeometryIsotropic(HandResult &hand, int image_width, int image_height,
                                           bool assign_fallback_gesture = false);
        void evaluateFaceGeometryIsotropic(FaceResult &face, int image_width, int image_height);

        // Temporal expression filter with dual-threshold mouth hysteresis,
        // per-eye observation guards, and independent left/right blink cooldowns.
        class ExpressionStateMachine
        {
        public:
            void reset();
            void update(FaceResult &face, const VisionSettings &settings);

        private:
            bool initialized_ = false;
            float smooth_jaw_ = 0.0f;
            float smooth_blink_l_ = 0.0f;
            float smooth_blink_r_ = 0.0f;
            float smooth_smile_ = 0.0f;

            bool mouth_open_ = false;
            bool left_armed_ = true;
            bool right_armed_ = true;
            int left_cooldown_ = 0;
            int right_cooldown_ = 0;
        };

        class VisionEngine
        {
        public:
            VisionEngine();
            ~VisionEngine();

            VisionEngine(const VisionEngine &) = delete;
            VisionEngine &operator=(const VisionEngine &) = delete;

            // Loads the 7 MediaPipe .tflite models from `model_dir` (e.g. assets/vision).
            bool initialize(const std::string &model_dir, std::string *error = nullptr);
            void shutdown();
            bool ready() const;

            // Resets ROI trackers and expression hysteresis state.
            void resetTracking();

            VisionSettings &settings() { return settings_; }
            const VisionSettings &settings() const { return settings_; }

            // Runs the configured vision pipeline on one RGBA8 frame.
            bool process(const ImageView &image, VisionResult &out);

            const std::string &lastError() const { return error_; }
            const std::string &modelDirectory() const { return model_dir_; }

            // Direct stage hooks for unit tests & diagnostics.
            bool detectFaces(const ImageView &image, std::vector<Detection> &out);
            bool detectHands(const ImageView &image, std::vector<Detection> &out);
            bool inferFace(const ImageView &image, const Rect &roi, FaceResult &out);
            bool inferHand(const ImageView &image, const Rect &roi, HandResult &out);
            bool classifyGesture(HandResult &hand, int image_width, int image_height);

        private:
            struct Impl;
            std::unique_ptr<Impl> impl_;
            VisionSettings settings_;
            std::string model_dir_;
            std::string error_;
        };

    } // namespace Vision
} // namespace Genesis

#endif /* __GENESIS_VISION_ENGINE_HPP__ */
