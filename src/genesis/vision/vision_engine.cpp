/*
 * Genesis Render - Dual-core Vision Engine implementation.
 */
#include "vision/vision_engine.hpp"

#include "vision/ml/tflite_model.hpp"
#include "vision/vision_apple_backend.hpp"
#include "vision/vision_image.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

namespace Genesis
{
    namespace Vision
    {
        namespace
        {
            constexpr float kPi = 3.14159265358979323846f;
            constexpr int kFaceDetectorSize = 128;
            constexpr int kFaceLandmarkSize = 256;
            constexpr int kHandDetectorSize = 192;
            constexpr int kHandLandmarkSize = 224;

            float saturate(float v) { return std::max(0.0f, std::min(1.0f, v)); }

            struct Anchor
            {
                float x_center = 0.0f;
                float y_center = 0.0f;
                float w = 1.0f;
                float h = 1.0f;
            };

            float sigmoid(float x)
            {
                if (x >= 0.0f) return 1.0f / (1.0f + std::exp(-x));
                const float e = std::exp(x);
                return e / (1.0f + e);
            }

            std::vector<Anchor> buildAnchors(int input_size, int num_layers, const std::vector<int> &strides,
                                             float min_scale, float max_scale, bool fixed_anchor_size)
            {
                std::vector<Anchor> anchors;
                if (static_cast<int>(strides.size()) != num_layers) return anchors;
                int layer = 0;
                while (layer < num_layers)
                {
                    std::vector<float> scales;
                    int last_same = layer;
                    while (last_same < static_cast<int>(strides.size()) &&
                           strides[static_cast<size_t>(last_same)] == strides[static_cast<size_t>(layer)])
                    {
                        const float scale = num_layers == 1
                            ? (min_scale + max_scale) * 0.5f
                            : min_scale + (max_scale - min_scale) * static_cast<float>(last_same) /
                                              static_cast<float>(num_layers - 1);
                        scales.push_back(scale);
                        const float scale_next = last_same == num_layers - 1
                            ? 1.0f
                            : min_scale + (max_scale - min_scale) * static_cast<float>(last_same + 1) /
                                              static_cast<float>(num_layers - 1);
                        scales.push_back(std::sqrt(scale * scale_next));
                        ++last_same;
                    }
                    const int feature = static_cast<int>(
                        std::ceil(static_cast<float>(input_size) / static_cast<float>(strides[static_cast<size_t>(layer)])));
                    for (int y = 0; y < feature; ++y)
                    {
                        for (int x = 0; x < feature; ++x)
                        {
                            for (size_t a = 0; a < scales.size(); ++a)
                            {
                                Anchor anchor;
                                anchor.x_center = (static_cast<float>(x) + 0.5f) / static_cast<float>(feature);
                                anchor.y_center = (static_cast<float>(y) + 0.5f) / static_cast<float>(feature);
                                anchor.w = fixed_anchor_size ? 1.0f : scales[a];
                                anchor.h = fixed_anchor_size ? 1.0f : scales[a];
                                anchors.push_back(anchor);
                            }
                        }
                    }
                    layer = last_same;
                }
                return anchors;
            }

            float rectIoU(const Detection &a, const Detection &b)
            {
                const float ax0 = a.rect.x_center - a.rect.width * 0.5f;
                const float ay0 = a.rect.y_center - a.rect.height * 0.5f;
                const float ax1 = ax0 + a.rect.width;
                const float ay1 = ay0 + a.rect.height;
                const float bx0 = b.rect.x_center - b.rect.width * 0.5f;
                const float by0 = b.rect.y_center - b.rect.height * 0.5f;
                const float bx1 = bx0 + b.rect.width;
                const float by1 = by0 + b.rect.height;
                const float ix0 = std::max(ax0, bx0);
                const float iy0 = std::max(ay0, by0);
                const float ix1 = std::min(ax1, bx1);
                const float iy1 = std::min(ay1, by1);
                const float iw = std::max(0.0f, ix1 - ix0);
                const float ih = std::max(0.0f, iy1 - iy0);
                const float inter = iw * ih;
                const float area_a = std::max(0.0f, a.rect.width) * std::max(0.0f, a.rect.height);
                const float area_b = std::max(0.0f, b.rect.width) * std::max(0.0f, b.rect.height);
                const float uni = area_a + area_b - inter;
                return uni > 1e-9f ? inter / uni : 0.0f;
            }

            std::vector<Detection> weightedNms(std::vector<Detection> detections, float threshold)
            {
                std::vector<Detection> result;
                std::sort(detections.begin(), detections.end(),
                          [](const Detection &a, const Detection &b) { return a.score > b.score; });
                while (!detections.empty())
                {
                    const Detection &first = detections.front();
                    std::vector<Detection> candidates;
                    std::vector<Detection> remained;
                    candidates.reserve(detections.size());
                    for (size_t i = 0; i < detections.size(); ++i)
                    {
                        if (rectIoU(detections[i], first) > threshold)
                            candidates.push_back(detections[i]);
                        else
                            remained.push_back(detections[i]);
                    }
                    Detection merged = first;
                    if (!candidates.empty())
                    {
                        float total = 0.0f;
                        float wxmin = 0.0f, wymin = 0.0f, wxmax = 0.0f, wymax = 0.0f;
                        const size_t kp_count = first.keypoints.size();
                        std::vector<float> kx(kp_count, 0.0f), ky(kp_count, 0.0f);
                        for (const Detection &c : candidates)
                        {
                            total += c.score;
                            const float xmin = c.rect.x_center - c.rect.width * 0.5f;
                            const float ymin = c.rect.y_center - c.rect.height * 0.5f;
                            wxmin += xmin * c.score;
                            wymin += ymin * c.score;
                            wxmax += (xmin + c.rect.width) * c.score;
                            wymax += (ymin + c.rect.height) * c.score;
                            for (size_t k = 0; k < kp_count && k < c.keypoints.size(); ++k)
                            {
                                kx[k] += c.keypoints[k].x * c.score;
                                ky[k] += c.keypoints[k].y * c.score;
                            }
                        }
                        if (total > 0.0f)
                        {
                            merged.rect.x_center = (wxmin + wxmax) * 0.5f / total;
                            merged.rect.y_center = (wymin + wymax) * 0.5f / total;
                            merged.rect.width = (wxmax - wxmin) / total;
                            merged.rect.height = (wymax - wymin) / total;
                            for (size_t k = 0; k < kp_count && k < merged.keypoints.size(); ++k)
                            {
                                merged.keypoints[k].x = kx[k] / total;
                                merged.keypoints[k].y = ky[k] / total;
                            }
                        }
                    }
                    result.push_back(merged);
                    if (remained.size() == detections.size()) break;
                    detections = std::move(remained);
                    if (result.size() > 64) break;
                }
                return result;
            }

