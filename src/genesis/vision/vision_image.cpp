/*
 * Genesis Render - MediaPipe-compatible image preprocessing & ROI calculators.
 */
#include "vision/vision_image.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>

namespace Genesis
{
    namespace Vision
    {
        namespace
        {
            constexpr float kPi = 3.14159265358979323846f;
        } // namespace

        float normalizeRadians(float angle)
        {
            return angle - 2.0f * kPi * std::floor((angle - (-kPi)) / (2.0f * kPi));
        }

        float pixelDistance(const Point2 &a, const Point2 &b, int image_width, int image_height)
        {
            const float dx = (a.x - b.x) * static_cast<float>(std::max(1, image_width));
            const float dy = (a.y - b.y) * static_cast<float>(std::max(1, image_height));
            return std::sqrt(dx * dx + dy * dy);
        }

        float landmarkPixelDistance(const Landmark &a, const Landmark &b, int image_width, int image_height)
        {
            const float dx = (a.x - b.x) * static_cast<float>(std::max(1, image_width));
            const float dy = (a.y - b.y) * static_cast<float>(std::max(1, image_height));
            return std::sqrt(dx * dx + dy * dy);
        }

        void getRotatedSubRectMatrix(const Rect &roi, int image_width, int image_height, float matrix[16])
        {
            // Mirrors GetRotatedSubRectToRectTransformMatrix() in
            // mediapipe/calculators/tensor/image_to_tensor_utils.cc.
            const float a = roi.width * static_cast<float>(image_width);
            const float b = roi.height * static_cast<float>(image_height);
            const float c = std::cos(roi.rotation);
            const float d = std::sin(roi.rotation);
            const float e = roi.x_center * static_cast<float>(image_width);
            const float f = roi.y_center * static_cast<float>(image_height);
            const float g = 1.0f / static_cast<float>(std::max(1, image_width));
            const float h = 1.0f / static_cast<float>(std::max(1, image_height));

            matrix[0] = a * c * g;
            matrix[1] = -b * d * g;
            matrix[2] = 0.0f;
            matrix[3] = (-0.5f * a * c + 0.5f * b * d + e) * g;

            matrix[4] = a * d * h;
            matrix[5] = b * c * h;
            matrix[6] = 0.0f;
            matrix[7] = (-0.5f * b * c - 0.5f * a * d + f) * h;

            matrix[8] = 0.0f;
            matrix[9] = 0.0f;
            matrix[10] = a * g;
            matrix[11] = 0.0f;

            matrix[12] = 0.0f;
            matrix[13] = 0.0f;
            matrix[14] = 0.0f;
            matrix[15] = 1.0f;
        }

        std::array<float, 4> padRoi(const Rect &roi_in, int image_width, int image_height,
                                    int tensor_width, int tensor_height, bool keep_aspect, Rect &padded)
        {
            padded = roi_in;
            std::array<float, 4> padding{0.0f, 0.0f, 0.0f, 0.0f};
            if (!keep_aspect || tensor_width <= 0 || tensor_height <= 0 || image_width <= 0 || image_height <= 0)
                return padding;

            const float roi_w = roi_in.width * static_cast<float>(image_width);
            const float roi_h = roi_in.height * static_cast<float>(image_height);
            if (roi_w <= 0.0f || roi_h <= 0.0f) return padding;

            const float tensor_aspect = static_cast<float>(tensor_height) / static_cast<float>(tensor_width);
            const float roi_aspect = roi_h / roi_w;
            float new_w = roi_w;
            float new_h = roi_h;
            if (tensor_aspect > roi_aspect)
            {
                new_h = roi_w * tensor_aspect;
                padding[1] = padding[3] = (1.0f - roi_aspect / tensor_aspect) * 0.5f;
            }
            else
            {
                new_w = roi_h / tensor_aspect;
                padding[0] = padding[2] = (1.0f - tensor_aspect / roi_aspect) * 0.5f;
            }
            padded.width = new_w / static_cast<float>(image_width);
            padded.height = new_h / static_cast<float>(image_height);
            return padding;
        }

