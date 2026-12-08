/*
 * Genesis Render - MediaPipe-compatible image preprocessing & ROI calculators.
 *
 * Implements exact C++ counterparts of MediaPipe's graph calculators:
 *   - ImageToTensorCalculator / GetRotatedSubRectToRectTransformMatrix
 *   - PadRoi (letterbox with keep_aspect_ratio)
 *   - DetectionsToRectsCalculator (rotation from anatomical keypoints)
 *   - RectTransformationCalculator (isotropic pixel-space square_long + scale/shift)
 *   - LandmarkProjectionCalculator (normalized sub-rect -> full image projection)
 */
#ifndef __GENESIS_VISION_IMAGE_HPP__
#define __GENESIS_VISION_IMAGE_HPP__

#include "vision/vision_types.hpp"

#include <array>
#include <vector>

namespace Genesis
{
    namespace Vision
    {
        enum class BorderMode
        {
            Zero = 0,      // outside pixels map to normalization minimum
            Replicate = 1, // clamp to image edge
        };

        // Wraps radians into [-pi, pi).
        float normalizeRadians(float angle);

        // Isotropic Euclidean distance in pixel coordinates (aspect-ratio invariant).
        float pixelDistance(const Point2 &a, const Point2 &b, int image_width, int image_height);
        float landmarkPixelDistance(const Landmark &a, const Landmark &b, int image_width, int image_height);

        // Rotated sub-rect (normalized image coordinates) -> row-major 4x4 matrix
        // mapping sub-rect [0,1]^2 coordinates back to normalized image coordinates.
        void getRotatedSubRectMatrix(const Rect &roi, int image_width, int image_height, float matrix[16]);

        // Pads a normalized rect so its pixel aspect ratio matches the target tensor
        // when keep_aspect_ratio is enabled. Returns [left, top, right, bottom] padding.
        std::array<float, 4> padRoi(const Rect &roi, int image_width, int image_height,
                                    int tensor_width, int tensor_height, bool keep_aspect, Rect &padded);

        // Bilinearly samples `roi` from an RGBA8 image into an NHWC float32 RGB tensor
        // normalized to [range_min, range_max].
        bool imageToTensor(const ImageView &image, const Rect &roi, int out_w, int out_h,
                           bool keep_aspect, BorderMode border, float range_min, float range_max,
                           float *tensor, float matrix[16], std::array<float, 4> &letterbox);

        // Coordinate projection helpers.
        Point2 projectPoint(const float matrix[16], const Point2 &point);
        Landmark projectLandmark(const float matrix[16], const Landmark &landmark);
        Detection projectDetection(const float matrix[16], const Detection &detection);
        float projectionZScale(const float matrix[16]);

        // DetectionsToRectsCalculator: rotation angle from two anatomical keypoints.
        float computeRotation(const Point2 &start, const Point2 &end, int image_width, int image_height,
                              float target_angle_radians);

        // RectTransformationCalculator (normalized rect variant).
        // IMPORTANT: When `square_long` is true, squaring is performed in PIXEL space
        // (`long_px = max(width * image_width, height * image_height)`), guaranteeing
        // true 1:1 pixel aspect crops on 16:9 / 4:3 non-square camera streams.
        void transformRect(Rect &rect, int image_width, int image_height,
                           float scale_x, float scale_y, float shift_x, float shift_y, bool square_long);

        // Axis-aligned bounding rect of normalized landmarks, scaled and optionally
        // squared in pixel space.
        Rect rectFromLandmarks(const std::vector<Landmark> &landmarks, int image_width, int image_height,
                               float scale, bool square_long);

    } // namespace Vision
} // namespace Genesis

#endif /* __GENESIS_VISION_IMAGE_HPP__ */