            Point2 landmarkCenter(const std::vector<Landmark> &landmarks, const int *indices, int count)
            {
                Point2 c{0.5f, 0.5f};
                if (landmarks.empty() || count <= 0) return c;
                c = Point2{0.0f, 0.0f};
                for (int i = 0; i < count; ++i)
                {
                    const int idx = std::max(0, std::min(indices[i], static_cast<int>(landmarks.size()) - 1));
                    c.x += landmarks[static_cast<size_t>(idx)].x;
                    c.y += landmarks[static_cast<size_t>(idx)].y;
                }
                c.x /= static_cast<float>(count);
                c.y /= static_cast<float>(count);
                return c;
            }

            float handLandmarkRotation(const std::vector<Landmark> &landmarks, int image_width, int image_height)
            {
                if (landmarks.size() < kHandLandmarkCount) return 0.0f;
                const float x0 = landmarks[0].x * static_cast<float>(std::max(1, image_width));
                const float y0 = landmarks[0].y * static_cast<float>(std::max(1, image_height));
                float x1 = (landmarks[4].x + landmarks[8].x) * 0.5f;
                float y1 = (landmarks[4].y + landmarks[8].y) * 0.5f;
                x1 = (x1 + landmarks[6].x) * 0.5f * static_cast<float>(std::max(1, image_width));
                y1 = (y1 + landmarks[6].y) * 0.5f * static_cast<float>(std::max(1, image_height));
                return normalizeRadians(kPi * 0.5f - std::atan2(-(y1 - y0), x1 - x0));
            }

            const int kBlendshapeSubset[146] = {
                0,   1,   4,   5,   6,   7,   8,   10,  13,  14,  17,  21,  33,  37,  39,
                40,  46,  52,  53,  54,  55,  58,  61,  63,  65,  66,  67,  70,  78,  80,
                81,  82,  84,  87,  88,  91,  93,  95,  103, 105, 107, 109, 127, 132, 133,
                136, 144, 145, 146, 148, 149, 150, 152, 153, 154, 155, 157, 158, 159, 160,
                161, 162, 163, 168, 172, 173, 176, 178, 181, 185, 191, 195, 197, 234, 246,
                249, 251, 263, 267, 269, 270, 276, 282, 283, 284, 285, 288, 291, 293, 295,
                296, 297, 300, 308, 310, 311, 312, 314, 317, 318, 321, 323, 324, 332, 334,
                336, 338, 356, 361, 362, 365, 373, 374, 375, 377, 378, 379, 380, 381, 382,
                384, 385, 386, 387, 388, 389, 390, 397, 398, 400, 402, 405, 409, 415, 454,
                466, 468, 469, 470, 471, 472, 473, 474, 475, 476, 477,
            };

            struct FaceTrack
            {
                bool valid = false;
                int missed = 0;
                Rect rect;
                FaceResult result;
            };

            struct HandTrack
            {
                bool valid = false;
                int missed = 0;
                Rect rect;
                HandResult result;
                std::array<float, kGestureCount> smoothed_scores{};
                bool has_smoothed = false;
            };
        } // namespace

        void evaluateHandGeometryIsotropic(HandResult &hand, int image_width, int image_height,
                                           bool assign_fallback_gesture)
        {
            if (hand.landmarks.size() < kHandLandmarkCount) return;

            const float img_w = static_cast<float>(std::max(1, image_width));
            const float img_h = static_cast<float>(std::max(1, image_height));
            const float min_side_px = std::max(1.0f, std::min(img_w, img_h));

            const int palm_indices[5] = {0, 5, 9, 13, 17};
            hand.palm_center = landmarkCenter(hand.landmarks, palm_indices, 5);

            const float palm_px = std::max(
                landmarkPixelDistance(hand.landmarks[0], hand.landmarks[9], image_width, image_height),
                landmarkPixelDistance(hand.landmarks[5], hand.landmarks[17], image_width, image_height));
            hand.palm_size = palm_px / min_side_px;
            if (palm_px <= 1e-3f) return;

            auto to_px = [&](int idx) -> Point2 {
                return Point2{hand.landmarks[(size_t)idx].x * img_w,
                              hand.landmarks[(size_t)idx].y * img_h};
            };

            const Point2 wrist_px = to_px(0);
            const Point2 palm_c_px{hand.palm_center.x * img_w, hand.palm_center.y * img_h};

            const int mcps[4] = {5, 9, 13, 17};
            const int pips[4] = {6, 10, 14, 18};
            const int tips[4] = {8, 12, 16, 20};

            int extended_fingers = 0;
            int curled_fingers = 0;
            float openness_accum = 0.0f;

            for (int f = 0; f < 4; ++f)
            {
                const Point2 mcp = to_px(mcps[f]);
                const Point2 pip = to_px(pips[f]);
                const Point2 tip = to_px(tips[f]);

                float ax = pip.x - wrist_px.x;
                float ay = pip.y - wrist_px.y;
                const float alen = std::sqrt(ax * ax + ay * ay);
                float proj_ext = 0.0f;
                if (alen > 1e-4f)
                {
                    ax /= alen;
                    ay /= alen;
                    proj_ext = ((tip.x - pip.x) * ax + (tip.y - pip.y) * ay) / palm_px;
                }

                const float tip_palm_dist = std::hypot(tip.x - palm_c_px.x, tip.y - palm_c_px.y) / palm_px;
                const float mcp_palm_dist = std::max(0.25f, std::hypot(mcp.x - palm_c_px.x, mcp.y - palm_c_px.y) / palm_px);
                const float radial_ratio = tip_palm_dist / mcp_palm_dist;

                const float finger_open = saturate((proj_ext + 0.05f) / 0.52f) * 0.6f +
                                          saturate((radial_ratio - 0.95f) / 1.05f) * 0.4f;
                openness_accum += finger_open;

                if (proj_ext > 0.18f && radial_ratio > 1.32f) ++extended_fingers;
                if (proj_ext < 0.08f || radial_ratio < 1.15f) ++curled_fingers;
            }

            // Thumb openness relative to index MCP / pinky MCP span in pixel space.
            const Point2 thumb_tip = to_px(4);
            const Point2 index_mcp = to_px(5);
            const Point2 index_tip = to_px(8);
            const float thumb_index_mcp = std::hypot(thumb_tip.x - index_mcp.x, thumb_tip.y - index_mcp.y) / palm_px;
            const float thumb_open = saturate((thumb_index_mcp - 0.35f) / 0.55f);

            hand.openness = saturate(openness_accum * 0.21f + thumb_open * 0.16f);
            const float pinch_dist = std::hypot(thumb_tip.x - index_tip.x, thumb_tip.y - index_tip.y) / palm_px;
            hand.pinch = saturate(1.0f - (pinch_dist - 0.18f) / 0.65f);

            hand.open_palm_score = saturate(
                (static_cast<float>(extended_fingers) - 2.0f) * 0.42f +
                saturate((hand.openness - 0.55f) / 0.35f) * 0.45f);
            hand.fist_score = (extended_fingers <= 1)
                ? saturate(static_cast<float>(curled_fingers) * 0.22f +
                           saturate((0.42f - hand.openness) / 0.32f) * 0.45f)
                : 0.0f;

            if (assign_fallback_gesture)
            {
                hand.gesture.scores.fill(0.0f);
                if (hand.open_palm_score >= 0.58f && extended_fingers >= 3)
                {
                    hand.gesture.index = 2; // Open_Palm
                    hand.gesture.label = gestureLabel(2);
                    hand.gesture.score = std::max(0.65f, hand.open_palm_score);
                    hand.gesture.scores[2] = hand.gesture.score;
                }
                else if (hand.fist_score >= 0.52f && extended_fingers == 0)
                {
                    hand.gesture.index = 1; // Closed_Fist
                    hand.gesture.label = gestureLabel(1);
                    hand.gesture.score = std::max(0.65f, hand.fist_score);
                    hand.gesture.scores[1] = hand.gesture.score;
                }
                else
                {
                    hand.gesture.index = 0;
                    hand.gesture.label = "None";
                    hand.gesture.score = 1.0f - std::max(hand.open_palm_score, hand.fist_score);
                    hand.gesture.scores[0] = hand.gesture.score;
                }
            }
        }