        bool imageToTensor(const ImageView &image, const Rect &roi_in, int out_w, int out_h,
                           bool keep_aspect, BorderMode border, float range_min, float range_max,
                           float *tensor, float matrix[16], std::array<float, 4> &letterbox)
        {
            if (!image.rgba || image.width == 0 || image.height == 0 || out_w <= 0 || out_h <= 0 || !tensor)
                return false;
            const uint32_t stride = image.stride ? image.stride : image.width * 4u;

            Rect roi;
            letterbox = padRoi(roi_in, static_cast<int>(image.width), static_cast<int>(image.height),
                               out_w, out_h, keep_aspect, roi);
            getRotatedSubRectMatrix(roi, static_cast<int>(image.width), static_cast<int>(image.height), matrix);

            const float scale = (range_max - range_min) / 255.0f;
            const float offset = range_min;
            const int W = static_cast<int>(image.width);
            const int H = static_cast<int>(image.height);

            // Follows MediaPipe CPU OpenCV warpPerspective convention (u = ox / out_w).
            for (int oy = 0; oy < out_h; ++oy)
            {
                const float v = static_cast<float>(oy) / static_cast<float>(out_h);
                for (int ox = 0; ox < out_w; ++ox)
                {
                    const float u = static_cast<float>(ox) / static_cast<float>(out_w);
                    const float nx = matrix[0] * u + matrix[1] * v + matrix[3];
                    const float ny = matrix[4] * u + matrix[5] * v + matrix[7];
                    const float sx = nx * static_cast<float>(W);
                    const float sy = ny * static_cast<float>(H);
                    float *dst = tensor + (static_cast<size_t>(oy) * static_cast<size_t>(out_w) +
                                           static_cast<size_t>(ox)) * 3u;

                    if (border == BorderMode::Zero &&
                        (sx < -1.0f || sx > static_cast<float>(W) || sy < -1.0f || sy > static_cast<float>(H)))
                    {
                        dst[0] = dst[1] = dst[2] = offset;
                        continue;
                    }

                    int x0 = 0;
                    int y0 = 0;
                    float fx = 0.0f;
                    float fy = 0.0f;
                    if (border == BorderMode::Replicate)
                    {
                        const float cx = std::max(0.0f, std::min(sx, static_cast<float>(W - 1)));
                        const float cy = std::max(0.0f, std::min(sy, static_cast<float>(H - 1)));
                        x0 = static_cast<int>(std::floor(cx));
                        y0 = static_cast<int>(std::floor(cy));
                        fx = cx - static_cast<float>(x0);
                        fy = cy - static_cast<float>(y0);
                        if (x0 >= W) x0 = W - 1;
                        if (y0 >= H) y0 = H - 1;
                    }
                    else
                    {
                        x0 = static_cast<int>(std::floor(sx));
                        y0 = static_cast<int>(std::floor(sy));
                        fx = sx - static_cast<float>(x0);
                        fy = sy - static_cast<float>(y0);
                    }
                    const int x1 = x0 + 1;
                    const int y1 = y0 + 1;
                    float p00[3] = {0.0f, 0.0f, 0.0f};
                    float p01[3] = {0.0f, 0.0f, 0.0f};
                    float p10[3] = {0.0f, 0.0f, 0.0f};
                    float p11[3] = {0.0f, 0.0f, 0.0f};
                    auto fetch = [&](int x, int y, float *out)
                    {
                        if (border == BorderMode::Replicate)
                        {
                            x = std::max(0, std::min(x, W - 1));
                            y = std::max(0, std::min(y, H - 1));
                            const uint8_t *p = image.rgba + static_cast<size_t>(y) * stride +
                                               static_cast<size_t>(x) * 4u;
                            out[0] = static_cast<float>(p[0]);
                            out[1] = static_cast<float>(p[1]);
                            out[2] = static_cast<float>(p[2]);
                        }
                        else if (x >= 0 && x < W && y >= 0 && y < H)
                        {
                            const uint8_t *p = image.rgba + static_cast<size_t>(y) * stride +
                                               static_cast<size_t>(x) * 4u;
                            out[0] = static_cast<float>(p[0]);
                            out[1] = static_cast<float>(p[1]);
                            out[2] = static_cast<float>(p[2]);
                        }
                    };
                    fetch(x0, y0, p00);
                    fetch(x1, y0, p01);
                    fetch(x0, y1, p10);
                    fetch(x1, y1, p11);
                    for (int c = 0; c < 3; ++c)
                    {
                        const float top = p00[c] + (p01[c] - p00[c]) * fx;
                        const float bottom = p10[c] + (p11[c] - p10[c]) * fx;
                        dst[c] = (top + (bottom - top) * fy) * scale + offset;
                    }
                }
            }
            return true;
        }

        Point2 projectPoint(const float matrix[16], const Point2 &point)
        {
            Point2 out;
            out.x = point.x * matrix[0] + point.y * matrix[1] + matrix[3];
            out.y = point.x * matrix[4] + point.y * matrix[5] + matrix[7];
            return out;
        }

        Landmark projectLandmark(const float matrix[16], const Landmark &landmark)
        {
            Landmark out = landmark;
            out.x = landmark.x * matrix[0] + landmark.y * matrix[1] + landmark.z * matrix[2] + matrix[3];
            out.y = landmark.x * matrix[4] + landmark.y * matrix[5] + landmark.z * matrix[6] + matrix[7];
            out.z = landmark.z * projectionZScale(matrix);
            return out;
        }

