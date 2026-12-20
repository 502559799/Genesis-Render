#pragma once

#include "foundation_layer/math/math.hpp"
#include <cstdint>
#include <string>
#include <vector>

namespace Genesis::ECS
{
    // Scene data describes the request, not permission. The host owns the
    // physical device and may refuse it even when the component is enabled.
    struct CameraCaptureComponent
    {
        static constexpr const char *kComponentName = "CameraCapture";
        bool enabled = true;
        int32_t device = 0, width = 1280, height = 720, fps = 30, inference_fps = 20;
        bool mirror = true, background = true;

        // Transient fields, never serialized.
        bool tree_visible = true;
        bool live = false;
        std::string status = "idle";
        uint64_t frame_id = 0;
        int32_t frame_width = 0, frame_height = 0;
    };

    struct FaceTrackerComponent
    {
        static constexpr const char *kComponentName = "FaceTracker";
        bool enabled = true;
        std::string source; // CameraCapture entity name; empty uses the active capture.
        float pucker_threshold = 0.45f;

        // Position is in the mirrored, aspect-filled viewport (top-left, normalized).
        bool tracked = false, puckering = false, mouth_open = false, blink = false;
        float confidence = 0, pucker = 0, funnel = 0, jaw_open = 0, smile = 0;
        Math::Vec3 mouth_position{}, face_direction{};
        std::vector<Math::Vec3> landmarks;
        std::vector<float> blendshapes;
        uint64_t frame_id = 0;
    };

    struct HandTrackerComponent
    {
        static constexpr const char *kComponentName = "HandTracker";
        bool enabled = true;
        std::string source;
        int32_t hand_index = 0;

        bool tracked = false;
        float confidence = 0, pinch = 0, openness = 0;
        std::string gesture, handedness;
        Math::Vec3 index_tip{}, velocity{};
        std::vector<Math::Vec3> landmarks;
        uint64_t frame_id = 0;
    };
}