        void evaluateFaceGeometryIsotropic(FaceResult &face, int image_width, int image_height)
        {
            if (face.landmarks.size() < 400) return;

            const float img_w = static_cast<float>(std::max(1, image_width));
            const float img_h = static_cast<float>(std::max(1, image_height));
            const float min_side_px = std::max(1.0f, std::min(img_w, img_h));

            // Anatomical anchors from MediaPipe 478 canonical mesh:
            // Inner lips: 13 (upper), 14 (lower); mouth corners: 61 (left), 291 (right)
            // Left eye: corners 33, 133; lids (159,145) & (158,153)
            // Right eye: corners 362, 263; lids (386,374) & (385,380)
            face.mouth_center = Point2{
                (face.landmarks[13].x + face.landmarks[14].x) * 0.5f,
                (face.landmarks[13].y + face.landmarks[14].y) * 0.5f,
            };
            face.left_eye_center = Point2{
                (face.landmarks[33].x + face.landmarks[133].x) * 0.5f,
                (face.landmarks[159].y + face.landmarks[145].y) * 0.5f,
            };
            face.right_eye_center = Point2{
                (face.landmarks[362].x + face.landmarks[263].x) * 0.5f,
                (face.landmarks[386].y + face.landmarks[374].y) * 0.5f,
            };

            const float face_w_px = landmarkPixelDistance(face.landmarks[234], face.landmarks[454], image_width, image_height);
            const float face_h_px = landmarkPixelDistance(face.landmarks[10], face.landmarks[152], image_width, image_height);
            face.face_scale = std::max(face_w_px, face_h_px) / min_side_px;

            const float mouth_h_px = landmarkPixelDistance(face.landmarks[13], face.landmarks[14], image_width, image_height);
            const float mouth_w_px = landmarkPixelDistance(face.landmarks[61], face.landmarks[291], image_width, image_height);
            if (mouth_w_px > 2.0f)
            {
                face.mouth_observed = true;
                const float geom_jaw = saturate((mouth_h_px / mouth_w_px - 0.045f) / 0.42f);
                const float geom_smile = saturate((mouth_w_px / std::max(face_w_px, 1.0f) - 0.36f) / 0.16f);
                face.jaw_open = face.blendshapes.empty() ? geom_jaw : std::max(face.jaw_open, geom_jaw * 0.92f);
                face.smile = face.blendshapes.empty() ? geom_smile : std::max(face.smile, geom_smile * 0.85f);
            }

            const float le_w_px = landmarkPixelDistance(face.landmarks[33], face.landmarks[133], image_width, image_height);
            if (le_w_px > 2.0f)
            {
                face.left_eye_observed = true;
                const float le_h_px = 0.5f * (
                    landmarkPixelDistance(face.landmarks[159], face.landmarks[145], image_width, image_height) +
                    landmarkPixelDistance(face.landmarks[158], face.landmarks[153], image_width, image_height));
                const float ear_l = le_h_px / le_w_px;
                const float geom_blink_l = saturate((0.24f - ear_l) / 0.145f);
                face.eye_blink_left = face.blendshapes.empty() ? geom_blink_l : std::max(face.eye_blink_left, geom_blink_l * 0.9f);
            }

            const float re_w_px = landmarkPixelDistance(face.landmarks[362], face.landmarks[263], image_width, image_height);
            if (re_w_px > 2.0f)
            {
                face.right_eye_observed = true;
                const float re_h_px = 0.5f * (
                    landmarkPixelDistance(face.landmarks[386], face.landmarks[374], image_width, image_height) +
                    landmarkPixelDistance(face.landmarks[385], face.landmarks[380], image_width, image_height));
                const float ear_r = re_h_px / re_w_px;
                const float geom_blink_r = saturate((0.24f - ear_r) / 0.145f);
                face.eye_blink_right = face.blendshapes.empty() ? geom_blink_r : std::max(face.eye_blink_right, geom_blink_r * 0.9f);
            }
        }

        void ExpressionStateMachine::reset()
        {
            initialized_ = false;
            smooth_jaw_ = 0.0f;
            smooth_blink_l_ = 0.0f;
            smooth_blink_r_ = 0.0f;
            smooth_smile_ = 0.0f;
            mouth_open_ = false;
            left_armed_ = true;
            right_armed_ = true;
            left_cooldown_ = 0;
            right_cooldown_ = 0;
        }

