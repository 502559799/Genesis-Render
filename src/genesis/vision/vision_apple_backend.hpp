/*
 * Genesis Render - Optional macOS Vision.framework hardware backend.
 *
 * Provides zero-overhead Apple Neural Engine face contour & 21-joint hand pose
 * detection when VisionBackend::AppleVision is selected on macOS.
 * Fixes both pitfalls identified in cross-solution review:
 *   - Missing eye contour protection (`left_eye_observed` / `right_eye_observed`)
 *   - Isotropic pixel-space aspect ratios (`image_width` x `image_height`)
 */
#ifndef __GENESIS_VISION_APPLE_BACKEND_HPP__
#define __GENESIS_VISION_APPLE_BACKEND_HPP__

#include "vision/vision_types.hpp"

namespace Genesis
{
    namespace Vision
    {
#if defined(__APPLE__)
        bool runAppleVisionBackend(const ImageView &image, const VisionSettings &settings,
                                   std::vector<FaceResult> &out_faces,
                                   std::vector<HandResult> &out_hands,
                                   VisionStats &stats);
#else
        inline bool runAppleVisionBackend(const ImageView &, const VisionSettings &,
                                          std::vector<FaceResult> &,
                                          std::vector<HandResult> &,
                                          VisionStats &)
        {
            return false;
        }
#endif
    } // namespace Vision
} // namespace Genesis

#endif /* __GENESIS_VISION_APPLE_BACKEND_HPP__ */