        float projectionZScale(const float matrix[16])
        {
            const Point2 a = projectPoint(matrix, Point2{0.0f, 0.0f});
            const Point2 b = projectPoint(matrix, Point2{1.0f, 0.0f});
            const float dx = b.x - a.x;
            const float dy = b.y - a.y;
            return std::sqrt(dx * dx + dy * dy);
        }

        Detection projectDetection(const float matrix[16], const Detection &detection)
        {
            Detection out = detection;
            for (Point2 &kp : out.keypoints)
                kp = projectPoint(matrix, kp);

            const float xmin = detection.rect.x_center - detection.rect.width * 0.5f;
            const float ymin = detection.rect.y_center - detection.rect.height * 0.5f;
            const float xmax = xmin + detection.rect.width;
            const float ymax = ymin + detection.rect.height;
            const Point2 corners[4] = {{xmin, ymin}, {xmax, ymin}, {xmax, ymax}, {xmin, ymax}};
            Point2 lo{std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
            Point2 hi{-std::numeric_limits<float>::max(), -std::numeric_limits<float>::max()};
            for (const Point2 &corner : corners)
            {
                const Point2 p = projectPoint(matrix, corner);
                lo.x = std::min(lo.x, p.x);
                lo.y = std::min(lo.y, p.y);
                hi.x = std::max(hi.x, p.x);
                hi.y = std::max(hi.y, p.y);
            }
            out.rect.x_center = (lo.x + hi.x) * 0.5f;
            out.rect.y_center = (lo.y + hi.y) * 0.5f;
            out.rect.width = hi.x - lo.x;
            out.rect.height = hi.y - lo.y;
            out.rect.rotation = 0.0f;
            return out;
        }

        float computeRotation(const Point2 &start, const Point2 &end, int image_width, int image_height,
                              float target_angle_radians)
        {
            const float x0 = start.x * static_cast<float>(std::max(1, image_width));
            const float y0 = start.y * static_cast<float>(std::max(1, image_height));
            const float x1 = end.x * static_cast<float>(std::max(1, image_width));
            const float y1 = end.y * static_cast<float>(std::max(1, image_height));
            return normalizeRadians(target_angle_radians - std::atan2(-(y1 - y0), x1 - x0));
        }

        void transformRect(Rect &rect, int image_width, int image_height,
                           float scale_x, float scale_y, float shift_x, float shift_y, bool square_long)
        {
            const float img_w = static_cast<float>(std::max(1, image_width));
            const float img_h = static_cast<float>(std::max(1, image_height));

            float width = rect.width;
            float height = rect.height;
            const float rotation = rect.rotation;
            if (rotation == 0.0f)
            {
                rect.x_center += width * shift_x;
                rect.y_center += height * shift_y;
            }
            else
            {
                const float x_shift = (img_w * width * shift_x * std::cos(rotation) -
                                       img_h * height * shift_y * std::sin(rotation)) /
                                      img_w;
                const float y_shift = (img_w * width * shift_x * std::sin(rotation) +
                                       img_h * height * shift_y * std::cos(rotation)) /
                                      img_h;
                rect.x_center += x_shift;
                rect.y_center += y_shift;
            }

            // Mirrors MediaPipe RectTransformationCalculator::TransformNormalizedRect:
            // square the longest side in PIXEL coordinates so widescreen 16:9 / 4:3
            // inputs produce a true 1:1 pixel square ROI without horizontal stretching.
            if (square_long)
            {
                const float long_side_px = std::max(width * img_w, height * img_h);
                width = long_side_px / img_w;
                height = long_side_px / img_h;
            }
            rect.width = width * scale_x;
            rect.height = height * scale_y;
        }

        Rect rectFromLandmarks(const std::vector<Landmark> &landmarks, int image_width, int image_height,
                               float scale, bool square_long)
        {
            Rect rect;
            if (landmarks.empty()) return rect;
            float min_x = 1e30f;
            float min_y = 1e30f;
            float max_x = -1e30f;
            float max_y = -1e30f;
            for (const Landmark &lm : landmarks)
            {
                min_x = std::min(min_x, lm.x);
                min_y = std::min(min_y, lm.y);
                max_x = std::max(max_x, lm.x);
                max_y = std::max(max_y, lm.y);
            }
            rect.x_center = (min_x + max_x) * 0.5f;
            rect.y_center = (min_y + max_y) * 0.5f;
            rect.width = std::max(1e-5f, max_x - min_x);
            rect.height = std::max(1e-5f, max_y - min_y);
            rect.rotation = 0.0f;
            transformRect(rect, image_width, image_height, scale, scale, 0.0f, 0.0f, square_long);
            return rect;
        }

    } // namespace Vision
} // namespace Genesis