        void ExpressionStateMachine::update(FaceResult &face, const VisionSettings &settings)
        {
            face.mouth_open_event = false;
            face.blink_left_event = false;
            face.blink_right_event = false;
            face.blink = false;

            if (!face.valid)
            {
                reset();
                return;
            }

            if (left_cooldown_ > 0) --left_cooldown_;
            if (right_cooldown_ > 0) --right_cooldown_;

            const float raw_jaw = face.mouth_observed ? saturate(face.jaw_open) : smooth_jaw_;
            const float raw_bl = face.left_eye_observed ? saturate(face.eye_blink_left) : smooth_blink_l_;
            const float raw_br = face.right_eye_observed ? saturate(face.eye_blink_right) : smooth_blink_r_;
            const float raw_smile = face.mouth_observed ? saturate(face.smile) : smooth_smile_;

            if (!initialized_)
            {
                smooth_jaw_ = raw_jaw;
                smooth_blink_l_ = raw_bl;
                smooth_blink_r_ = raw_br;
                smooth_smile_ = raw_smile;
                initialized_ = true;
            }
            else
            {
                smooth_jaw_ = smooth_jaw_ * 0.32f + raw_jaw * 0.68f;
                smooth_blink_l_ = smooth_blink_l_ * 0.22f + raw_bl * 0.78f;
                smooth_blink_r_ = smooth_blink_r_ * 0.22f + raw_br * 0.78f;
                smooth_smile_ = smooth_smile_ * 0.45f + raw_smile * 0.55f;
            }

            face.jaw_open = smooth_jaw_;
            face.eye_blink_left = smooth_blink_l_;
            face.eye_blink_right = smooth_blink_r_;
            face.smile = smooth_smile_;

            const float mouth_enter = std::max(settings.mouth_open_enter, settings.mouth_open_exit + 0.04f);
            if (face.mouth_observed)
            {
                if (!mouth_open_ && smooth_jaw_ >= mouth_enter)
                {
                    mouth_open_ = true;
                    face.mouth_open_event = true;
                }
                else if (mouth_open_ && smooth_jaw_ <= settings.mouth_open_exit)
                {
                    mouth_open_ = false;
                }
            }
            face.mouth_open = mouth_open_;

            const float blink_enter = std::max(settings.blink_enter, settings.blink_exit + 0.05f);
            const int cooldown = std::max(1, settings.blink_cooldown_frames);

            // Left eye edge detector — guarded by `left_eye_observed`.
            if (face.left_eye_observed)
            {
                if (left_armed_ && raw_bl >= blink_enter && left_cooldown_ == 0)
                {
                    left_armed_ = false;
                    left_cooldown_ = cooldown;
                    face.blink_left_event = true;
                }
                else if (!left_armed_ && raw_bl <= settings.blink_exit)
                {
                    left_armed_ = true;
                }
            }

            // Right eye edge detector — guarded by `right_eye_observed`.
            if (face.right_eye_observed)
            {
                if (right_armed_ && raw_br >= blink_enter && right_cooldown_ == 0)
                {
                    right_armed_ = false;
                    right_cooldown_ = cooldown;
                    face.blink_right_event = true;
                }
                else if (!right_armed_ && raw_br <= settings.blink_exit)
                {
                    right_armed_ = true;
                }
            }

            face.blink = face.blink_left_event || face.blink_right_event;
        }

        struct VisionEngine::Impl
        {
            ML::Interpreter face_detector;
            ML::Interpreter face_landmarks;
            ML::Interpreter face_blendshapes;
            ML::Interpreter hand_detector;
            ML::Interpreter hand_landmarks;
            ML::Interpreter gesture_embedder;
            ML::Interpreter gesture_classifier;

            std::vector<Anchor> face_anchors;
            std::vector<Anchor> hand_anchors;
            std::vector<float> tensor_scratch;

            FaceTrack face_track;
            std::vector<HandTrack> hand_tracks;
            ExpressionStateMachine expr_fsm;
            int frame_index = 0;
            bool loaded = false;

            bool loadModel(ML::Interpreter &interpreter, const std::string &dir, const char *file,
                           std::string &error)
            {
                std::string path = dir;
                if (!path.empty() && path.back() != '/' && path.back() != '\\') path += "/";
                path += file;
                std::string err;
                if (!interpreter.loadFromFile(path, &err))
                {
                    error = "failed to load " + path + ": " + err;
                    return false;
                }
                interpreter.setThreadCount(4);
                return true;
            }

            bool initialize(const std::string &dir, std::string &error)
            {
                loaded = loadModel(face_detector, dir, "face_detector.tflite", error) &&
                         loadModel(face_landmarks, dir, "face_landmarks_detector.tflite", error) &&
                         loadModel(face_blendshapes, dir, "face_blendshapes.tflite", error) &&
                         loadModel(hand_detector, dir, "hand_detector.tflite", error) &&
                         loadModel(hand_landmarks, dir, "hand_landmarks_detector.tflite", error) &&
                         loadModel(gesture_embedder, dir, "gesture_embedder.tflite", error) &&
                         loadModel(gesture_classifier, dir, "canned_gesture_classifier.tflite", error);
                if (!loaded) return false;

                face_anchors = buildAnchors(kFaceDetectorSize, 4, {8, 16, 16, 16}, 0.1484375f, 0.75f, true);
                hand_anchors = buildAnchors(kHandDetectorSize, 4, {8, 16, 16, 16}, 0.1484375f, 0.75f, true);
                if (face_anchors.size() != 896 || hand_anchors.size() != 2016)
                {
                    error = "SSD anchor generation mismatch";
                    loaded = false;
                    return false;
                }
                expr_fsm.reset();
                return true;
            }

            bool detectObjects(ML::Interpreter &model, const ImageView &image, int tensor_size,
                               bool keep_aspect, BorderMode border, float range_min, float range_max,
                               const std::vector<Anchor> &anchors, int num_boxes, int num_coords,
                               int keypoint_offset, int num_keypoints, float min_score,
                               std::vector<Detection> &out, std::string *error)
            {
                ML::Tensor *input = model.inputTensor(0);
                if (!input) return false;
                const size_t needed = static_cast<size_t>(tensor_size) * static_cast<size_t>(tensor_size) * 3u;
                tensor_scratch.resize(needed);
                Rect roi;
                float matrix[16];
                std::array<float, 4> letterbox;
                if (!imageToTensor(image, roi, tensor_size, tensor_size, keep_aspect, border,
                                   range_min, range_max, tensor_scratch.data(), matrix, letterbox))
                {
                    if (error) *error = "image preprocessing failed";
                    return false;
                }
                if (input->elementCount() != needed)
                {
                    if (error) *error = "detector input tensor size mismatch";
                    return false;
                }
                std::memcpy(input->floats(), tensor_scratch.data(), needed * sizeof(float));

                std::string run_error;
                if (!model.run(&run_error))
                {
                    if (error) *error = run_error;
                    return false;
                }
                const ML::Tensor *boxes = model.outputTensor(0);
                const ML::Tensor *scores = model.outputTensor(1);
                if (!boxes || !scores || static_cast<int>(boxes->elementCount()) < num_boxes * num_coords)
                {
                    if (error) *error = "detector output tensor mismatch";
                    return false;
                }
                const float *raw_boxes = boxes->floats();
                const float *raw_scores = scores->floats();
                const float scale = static_cast<float>(tensor_size);

                std::vector<Detection> candidates;
                for (int i = 0; i < num_boxes; ++i)
                {
                    float score = std::max(-100.0f, std::min(100.0f, raw_scores[i]));
                    score = sigmoid(score);
                    if (score < min_score) continue;
                    const float *rb = raw_boxes + static_cast<size_t>(i) * static_cast<size_t>(num_coords);
                    const Anchor &anchor = anchors[static_cast<size_t>(i)];

                    Detection det;
                    det.score = score;
                    det.rect.x_center = rb[0] / scale * anchor.w + anchor.x_center;
                    det.rect.y_center = rb[1] / scale * anchor.h + anchor.y_center;
                    det.rect.width = rb[2] / scale * anchor.w;
                    det.rect.height = rb[3] / scale * anchor.h;
                    det.keypoints.resize(static_cast<size_t>(num_keypoints));
                    for (int k = 0; k < num_keypoints; ++k)
                    {
                        const float kx = rb[keypoint_offset + k * 2];
                        const float ky = rb[keypoint_offset + k * 2 + 1];
                        det.keypoints[static_cast<size_t>(k)].x = kx / scale * anchor.w + anchor.x_center;
                        det.keypoints[static_cast<size_t>(k)].y = ky / scale * anchor.h + anchor.y_center;
                    }
                    candidates.push_back(std::move(det));
                }
                std::vector<Detection> merged = weightedNms(std::move(candidates), 0.3f);
                out.clear();
                out.reserve(merged.size());
                for (const Detection &det : merged)
                {
                    Detection projected = projectDetection(matrix, det);
                    projected.rect.x_center = std::max(-0.5f, std::min(1.5f, projected.rect.x_center));
                    projected.rect.y_center = std::max(-0.5f, std::min(1.5f, projected.rect.y_center));
                    out.push_back(std::move(projected));
                }
                return true;
            }

