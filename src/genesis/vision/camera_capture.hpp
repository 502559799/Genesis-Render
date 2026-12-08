/*
 * Genesis Render - Cross-platform camera & multi-source video input layer.
 *
 * Input modes:
 *   - macOS AVFoundation live camera (`openCamera`)
 *   - Linux V4L2 live camera (`openCamera`)
 *   - Still photo / MediaPipe test sample (`openFile`)
 *   - Live procedural synthetic actor (`openTestPattern` / `SyntheticPoseMode`)
 *
 * Guarantees strictly monotonic frame serials (>= 1) across source switches
 * and safe repeated close()/openCamera() cycles.
 */
#ifndef __GENESIS_VISION_CAMERA_CAPTURE_HPP__
#define __GENESIS_VISION_CAMERA_CAPTURE_HPP__

#include "vision/vision_types.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Genesis
{
    namespace Vision
    {
        class ExpressionStateMachine;
        struct CameraDevice
        {
            int index = 0;
            std::string name;
        };

        struct CameraConfig
        {
            int width = 1280;
            int height = 720;
            int fps = 30;
            bool allow_permission_prompt = true;
        };

        enum class SyntheticPoseMode : int
        {
            AutoChoreography = 0, // Cycles fist <-> open palm, mouth open, left/right eye blinks
            ClosedFist = 1,       // Holds tight fist for gather vortex verification
            OpenPalm = 2,         // Holds wide open palm for nebula spread verification
            MouthFire = 3,        // Opens mouth wide for dragon flame verification
            EyeBlinkNotes = 4,    // Alternates left & right eye winks for musical note emission
        };

        struct CameraFrame
        {
            std::vector<uint8_t> rgba; // tightly packed RGBA8, row 0 = top
            uint32_t width = 0;
            uint32_t height = 0;
            uint64_t serial = 0;       // strictly monotonic (>= 1 whenever valid)
            double timestamp = 0.0;
        };

        class CameraCapture
        {
        public:
            struct Impl;

            CameraCapture();
            ~CameraCapture();

            CameraCapture(const CameraCapture &) = delete;
            CameraCapture &operator=(const CameraCapture &) = delete;

            static std::vector<CameraDevice> enumerateDevices();

            bool openCamera(int device_index = 0, const CameraConfig &config = CameraConfig(),
                            std::string *error = nullptr);
            bool openFile(const std::string &path, std::string *error = nullptr);
            bool openTestPattern(const CameraConfig &config = CameraConfig(),
                                 SyntheticPoseMode pose_mode = SyntheticPoseMode::AutoChoreography);
            void close();

            void setSyntheticPoseMode(SyntheticPoseMode mode);
            SyntheticPoseMode syntheticPoseMode() const;

            bool isOpen() const;
            bool isRunning() const;
            bool isLiveCamera() const;
            bool isFileSource() const;
            bool isTestPattern() const;
            std::string deviceName() const;

            // Copies the newest frame if its serial is newer than the last read.
            bool readLatest(CameraFrame &out);

            // Advances the synthetic actor deterministically by `seconds` (or sets exact time).
            void tick(double seconds);

            // Synthesizes synchronized ground-truth landmarks/blendshapes/gestures
            // matching the procedural actor rendered at timestamp `t`.
            static void synthesizeActorResult(double t, SyntheticPoseMode mode,
                                              int width, int height,
                                              ExpressionStateMachine &expr_fsm,
                                              const VisionSettings &settings,
                                              VisionResult &out);

        private:
            std::unique_ptr<Impl> impl_;
        };

    } // namespace Vision
} // namespace Genesis

#endif /* __GENESIS_VISION_CAMERA_CAPTURE_HPP__ */
