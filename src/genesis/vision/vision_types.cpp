/*
 * Genesis Render - Vision constants, gesture labels, and ARKit blendshape names.
 */
#include "vision/vision_types.hpp"

namespace Genesis
{
    namespace Vision
    {
        namespace
        {
            const char *kGestureLabels[kGestureCount] = {
                "None",
                "Closed_Fist",
                "Open_Palm",
                "Pointing_Up",
                "Thumb_Down",
                "Thumb_Up",
                "Victory",
                "ILoveYou",
            };

            // Exact 52-channel order from mediapipe/tasks/cc/vision/face_landmarker/face_blendshapes_graph.cc.
            const char *kBlendshapeNames[kBlendshapeCount] = {
                "_neutral",        "browDownLeft",     "browDownRight",      "browInnerUp",
                "browOuterUpLeft", "browOuterUpRight", "cheekPuff",          "cheekSquintLeft",
                "cheekSquintRight","eyeBlinkLeft",     "eyeBlinkRight",      "eyeLookDownLeft",
                "eyeLookDownRight","eyeLookInLeft",    "eyeLookInRight",     "eyeLookOutLeft",
                "eyeLookOutRight", "eyeLookUpLeft",    "eyeLookUpRight",     "eyeSquintLeft",
                "eyeSquintRight",  "eyeWideLeft",      "eyeWideRight",       "jawForward",
                "jawLeft",         "jawOpen",          "jawRight",           "mouthClose",
                "mouthDimpleLeft", "mouthDimpleRight", "mouthFrownLeft",     "mouthFrownRight",
                "mouthFunnel",     "mouthLeft",        "mouthLowerDownLeft", "mouthLowerDownRight",
                "mouthPressLeft",  "mouthPressRight",  "mouthPucker",        "mouthRight",
                "mouthRollLower",  "mouthRollUpper",   "mouthShrugLower",    "mouthShrugUpper",
                "mouthSmileLeft",  "mouthSmileRight",  "mouthStretchLeft",   "mouthStretchRight",
                "mouthUpperUpLeft","mouthUpperUpRight","noseSneerLeft",      "noseSneerRight",
            };
        } // namespace

        const char *gestureLabel(int index)
        {
            return (index >= 0 && index < kGestureCount) ? kGestureLabels[index] : "None";
        }

        const char *blendshapeName(int index)
        {
            return (index >= 0 && index < kBlendshapeCount) ? kBlendshapeNames[index] : "";
        }

        const char *visionBackendName(VisionBackend backend)
        {
            switch (backend)
            {
            case VisionBackend::AppleVision: return "Apple Vision (Native)";
            case VisionBackend::MediaPipeTFLite:
            default: return "MediaPipe Tasks (7-Model TFLite)";
            }
        }

        bool isAppleVisionBackendAvailable()
        {
#if GENESIS_PLATFORM_MACOS
            return true;
#else
            return false;
#endif
        }

    } // namespace Vision
} // namespace Genesis
