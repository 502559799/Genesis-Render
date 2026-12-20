#pragma once

#include "vision/camera_capture.hpp"
#include "vision/vision_components.hpp"

#include <cstdint>
#include <memory>
#include <string>

namespace Genesis::Vision
{
    struct StreamConfig
    {
        int device = 0, width = 1280, height = 720, fps = 30, inference_fps = 20;
        bool face = false, hands = false;
        std::string model_dir;
    };

    // Construct only after the host grants camera access. No file or synthetic fallback.
    class VisionStream
    {
    public:
        explicit VisionStream(const StreamConfig &);
        ~VisionStream();

        // Single consumer. The return value describes only frame delivery. Results are
        // independent: result and result_serial are untouched until another is ready.
        bool poll(CameraFrame &frame, VisionResult &result, uint64_t &result_serial, std::string &status);

    private:
        struct Impl;
        std::unique_ptr<Impl> impl_;
    };

    // Aspect-filled viewport coordinates, not clamped at the crop; z in viewport widths.
    // face_direction is a unit vector (+x right, +y down, +z toward the viewer).
    void updateFace(ECS::FaceTrackerComponent &, const VisionResult &, uint64_t serial,
                    bool mirror, float image_aspect, float viewport_aspect);
    // dt is elapsed seconds between delivered inference samples, not render frames.
    void updateHand(ECS::HandTrackerComponent &, const VisionResult &, uint64_t serial,
                    bool mirror, float image_aspect, float viewport_aspect, float dt);
}