            bool inferFace(const ImageView &image, const Rect &roi_in, FaceResult &out, bool with_blendshapes)
            {
                ML::Tensor *input = face_landmarks.inputTensor(0);
                if (!input) return false;
                const size_t needed = static_cast<size_t>(kFaceLandmarkSize) * static_cast<size_t>(kFaceLandmarkSize) * 3u;
                tensor_scratch.resize(needed);
                float matrix[16];
                std::array<float, 4> letterbox;
                if (!imageToTensor(image, roi_in, kFaceLandmarkSize, kFaceLandmarkSize, false,
                                   BorderMode::Replicate, 0.0f, 1.0f, tensor_scratch.data(), matrix, letterbox))
                    return false;
                std::memcpy(input->floats(), tensor_scratch.data(), needed * sizeof(float));

                std::string run_error;
                if (!face_landmarks.run(&run_error)) return false;

                const ML::Tensor *landmark_tensor = face_landmarks.outputTensor(0);
                const ML::Tensor *presence_tensor = face_landmarks.outputTensor(1);
                if (!landmark_tensor || !presence_tensor) return false;
                const float presence = sigmoid(presence_tensor->floats()[0]);
                out = FaceResult{};
                out.presence = presence;
                if (presence < 0.25f) return true;

                const float *raw = landmark_tensor->floats();
                out.landmarks.resize(kFaceLandmarkCount);
                const float inv = 1.0f / static_cast<float>(kFaceLandmarkSize);
                for (int i = 0; i < kFaceLandmarkCount; ++i)
                {
                    Landmark lm;
                    lm.x = raw[i * 3 + 0] * inv;
                    lm.y = raw[i * 3 + 1] * inv;
                    lm.z = raw[i * 3 + 2] * inv;
                    out.landmarks[static_cast<size_t>(i)] = projectLandmark(matrix, lm);
                }
                out.valid = true;

                const int img_w = static_cast<int>(image.width);
                const int img_h = static_cast<int>(image.height);
                out.rect = rectFromLandmarks(out.landmarks, img_w, img_h, 1.5f, true);
                if (out.landmarks.size() > 263)
                {
                    out.rect.rotation = computeRotation(
                        Point2{out.landmarks[33].x, out.landmarks[33].y},
                        Point2{out.landmarks[263].x, out.landmarks[263].y},
                        img_w, img_h, 0.0f);
                }

                if (with_blendshapes)
                {
                    ML::Tensor *bs_input = face_blendshapes.inputTensor(0);
                    const size_t bs_needed = 146u * 2u;
                    if (bs_input && bs_input->elementCount() >= bs_needed)
                    {
                        float *dst = bs_input->floats();
                        for (int i = 0; i < 146; ++i)
                        {
                            const int idx = std::max(0, std::min(kBlendshapeSubset[i],
                                                                 static_cast<int>(out.landmarks.size()) - 1));
                            dst[i * 2 + 0] = out.landmarks[static_cast<size_t>(idx)].x * static_cast<float>(img_w);
                            dst[i * 2 + 1] = out.landmarks[static_cast<size_t>(idx)].y * static_cast<float>(img_h);
                        }
                        std::string bs_error;
                        if (face_blendshapes.run(&bs_error))
                        {
                            const ML::Tensor *bs_out = face_blendshapes.outputTensor(0);
                            if (bs_out && bs_out->elementCount() >= static_cast<size_t>(kBlendshapeCount))
                            {
                                out.blendshapes.assign(bs_out->floats(), bs_out->floats() + kBlendshapeCount);
                                out.jaw_open = out.blendshapes[kBlendshapeJawOpen];
                                out.eye_blink_left = out.blendshapes[kBlendshapeEyeBlinkLeft];
                                out.eye_blink_right = out.blendshapes[kBlendshapeEyeBlinkRight];
                                out.smile = (out.blendshapes[kBlendshapeMouthSmileLeft] +
                                             out.blendshapes[kBlendshapeMouthSmileRight]) * 0.5f;
                            }
                        }
                    }
                }

                // Populate anatomical anchors, observation flags, and isotropic pixel-space
                // geometric fusion (works for both real faces and synthetic actors).
                evaluateFaceGeometryIsotropic(out, img_w, img_h);
                if (!with_blendshapes)
                {
                    out.blendshapes.clear();
                }
                return true;
            }

            bool classifyGesture(HandResult &hand, int image_width, int image_height)
            {
                if (hand.landmarks.size() != kHandLandmarkCount) return false;
                ML::Tensor *hand_in = gesture_embedder.inputTensor(0);
                ML::Tensor *handedness_in = gesture_embedder.inputTensor(1);
                ML::Tensor *world_in = gesture_embedder.inputTensor(2);
                if (!hand_in || !handedness_in || !world_in) return false;

                const float max_dim = static_cast<float>(std::max(1, std::max(image_width, image_height)));
                const float ws = static_cast<float>(std::max(1, image_width)) / max_dim;
                const float hs = static_cast<float>(std::max(1, image_height)) / max_dim;
                std::vector<Landmark> screen(kHandLandmarkCount);
                for (int i = 0; i < kHandLandmarkCount; ++i)
                {
                    screen[static_cast<size_t>(i)].x = (hand.landmarks[static_cast<size_t>(i)].x - 0.5f) * ws + 0.5f;
                    screen[static_cast<size_t>(i)].y = (hand.landmarks[static_cast<size_t>(i)].y - 0.5f) * hs + 0.5f;
                    screen[static_cast<size_t>(i)].z = hand.landmarks[static_cast<size_t>(i)].z;
                }

                auto normalizeObject = [](std::vector<Landmark> &pts)
                {
                    if (pts.empty()) return;
                    const Landmark origin = pts[0];
                    float min_x = 1e30f, min_y = 1e30f, max_x = -1e30f, max_y = -1e30f;
                    for (Landmark &p : pts)
                    {
                        p.x -= origin.x;
                        p.y -= origin.y;
                        p.z -= origin.z;
                        min_x = std::min(min_x, p.x);
                        max_x = std::max(max_x, p.x);
                        min_y = std::min(min_y, p.y);
                        max_y = std::max(max_y, p.y);
                    }
                    const float scale = std::max(max_x - min_x, max_y - min_y) + 1e-5f;
                    if (scale > 1e-12f)
                    {
                        for (Landmark &p : pts)
                        {
                            p.x /= scale;
                            p.y /= scale;
                            p.z /= scale;
                        }
                    }
                };
                normalizeObject(screen);
                std::vector<Landmark> world = hand.world_landmarks;
                if (world.size() != kHandLandmarkCount) world = screen;
                else normalizeObject(world);

                float *hand_dst = hand_in->floats();
                float *world_dst = world_in->floats();
                for (int i = 0; i < kHandLandmarkCount; ++i)
                {
                    hand_dst[i * 3 + 0] = screen[static_cast<size_t>(i)].x;
                    hand_dst[i * 3 + 1] = screen[static_cast<size_t>(i)].y;
                    hand_dst[i * 3 + 2] = screen[static_cast<size_t>(i)].z;
                    world_dst[i * 3 + 0] = world[static_cast<size_t>(i)].x;
                    world_dst[i * 3 + 1] = world[static_cast<size_t>(i)].y;
                    world_dst[i * 3 + 2] = world[static_cast<size_t>(i)].z;
                }
                handedness_in->floats()[0] = hand.handedness;

                std::string run_error;
                if (!gesture_embedder.run(&run_error)) return false;
                ML::Tensor *embedding = gesture_embedder.outputTensor(0);
                ML::Tensor *classifier_in = gesture_classifier.inputTensor(0);
                if (!embedding || !classifier_in || classifier_in->elementCount() != embedding->elementCount())
                    return false;
                std::memcpy(classifier_in->floats(), embedding->floats(),
                            embedding->elementCount() * sizeof(float));
                if (!gesture_classifier.run(&run_error)) return false;

                const ML::Tensor *scores = gesture_classifier.outputTensor(0);
                if (!scores || static_cast<int>(scores->elementCount()) < kGestureCount) return false;
                int best = 0;
                for (int i = 1; i < kGestureCount; ++i)
                    if (scores->floats()[i] > scores->floats()[best]) best = i;
                hand.gesture.index = best;
                hand.gesture.label = gestureLabel(best);
                hand.gesture.score = scores->floats()[best];
                for (int i = 0; i < kGestureCount; ++i)
                    hand.gesture.scores[static_cast<size_t>(i)] = scores->floats()[i];
                return true;
            }

            bool inferHand(const ImageView &image, const Rect &roi_in, HandResult &out, bool with_gesture)
            {
                ML::Tensor *input = hand_landmarks.inputTensor(0);
                if (!input) return false;
                const size_t needed = static_cast<size_t>(kHandLandmarkSize) * static_cast<size_t>(kHandLandmarkSize) * 3u;
                tensor_scratch.resize(needed);
                float matrix[16];
                std::array<float, 4> letterbox;
                if (!imageToTensor(image, roi_in, kHandLandmarkSize, kHandLandmarkSize, false,
                                   BorderMode::Replicate, 0.0f, 1.0f, tensor_scratch.data(), matrix, letterbox))
                    return false;
                std::memcpy(input->floats(), tensor_scratch.data(), needed * sizeof(float));

                std::string run_error;
                if (!hand_landmarks.run(&run_error)) return false;

                const ML::Tensor *landmark_tensor = hand_landmarks.outputTensor(0);
                const ML::Tensor *presence_tensor = hand_landmarks.outputTensor(1);
                const ML::Tensor *handedness_tensor = hand_landmarks.outputTensor(2);
                const ML::Tensor *world_tensor = hand_landmarks.outputTensor(3);
                if (!landmark_tensor || !presence_tensor || !handedness_tensor || !world_tensor) return false;

                out = HandResult{};
                out.presence = presence_tensor->floats()[0];
                if (out.presence < 0.25f) return true;

                const float *raw = landmark_tensor->floats();
                const float inv = 1.0f / static_cast<float>(kHandLandmarkSize);
                const float inv_z = 1.0f / (static_cast<float>(kHandLandmarkSize) * 0.4f);
                out.landmarks.resize(kHandLandmarkCount);
                for (int i = 0; i < kHandLandmarkCount; ++i)
                {
                    Landmark lm;
                    lm.x = raw[i * 3 + 0] * inv;
                    lm.y = raw[i * 3 + 1] * inv;
                    lm.z = raw[i * 3 + 2] * inv_z;
                    out.landmarks[static_cast<size_t>(i)] = projectLandmark(matrix, lm);
                }
                out.valid = true;

                const float right_score = saturate(handedness_tensor->floats()[0]);
                out.handedness = right_score;
                out.handedness_label = right_score >= 0.5f ? "Right" : "Left";

                const float *world = world_tensor->floats();
                out.world_landmarks.resize(kHandLandmarkCount);
                const float c = std::cos(roi_in.rotation);
                const float s = std::sin(roi_in.rotation);
                for (int i = 0; i < kHandLandmarkCount; ++i)
                {
                    const float wx = world[i * 3 + 0];
                    const float wy = world[i * 3 + 1];
                    Landmark lm;
                    lm.x = c * wx - s * wy;
                    lm.y = s * wx + c * wy;
                    lm.z = world[i * 3 + 2];
                    out.world_landmarks[static_cast<size_t>(i)] = lm;
                }

                const int img_w = static_cast<int>(image.width);
                const int img_h = static_cast<int>(image.height);
                out.rect = rectFromLandmarks(out.landmarks, img_w, img_h, 1.0f, false);
                out.rect.rotation = handLandmarkRotation(out.landmarks, img_w, img_h);
                transformRect(out.rect, img_w, img_h, 2.0f, 2.0f, 0.0f, -0.1f, true);

                evaluateHandGeometryIsotropic(out, img_w, img_h, false);
                if (with_gesture)
                {
                    classifyGesture(out, img_w, img_h);
                    // Complement "None" when geometry unambiguously shows 4-finger open palm or tight fist
                    // (e.g. rotated hands or four-finger spread without thumb).
                    if ((out.gesture.index == 0 || out.gesture.score < 0.45f) && out.open_palm_score >= 0.72f)
                    {
                        out.gesture.index = 2;
                        out.gesture.label = gestureLabel(2);
                        out.gesture.score = std::max(out.gesture.score, out.open_palm_score);
                        out.gesture.scores[2] = out.gesture.score;
                    }
                    else if ((out.gesture.index == 0 || out.gesture.score < 0.45f) && out.fist_score >= 0.72f)
                    {
                        out.gesture.index = 1;
                        out.gesture.label = gestureLabel(1);
                        out.gesture.score = std::max(out.gesture.score, out.fist_score);
                        out.gesture.scores[1] = out.gesture.score;
                    }
                }
                return true;
            }

            bool processFace(const ImageView &image, VisionSettings &settings, FaceResult &out, VisionStats &stats)
            {
                const auto start = std::chrono::steady_clock::now();
                const bool need_detect = !face_track.valid ||
                                         face_track.missed > 0 ||
                                         settings.face_detect_interval <= 1 ||
                                         (frame_index % settings.face_detect_interval) == 0;
                Rect roi;
                bool have_roi = false;
                if (need_detect)
                {
                    std::vector<Detection> detections;
                    std::string error;
                    if (detectObjects(face_detector, image, kFaceDetectorSize, true, BorderMode::Zero,
                                      -1.0f, 1.0f, face_anchors, 896, 16, 4, 6,
                                      settings.min_face_confidence, detections, &error) &&
                        !detections.empty())
                    {
                        const Detection &best = detections.front();
                        roi = best.rect;
                        if (best.keypoints.size() > 1)
                        {
                            roi.rotation = computeRotation(best.keypoints[0], best.keypoints[1],
                                                           static_cast<int>(image.width),
                                                           static_cast<int>(image.height), 0.0f);
                        }
                        transformRect(roi, static_cast<int>(image.width), static_cast<int>(image.height),
                                      1.5f, 1.5f, 0.0f, 0.0f, true);
                        have_roi = true;
                    }
                }
                if (!have_roi && face_track.valid)
                {
                    roi = face_track.rect;
                    have_roi = true;
                }
                if (!have_roi)
                {
                    face_track.valid = false;
                    expr_fsm.reset();
                    return false;
                }

                FaceResult result;
                if (!inferFace(image, roi, result, settings.enable_expressions))
                {
                    face_track.valid = false;
                    expr_fsm.reset();
                    return false;
                }

                if (result.valid && result.presence >= settings.min_presence_confidence)
                {
                    if (settings.enable_expressions)
                        expr_fsm.update(result, settings);
                    else
                        expr_fsm.reset();

                    face_track.rect = result.rect;
                    face_track.result = result;
                    face_track.valid = true;
                    face_track.missed = 0;
                    out = std::move(result);
                    stats.face_detections = 1;
                }
                else
                {
                    ++face_track.missed;
                    if (face_track.missed > 4)
                    {
                        face_track.valid = false;
                        expr_fsm.reset();
                    }
                }

                stats.face_ms = std::chrono::duration<double, std::milli>(
                                    std::chrono::steady_clock::now() - start)
                                    .count();
                return out.valid;
            }

            void matchHandTracks(const std::vector<Detection> &detections, const ImageView &image,
                                 VisionSettings &settings)
            {
                const int img_w = static_cast<int>(image.width);
                const int img_h = static_cast<int>(image.height);
                std::vector<bool> used(detections.size(), false);
                for (HandTrack &track : hand_tracks)
                {
                    if (!track.valid) continue;
                    float best_dist = 1e30f;
                    int best = -1;
                    for (size_t i = 0; i < detections.size(); ++i)
                    {
                        if (used[i]) continue;
                        const float dx = detections[i].rect.x_center - track.rect.x_center;
                        const float dy = detections[i].rect.y_center - track.rect.y_center;
                        const float d = std::sqrt(dx * dx + dy * dy);
                        const float iou = rectIoU(detections[i], Detection{track.rect, 1.0f, {}});
                        if ((d < 0.30f || iou > 0.10f) && d < best_dist)
                        {
                            best_dist = d;
                            best = static_cast<int>(i);
                        }
                    }
                    if (best >= 0)
                    {
                        used[static_cast<size_t>(best)] = true;
                        Rect roi = detections[static_cast<size_t>(best)].rect;
                        roi.rotation = 0.0f;
                        if (detections[static_cast<size_t>(best)].keypoints.size() > 2)
                        {
                            roi.rotation = computeRotation(detections[static_cast<size_t>(best)].keypoints[0],
                                                           detections[static_cast<size_t>(best)].keypoints[2],
                                                           img_w, img_h, kPi * 0.5f);
                        }
                        transformRect(roi, img_w, img_h, 2.6f, 2.6f, 0.0f, -0.5f, true);
                        track.rect = roi;
                    }
                }
                for (size_t i = 0; i < detections.size(); ++i)
                {
                    if (used[i]) continue;
                    if (static_cast<int>(hand_tracks.size()) >= settings.max_hands) break;
                    HandTrack track;
                    Rect roi = detections[i].rect;
                    roi.rotation = 0.0f;
                    if (detections[i].keypoints.size() > 2)
                    {
                        roi.rotation = computeRotation(detections[i].keypoints[0],
                                                       detections[i].keypoints[2],
                                                       img_w, img_h, kPi * 0.5f);
                    }
                    transformRect(roi, img_w, img_h, 2.6f, 2.6f, 0.0f, -0.5f, true);
                    track.rect = roi;
                    track.valid = true;
                    hand_tracks.push_back(track);
                }
            }

            bool processHands(const ImageView &image, VisionSettings &settings,
                              std::vector<HandResult> &out, VisionStats &stats)
            {
                const auto start = std::chrono::steady_clock::now();
                const bool need_detect = hand_tracks.empty() ||
                                         settings.hand_detect_interval <= 1 ||
                                         (frame_index % settings.hand_detect_interval) == 0;
                if (need_detect)
                {
                    std::vector<Detection> detections;
                    std::string error;
                    if (detectObjects(hand_detector, image, kHandDetectorSize, true, BorderMode::Zero,
                                      0.0f, 1.0f, hand_anchors, 2016, 18, 4, 7,
                                      settings.min_hand_confidence, detections, &error))
                    {
                        if (static_cast<int>(detections.size()) > settings.max_hands)
                            detections.resize(static_cast<size_t>(settings.max_hands));
                        matchHandTracks(detections, image, settings);
                    }
                }

                std::vector<HandTrack> kept;
                kept.reserve(hand_tracks.size());
                for (HandTrack &track : hand_tracks)
                {
                    HandResult result;
                    if (!inferHand(image, track.rect, result, settings.enable_gestures))
                    {
                        ++track.missed;
                        if (track.missed < 3) kept.push_back(track);
                        continue;
                    }
                    if (result.valid && result.presence >= settings.min_presence_confidence)
                    {
                        track.rect = result.rect;
                        track.valid = true;
                        track.missed = 0;
                        if (track.has_smoothed)
                        {
                            for (int i = 0; i < kGestureCount; ++i)
                            {
                                track.smoothed_scores[static_cast<size_t>(i)] =
                                    track.smoothed_scores[static_cast<size_t>(i)] * 0.55f +
                                    result.gesture.scores[static_cast<size_t>(i)] * 0.45f;
                            }
                        }
                        else
                        {
                            track.smoothed_scores = result.gesture.scores;
                            track.has_smoothed = true;
                        }
                        int best = 0;
                        for (int i = 1; i < kGestureCount; ++i)
                        {
                            if (track.smoothed_scores[static_cast<size_t>(i)] >
                                track.smoothed_scores[static_cast<size_t>(best)])
                                best = i;
                        }
                        if (track.has_smoothed && track.smoothed_scores[static_cast<size_t>(best)] > 0.30f)
                        {
                            result.gesture.index = best;
                            result.gesture.label = gestureLabel(best);
                            result.gesture.score = track.smoothed_scores[static_cast<size_t>(best)];
                        }
                        track.result = result;
                        out.push_back(result);
                        kept.push_back(track);
                    }
                    else
                    {
                        ++track.missed;
                        if (track.missed < 3) kept.push_back(track);
                    }
                }
                hand_tracks.swap(kept);
                if (out.size() > static_cast<size_t>(settings.max_hands))
                    out.resize(static_cast<size_t>(settings.max_hands));
                stats.hand_detections = static_cast<int>(out.size());
                stats.hands_ms = std::chrono::duration<double, std::milli>(
                                     std::chrono::steady_clock::now() - start)
                                     .count();
                return !out.empty();
            }

            void shutdown()
            {
                face_track = FaceTrack{};
                hand_tracks.clear();
                expr_fsm.reset();
                loaded = false;
            }
        };

        VisionEngine::VisionEngine() : impl_(std::make_unique<Impl>()) {}
        VisionEngine::~VisionEngine() = default;

        bool VisionEngine::initialize(const std::string &model_dir, std::string *error)
        {
            model_dir_ = model_dir;
            error_.clear();
            if (!impl_->initialize(model_dir, error_))
            {
                if (error) *error = error_;
                return false;
            }
            impl_->frame_index = 0;
            settings_ = VisionSettings{};
            return true;
        }

        void VisionEngine::shutdown()
        {
            impl_->shutdown();
        }

        void VisionEngine::resetTracking()
        {
            impl_->face_track = FaceTrack{};
            impl_->hand_tracks.clear();
            impl_->expr_fsm.reset();
        }

        bool VisionEngine::ready() const { return impl_ && impl_->loaded; }

        bool VisionEngine::process(const ImageView &image, VisionResult &out)
        {
            out = VisionResult{};
            if (!image.rgba || image.width == 0 || image.height == 0) return false;
            if (!impl_->loaded && settings_.backend == VisionBackend::MediaPipeTFLite) return false;

            const auto start = std::chrono::steady_clock::now();
            ++impl_->frame_index;
            out.stats.frame_index = impl_->frame_index;

#if GENESIS_PLATFORM_MACOS
            // Only macOS links the Objective-C++ Vision.framework provider.
            if (settings_.backend == VisionBackend::AppleVision && isAppleVisionBackendAvailable())
            {
                out.stats.active_backend = VisionBackend::AppleVision;
                const bool apple_ok = runAppleVisionBackend(image, settings_, out.faces, out.hands, out.stats);
                if (!apple_ok && impl_->loaded)
                {
                    // Seamless fallback to in-process MediaPipe TFLite if Vision.framework is sandbox-blocked.
                    out.stats.active_backend = VisionBackend::MediaPipeTFLite;
                    FaceResult face;
                    if (settings_.enable_face)
                        impl_->processFace(image, settings_, face, out.stats);
                    if (face.valid && settings_.enable_face_landmarks)
                    {
                        out.faces.push_back(std::move(face));
                        out.has_face = true;
                    }
                    if (settings_.enable_hands)
                        impl_->processHands(image, settings_, out.hands, out.stats);
                    out.has_hand = !out.hands.empty();
                    return true;
                }
                if (!out.faces.empty())
                {
                    if (settings_.enable_expressions)
                        impl_->expr_fsm.update(out.faces.front(), settings_);
                    else
                        impl_->expr_fsm.reset();
                    out.has_face = true;
                }
                else
                {
                    impl_->expr_fsm.reset();
                }
                out.has_hand = !out.hands.empty();
            }
            else
#endif
            {
                out.stats.active_backend = VisionBackend::MediaPipeTFLite;
                FaceResult face;
                if (settings_.enable_face)
                    impl_->processFace(image, settings_, face, out.stats);
                if (face.valid && settings_.enable_face_landmarks)
                {
                    if (!settings_.enable_expressions)
                    {
                        face.jaw_open = 0.0f;
                        face.eye_blink_left = 0.0f;
                        face.eye_blink_right = 0.0f;
                        face.smile = 0.0f;
                        face.mouth_open = false;
                        face.mouth_open_event = false;
                        face.blink_left_event = false;
                        face.blink_right_event = false;
                        face.blink = false;
                    }
                    out.faces.push_back(std::move(face));
                    out.has_face = true;
                }

                if (settings_.enable_hands)
                    impl_->processHands(image, settings_, out.hands, out.stats);
                out.has_hand = !out.hands.empty();
            }

            if (!out.hands.empty())
            {
                const HandResult &hand = out.hands.front();
                out.primary_gesture = hand.gesture.label;
                out.primary_gesture_score = hand.gesture.score;
                out.primary_openness = hand.openness;
                out.primary_palm = hand.palm_center;
                out.palm_size = hand.palm_size;
            }

            out.stats.total_ms = std::chrono::duration<double, std::milli>(
                                     std::chrono::steady_clock::now() - start)
                                     .count();
            return true;
        }

        bool VisionEngine::detectFaces(const ImageView &image, std::vector<Detection> &out)
        {
            std::string error;
            return impl_->detectObjects(impl_->face_detector, image, kFaceDetectorSize, true,
                                        BorderMode::Zero, -1.0f, 1.0f, impl_->face_anchors, 896, 16,
                                        4, 6, settings_.min_face_confidence, out, &error);
        }

        bool VisionEngine::detectHands(const ImageView &image, std::vector<Detection> &out)
        {
            std::string error;
            return impl_->detectObjects(impl_->hand_detector, image, kHandDetectorSize, true,
                                        BorderMode::Zero, 0.0f, 1.0f, impl_->hand_anchors, 2016, 18,
                                        4, 7, settings_.min_hand_confidence, out, &error);
        }

        bool VisionEngine::inferFace(const ImageView &image, const Rect &roi, FaceResult &out)
        {
            return impl_->inferFace(image, roi, out, settings_.enable_expressions);
        }

        bool VisionEngine::inferHand(const ImageView &image, const Rect &roi, HandResult &out)
        {
            return impl_->inferHand(image, roi, out, settings_.enable_gestures);
        }

        bool VisionEngine::classifyGesture(HandResult &hand, int image_width, int image_height)
        {
            return impl_->classifyGesture(hand, image_width, image_height);
        }

    } // namespace Vision
} // namespace Genesis
