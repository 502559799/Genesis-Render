/*
 * Genesis Render - Cross-platform camera & synthetic actor video front-end.
 */
#include "vision/camera_capture_private.hpp"
#include "vision/vision_engine.hpp"

#include "external/stb_image.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#if !GENESIS_PLATFORM_MACOS && !GENESIS_PLATFORM_LINUX
namespace Genesis
{
    namespace Vision
    {
        std::vector<CameraDevice> cameraPlatformEnumerate() { return {}; }
        bool cameraPlatformOpen(CameraCapture::Impl *, int, const CameraConfig &, std::string *error)
        {
            if (error) *error = "camera capture is not implemented on this platform";
            return false;
        }
        void cameraPlatformClose(CameraCapture::Impl *) {}
    } // namespace Vision
} // namespace Genesis
#endif

namespace Genesis
{
    namespace Vision
    {
        namespace
        {
            constexpr double kPatternFrameInterval = 1.0 / 30.0;
            constexpr float kPi = 3.14159265358979323846f;

            float saturate(float v) { return std::max(0.0f, std::min(1.0f, v)); }
            float smoothstep(float a, float b, float x)
            {
                if (a > b) return 1.0f - smoothstep(b, a, x);
                const float t = saturate((x - a) / std::max(1e-6f, b - a));
                return t * t * (3.0f - 2.0f * t);
            }

            struct ActorKinematics
            {
                float openness = 0.5f;   // 0 = closed fist, 1 = open palm
                float jaw_open = 0.0f;   // [0, 1]
                float blink_l = 0.0f;    // [0, 1]
                float blink_r = 0.0f;    // [0, 1]
                float smile = 0.25f;
                float face_cx = 0.36f;
                float face_cy = 0.46f;
                float hand_cx = 0.72f;
                float hand_cy = 0.54f;
            };

            ActorKinematics computeActorKinematics(double t, SyntheticPoseMode mode)
            {
                ActorKinematics k;
                k.face_cx = 0.35f + 0.015f * std::sin(static_cast<float>(t * 0.9));
                k.face_cy = 0.46f + 0.012f * std::cos(static_cast<float>(t * 1.1));
                k.hand_cx = 0.71f + 0.025f * std::sin(static_cast<float>(t * 1.05));
                k.hand_cy = 0.53f + 0.020f * std::cos(static_cast<float>(t * 0.85));

                switch (mode)
                {
                case SyntheticPoseMode::ClosedFist:
                    k.openness = 0.04f;
                    k.jaw_open = 0.05f;
                    break;
                case SyntheticPoseMode::OpenPalm:
                    k.openness = 0.96f;
                    k.jaw_open = 0.08f;
                    k.smile = 0.55f;
                    break;
                case SyntheticPoseMode::MouthFire:
                    k.openness = 0.78f;
                    k.jaw_open = 0.86f + 0.08f * std::sin(static_cast<float>(t * 6.0));
                    break;
                case SyntheticPoseMode::EyeBlinkNotes:
                {
                    k.openness = 0.65f;
                    k.smile = 0.62f;
                    const float cyc = std::fmod(static_cast<float>(t), 1.6f);
                    if (cyc > 0.18f && cyc < 0.42f)
                        k.blink_l = std::sin((cyc - 0.18f) / 0.24f * kPi);
                    if (cyc > 0.75f && cyc < 0.99f)
                        k.blink_r = std::sin((cyc - 0.75f) / 0.24f * kPi);
                    if (cyc > 1.25f && cyc < 1.49f)
                    {
                        k.blink_l = std::sin((cyc - 1.25f) / 0.24f * kPi);
                        k.blink_r = k.blink_l;
                    }
                    break;
                }
                case SyntheticPoseMode::AutoChoreography:
                default:
                {
                    // Smooth 6.0s cycle: Fist Gather -> Palm Spread -> Mouth Fire + Blinks
                    const float hand_wave = 0.5f + 0.5f * std::sin(static_cast<float>(t * 1.35 - 0.8));
                    k.openness = smoothstep(0.18f, 0.82f, hand_wave);

                    const float mouth_phase = std::fmod(static_cast<float>(t), 4.8f);
                    if (mouth_phase > 1.0f && mouth_phase < 2.8f)
                    {
                        const float env = smoothstep(1.0f, 1.35f, mouth_phase) *
                                          (1.0f - smoothstep(2.45f, 2.8f, mouth_phase));
                        k.jaw_open = env * (0.82f + 0.10f * std::sin(static_cast<float>(t * 7.5)));
                    }
                    else
                    {
                        k.jaw_open = 0.04f;
                    }

                    const float bphase = std::fmod(static_cast<float>(t), 2.4f);
                    if (bphase > 0.30f && bphase < 0.52f)
                    {
                        k.blink_l = std::sin((bphase - 0.30f) / 0.22f * kPi);
                        k.blink_r = k.blink_l;
                    }
                    else if (bphase > 1.45f && bphase < 1.67f)
                    {
                        k.blink_l = std::sin((bphase - 1.45f) / 0.22f * kPi);
                    }
                    k.smile = 0.35f + 0.35f * k.openness;
                    break;
                }
                }
                return k;
            }

            void buildHandJointsPx(const ActorKinematics &k, int width, int height,
                                   Point2 joints_px[kHandLandmarkCount])
            {
                const float min_side = static_cast<float>(std::min(width, height));
                const float scale = min_side * 0.165f;
                const float cx = k.hand_cx * static_cast<float>(width);
                const float cy = k.hand_cy * static_cast<float>(height);

                joints_px[0] = Point2{cx, cy + scale * 0.68f}; // wrist

                // Thumb (1..4)
                const float thumb_ang = -2.15f - k.openness * 0.52f;
                const float thumb_reach = 0.42f + k.openness * 0.56f;
                for (int s = 1; s <= 4; ++s)
                {
                    const float frac = static_cast<float>(s) / 4.0f;
                    const float r = scale * thumb_reach * frac;
                    const float curl = (1.0f - k.openness) * (s >= 3 ? 0.34f : 0.0f) * scale;
                    joints_px[s] = Point2{
                        joints_px[0].x + std::cos(thumb_ang) * r + curl,
                        joints_px[0].y + std::sin(thumb_ang) * r * 0.92f - scale * 0.12f * frac};
                }

                // Four fingers: Index(5..8), Middle(9..12), Ring(13..16), Pinky(17..20)
                const float base_angles[4] = {-1.82f, -1.59f, -1.39f, -1.18f};
                const float spread_angles[4] = {-1.95f, -1.61f, -1.33f, -1.04f};
                const float lengths[4] = {0.94f, 1.04f, 0.96f, 0.78f};

                for (int f = 0; f < 4; ++f)
                {
                    const int base_idx = 5 + f * 4;
                    const float ang = base_angles[f] * (1.0f - k.openness) + spread_angles[f] * k.openness;
                    const float mcp_r = scale * 0.66f;
                    const Point2 mcp{
                        joints_px[0].x + std::cos(ang) * mcp_r,
                        joints_px[0].y + std::sin(ang) * mcp_r};
                    joints_px[base_idx + 0] = mcp;

                    const float dir_x = std::cos(ang);
                    const float dir_y = std::sin(ang);
                    const float flen = scale * lengths[f];

                    // Curled fingers fold inward toward palm center; open fingers extend radially.
                    const Point2 pip_open{mcp.x + dir_x * flen * 0.38f, mcp.y + dir_y * flen * 0.38f};
                    const Point2 dip_open{mcp.x + dir_x * flen * 0.68f, mcp.y + dir_y * flen * 0.68f};
                    const Point2 tip_open{mcp.x + dir_x * flen * 0.98f, mcp.y + dir_y * flen * 0.98f};

                    const Point2 pip_fist{mcp.x + dir_x * flen * 0.18f, mcp.y + dir_y * flen * 0.18f};
                    const Point2 dip_fist{mcp.x - dir_x * flen * 0.04f, mcp.y + flen * 0.14f};
                    const Point2 tip_fist{cx + (f - 1.5f) * scale * 0.12f, cy + scale * 0.18f};

                    auto lerp2 = [](const Point2 &a, const Point2 &b, float u) {
                        return Point2{a.x + (b.x - a.x) * u, a.y + (b.y - a.y) * u};
                    };
                    joints_px[base_idx + 1] = lerp2(pip_fist, pip_open, k.openness);
                    joints_px[base_idx + 2] = lerp2(dip_fist, dip_open, k.openness);
                    joints_px[base_idx + 3] = lerp2(tip_fist, tip_open, k.openness);
                }
            }

            void blendPixel(std::vector<uint8_t> &rgba, int w, int h, int x, int y,
                            uint8_t r, uint8_t g, uint8_t b, float alpha)
            {
                if (x < 0 || x >= w || y < 0 || y >= h || alpha <= 0.0f) return;
                const float a = saturate(alpha);
                uint8_t *p = rgba.data() + (static_cast<size_t>(y) * static_cast<size_t>(w) +
                                            static_cast<size_t>(x)) * 4u;
                p[0] = static_cast<uint8_t>(p[0] * (1.0f - a) + r * a);
                p[1] = static_cast<uint8_t>(p[1] * (1.0f - a) + g * a);
                p[2] = static_cast<uint8_t>(p[2] * (1.0f - a) + b * a);
                p[3] = 255;
            }

            void drawDiscAA(std::vector<uint8_t> &rgba, int w, int h, float cx, float cy,
                            float rx, float ry, uint8_t r, uint8_t g, uint8_t b, float alpha = 1.0f)
            {
                if (rx <= 0.5f || ry <= 0.5f) return;
                const int x0 = std::max(0, static_cast<int>(std::floor(cx - rx - 2.0f)));
                const int x1 = std::min(w - 1, static_cast<int>(std::ceil(cx + rx + 2.0f)));
                const int y0 = std::max(0, static_cast<int>(std::floor(cy - ry - 2.0f)));
                const int y1 = std::min(h - 1, static_cast<int>(std::ceil(cy + ry + 2.0f)));
                const float feather = 1.5f / std::max(1.0f, std::min(rx, ry));
                for (int y = y0; y <= y1; ++y)
                {
                    const float dy = (static_cast<float>(y) + 0.5f - cy) / ry;
                    for (int x = x0; x <= x1; ++x)
                    {
                        const float dx = (static_cast<float>(x) + 0.5f - cx) / rx;
                        const float d = std::sqrt(dx * dx + dy * dy);
                        if (d <= 1.0f + feather)
                        {
                            const float cov = 1.0f - smoothstep(1.0f - feather, 1.0f + feather, d);
                            blendPixel(rgba, w, h, x, y, r, g, b, alpha * cov);
                        }
                    }
                }
            }

            void drawCapsuleAA(std::vector<uint8_t> &rgba, int w, int h, Point2 a, Point2 b,
                               float radius, uint8_t cr, uint8_t cg, uint8_t cb, float alpha = 1.0f)
            {
                const int x0 = std::max(0, static_cast<int>(std::floor(std::min(a.x, b.x) - radius - 2.0f)));
                const int x1 = std::min(w - 1, static_cast<int>(std::ceil(std::max(a.x, b.x) + radius + 2.0f)));
                const int y0 = std::max(0, static_cast<int>(std::floor(std::min(a.y, b.y) - radius - 2.0f)));
                const int y1 = std::min(h - 1, static_cast<int>(std::ceil(std::max(a.y, b.y) + radius + 2.0f)));
                const float vx = b.x - a.x;
                const float vy = b.y - a.y;
                const float vv = std::max(1e-4f, vx * vx + vy * vy);
                for (int y = y0; y <= y1; ++y)
                {
                    const float py = static_cast<float>(y) + 0.5f;
                    for (int x = x0; x <= x1; ++x)
                    {
                        const float px = static_cast<float>(x) + 0.5f;
                        const float u = saturate(((px - a.x) * vx + (py - a.y) * vy) / vv);
                        const float dx = px - (a.x + vx * u);
                        const float dy = py - (a.y + vy * u);
                        const float d = std::sqrt(dx * dx + dy * dy);
                        if (d <= radius + 1.2f)
                        {
                            const float cov = 1.0f - smoothstep(radius - 1.0f, radius + 1.2f, d);
                            blendPixel(rgba, w, h, x, y, cr, cg, cb, alpha * cov);
                        }
                    }
                }
            }

            void makeSyntheticActorFrame(std::vector<uint8_t> &rgba, uint32_t width, uint32_t height,
                                         double t, SyntheticPoseMode mode)
            {
                const int W = static_cast<int>(width);
                const int H = static_cast<int>(height);
                rgba.resize(static_cast<size_t>(W) * static_cast<size_t>(H) * 4u);

                // Studio backdrop gradient with subtle vignette & grid.
                for (int y = 0; y < H; ++y)
                {
                    const float v = static_cast<float>(y) / static_cast<float>(std::max(1, H));
                    for (int x = 0; x < W; ++x)
                    {
                        const float u = static_cast<float>(x) / static_cast<float>(std::max(1, W));
                        const float dx = u - 0.5f, dy = v - 0.5f;
                        const float vig = std::max(0.35f, 1.0f - (dx * dx + dy * dy) * 0.95f);
                        uint8_t *p = rgba.data() + (static_cast<size_t>(y) * static_cast<size_t>(W) +
                                                    static_cast<size_t>(x)) * 4u;
                        int r = static_cast<int>((14.0f + 20.0f * (1.0f - v) + 10.0f * u) * vig);
                        int g = static_cast<int>((20.0f + 30.0f * (1.0f - v)) * vig);
                        int b = static_cast<int>((38.0f + 46.0f * (1.0f - v * 0.6f)) * vig);
                        if ((x % 80 == 0) || (y % 80 == 0))
                        {
                            r += 5;
                            g += 8;
                            b += 12;
                        }
                        p[0] = static_cast<uint8_t>(std::min(255, r));
                        p[1] = static_cast<uint8_t>(std::min(255, g));
                        p[2] = static_cast<uint8_t>(std::min(255, b));
                        p[3] = 255;
                    }
                }

                const ActorKinematics k = computeActorKinematics(t, mode);
                const float min_side = static_cast<float>(std::min(W, H));

                // 1) Stylized studio actor head & expressive face on the left.
                const float fcx = k.face_cx * static_cast<float>(W);
                const float fcy = k.face_cy * static_cast<float>(H);
                const float frx = min_side * 0.145f;
                const float fry = min_side * 0.185f;

                // Shoulders & neck silhouette
                drawDiscAA(rgba, W, H, fcx, fcy + fry * 1.65f, frx * 1.85f, fry * 0.85f, 38, 52, 78, 0.95f);
                drawDiscAA(rgba, W, H, fcx, fcy + fry * 0.95f, frx * 0.42f, fry * 0.42f, 198, 154, 132, 0.98f);
                // Hair back & head oval
                drawDiscAA(rgba, W, H, fcx, fcy - fry * 0.10f, frx * 1.08f, fry * 1.06f, 34, 30, 42, 0.98f);
                drawDiscAA(rgba, W, H, fcx, fcy, frx, fry, 226, 182, 158, 0.98f);
                // Subtle cheek warmth
                drawDiscAA(rgba, W, H, fcx - frx * 0.52f, fcy + fry * 0.12f, frx * 0.24f, fry * 0.14f, 236, 148, 140, 0.28f);
                drawDiscAA(rgba, W, H, fcx + frx * 0.52f, fcy + fry * 0.12f, frx * 0.24f, fry * 0.14f, 236, 148, 140, 0.28f);

                // Eyes (open vs blink)
                auto draw_eye = [&](float ex, float ey, float blink) {
                    const float ew = frx * 0.26f;
                    const float eh = std::max(1.6f, fry * 0.105f * (1.0f - 0.90f * saturate(blink)));
                    // Eyebrow
                    drawCapsuleAA(rgba, W, H,
                                  Point2{ex - ew * 1.05f, ey - fry * 0.16f},
                                  Point2{ex + ew * 1.05f, ey - fry * 0.18f},
                                  std::max(1.8f, min_side * 0.006f), 54, 42, 46, 0.90f);
                    if (blink < 0.78f)
                    {
                        drawDiscAA(rgba, W, H, ex, ey, ew, eh, 248, 250, 255, 0.98f);
                        drawDiscAA(rgba, W, H, ex, ey, ew * 0.48f, std::min(eh * 0.95f, ew * 0.48f), 46, 86, 128, 0.98f);
                        drawDiscAA(rgba, W, H, ex, ey, ew * 0.24f, std::min(eh * 0.85f, ew * 0.24f), 18, 22, 30, 0.98f);
                        drawDiscAA(rgba, W, H, ex - ew * 0.15f, ey - eh * 0.25f, ew * 0.10f, ew * 0.10f, 255, 255, 255, 0.9f);
                    }
                    else
                    {
                        drawCapsuleAA(rgba, W, H, Point2{ex - ew, ey}, Point2{ex + ew, ey},
                                      std::max(1.8f, min_side * 0.0055f), 82, 56, 54, 0.95f);
                    }
                };
                draw_eye(fcx - frx * 0.38f, fcy - fry * 0.14f, k.blink_l);
                draw_eye(fcx + frx * 0.38f, fcy - fry * 0.14f, k.blink_r);

                // Nose bridge
                drawCapsuleAA(rgba, W, H,
                              Point2{fcx, fcy - fry * 0.10f},
                              Point2{fcx, fcy + fry * 0.14f},
                              std::max(1.5f, min_side * 0.005f), 196, 148, 126, 0.65f);

                // Mouth (closed smile <-> wide open mouth)
                const float mx = fcx;
                const float my = fcy + fry * 0.42f;
                const float mw = frx * (0.36f + 0.10f * k.smile);
                const float mh = std::max(2.2f, fry * (0.045f + 0.26f * k.jaw_open));
                drawDiscAA(rgba, W, H, mx, my, mw * 1.12f, mh * 1.24f, 192, 86, 94, 0.95f);
                if (k.jaw_open > 0.12f)
                {
                    drawDiscAA(rgba, W, H, mx, my, mw * 0.88f, mh * 0.86f, 44, 18, 26, 0.98f);
                    drawDiscAA(rgba, W, H, mx, my - mh * 0.58f, mw * 0.62f, mh * 0.22f, 245, 244, 248, 0.90f);
                }

                // 2) Articulated 21-joint hand on the right (fist <-> open palm).
                Point2 joints[kHandLandmarkCount];
                buildHandJointsPx(k, W, H, joints);
                const float palm_thick = std::max(3.0f, min_side * 0.022f);
                const float finger_thick = std::max(2.5f, min_side * 0.015f);

                // Palm polygon fill via thick capsules
                const int palm_ring[6] = {0, 1, 5, 9, 13, 17};
                for (int i = 0; i < 6; ++i)
                {
                    drawCapsuleAA(rgba, W, H, joints[palm_ring[i]], joints[palm_ring[(i + 1) % 6]],
                                  palm_thick, 222, 176, 150, 0.96f);
                }
                drawDiscAA(rgba, W, H,
                           (joints[0].x + joints[5].x + joints[17].x) / 3.0f,
                           (joints[0].y + joints[5].y + joints[17].y) / 3.0f,
                           min_side * 0.068f, min_side * 0.072f, 224, 178, 152, 0.98f);

                const int chains[5][4] = {
                    {1, 2, 3, 4},
                    {5, 6, 7, 8},
                    {9, 10, 11, 12},
                    {13, 14, 15, 16},
                    {17, 18, 19, 20},
                };
                for (int f = 0; f < 5; ++f)
                {
                    drawCapsuleAA(rgba, W, H, joints[0], joints[chains[f][0]], finger_thick * 1.15f, 218, 172, 146, 0.95f);
                    for (int s = 0; s < 3; ++s)
                    {
                        const float r = finger_thick * (1.0f - 0.10f * static_cast<float>(s));
                        drawCapsuleAA(rgba, W, H, joints[chains[f][s]], joints[chains[f][s + 1]],
                                      r, 230, 186, 160, 0.98f);
                    }
                }
            }
        } // namespace

        void CameraCapture::synthesizeActorResult(double t, SyntheticPoseMode mode,
                                                  int width, int height,
                                                  ExpressionStateMachine &expr_fsm,
                                                  const VisionSettings &settings,
                                                  VisionResult &out)
        {
            out = VisionResult{};
            const int W = std::max(1, width);
            const int H = std::max(1, height);
            const float inv_w = 1.0f / static_cast<float>(W);
            const float inv_h = 1.0f / static_cast<float>(H);
            const float min_side = static_cast<float>(std::min(W, H));

            const ActorKinematics k = computeActorKinematics(t, mode);

            if (settings.enable_face)
            {
                FaceResult face;
                face.valid = true;
                face.presence = 0.98f;
                const float fcx = k.face_cx * static_cast<float>(W);
                const float fcy = k.face_cy * static_cast<float>(H);
                const float frx = min_side * 0.145f;
                const float fry = min_side * 0.185f;

                face.rect.x_center = k.face_cx;
                face.rect.y_center = k.face_cy;
                face.rect.width = (frx * 2.1f) * inv_w;
                face.rect.height = (fry * 2.1f) * inv_h;
                face.face_scale = (fry * 2.0f) / min_side;

                face.mouth_observed = true;
                face.left_eye_observed = true;
                face.right_eye_observed = true;

                face.mouth_center = Point2{fcx * inv_w, (fcy + fry * 0.42f) * inv_h};
                face.left_eye_center = Point2{(fcx - frx * 0.38f) * inv_w, (fcy - fry * 0.14f) * inv_h};
                face.right_eye_center = Point2{(fcx + frx * 0.38f) * inv_w, (fcy - fry * 0.14f) * inv_h};

                // Populate oval contour + eye/mouth contours for landmark overlay visualization.
                auto push_ellipse = [&](float cx, float cy, float rx, float ry, int n) {
                    std::vector<Point2> poly;
                    poly.reserve(static_cast<size_t>(n + 1));
                    for (int i = 0; i <= n; ++i)
                    {
                        const float a = static_cast<float>(i) / static_cast<float>(n) * 2.0f * kPi;
                        const Point2 pt{(cx + std::cos(a) * rx) * inv_w,
                                        (cy + std::sin(a) * ry) * inv_h};
                        poly.push_back(pt);
                        if (i < n) face.landmarks.push_back(Landmark{pt.x, pt.y, 0.0f});
                    }
                    face.contours.push_back(std::move(poly));
                };
                push_ellipse(fcx, fcy, frx, fry, 28);
                push_ellipse(fcx - frx * 0.38f, fcy - fry * 0.14f,
                             frx * 0.26f, std::max(1.8f, fry * 0.105f * (1.0f - 0.9f * k.blink_l)), 12);
                push_ellipse(fcx + frx * 0.38f, fcy - fry * 0.14f,
                             frx * 0.26f, std::max(1.8f, fry * 0.105f * (1.0f - 0.9f * k.blink_r)), 12);
                push_ellipse(fcx, fcy + fry * 0.42f,
                             frx * (0.36f + 0.10f * k.smile),
                             std::max(2.2f, fry * (0.045f + 0.26f * k.jaw_open)), 16);

                face.blendshapes.assign(kBlendshapeCount, 0.0f);
                face.blendshapes[kBlendshapeNeutral] = saturate(1.0f - std::max(k.jaw_open, std::max(k.blink_l, k.blink_r)));
                face.blendshapes[kBlendshapeJawOpen] = saturate(k.jaw_open);
                face.blendshapes[kBlendshapeEyeBlinkLeft] = saturate(k.blink_l);
                face.blendshapes[kBlendshapeEyeBlinkRight] = saturate(k.blink_r);
                face.blendshapes[kBlendshapeMouthSmileLeft] = saturate(k.smile);
                face.blendshapes[kBlendshapeMouthSmileRight] = saturate(k.smile);

                face.jaw_open = saturate(k.jaw_open);
                face.eye_blink_left = saturate(k.blink_l);
                face.eye_blink_right = saturate(k.blink_r);
                face.smile = saturate(k.smile);

                if (settings.enable_expressions)
                    expr_fsm.update(face, settings);
                else
                    expr_fsm.reset();

                out.faces.push_back(std::move(face));
                out.has_face = true;
                out.stats.face_detections = 1;
            }

            if (settings.enable_hands)
            {
                HandResult hand;
                hand.valid = true;
                hand.presence = 0.99f;
                hand.handedness = 0.92f;
                hand.handedness_label = "Right";

                Point2 joints_px[kHandLandmarkCount];
                buildHandJointsPx(k, W, H, joints_px);
                hand.landmarks.resize(kHandLandmarkCount);
                hand.world_landmarks.resize(kHandLandmarkCount);
                for (int i = 0; i < kHandLandmarkCount; ++i)
                {
                    hand.landmarks[static_cast<size_t>(i)] = Landmark{
                        joints_px[i].x * inv_w,
                        joints_px[i].y * inv_h,
                        0.0f};
                    hand.world_landmarks[static_cast<size_t>(i)] = Landmark{
                        (joints_px[i].x - joints_px[0].x) / min_side * 0.5f,
                        (joints_px[i].y - joints_px[0].y) / min_side * 0.5f,
                        0.0f};
                }
                evaluateHandGeometryIsotropic(hand, W, H, true);
                if (k.openness <= 0.25f)
                {
                    hand.gesture.index = 1;
                    hand.gesture.label = "Closed_Fist";
                    hand.gesture.score = saturate(1.0f - k.openness * 1.5f);
                    hand.gesture.scores.fill(0.0f);
                    hand.gesture.scores[1] = hand.gesture.score;
                    hand.fist_score = std::max(hand.fist_score, hand.gesture.score);
                }
                else if (k.openness >= 0.72f)
                {
                    hand.gesture.index = 2;
                    hand.gesture.label = "Open_Palm";
                    hand.gesture.score = saturate((k.openness - 0.5f) * 1.8f);
                    hand.gesture.scores.fill(0.0f);
                    hand.gesture.scores[2] = hand.gesture.score;
                    hand.open_palm_score = std::max(hand.open_palm_score, hand.gesture.score);
                }

                out.primary_gesture = hand.gesture.label;
                out.primary_gesture_score = hand.gesture.score;
                out.primary_openness = hand.openness;
                out.primary_palm = hand.palm_center;
                out.palm_size = hand.palm_size;
                out.hands.push_back(std::move(hand));
                out.has_hand = true;
                out.stats.hand_detections = 1;
            }
        }

        void cameraPublish(CameraCapture::Impl *impl, const uint8_t *rgba, uint32_t width, uint32_t height,
                           double timestamp)
        {
            if (!impl || !rgba || width == 0 || height == 0) return;
            std::lock_guard<std::mutex> lock(impl->mutex);
            if (!impl->open) return;
            impl->rgba.assign(rgba, rgba + static_cast<size_t>(width) * static_cast<size_t>(height) * 4u);
            impl->width = width;
            impl->height = height;
            impl->timestamp = timestamp;
            impl->serial = impl->next_serial++;
            impl->has_new = true;
        }

        CameraCapture::CameraCapture() : impl_(std::make_unique<Impl>()) {}
        CameraCapture::~CameraCapture() { close(); }

        std::vector<CameraDevice> CameraCapture::enumerateDevices()
        {
            return cameraPlatformEnumerate();
        }

        bool CameraCapture::openCamera(int device_index, const CameraConfig &config, std::string *error)
        {
            close();
            {
                std::lock_guard<std::mutex> lock(impl_->mutex);
                impl_->config = config;
                impl_->open = true;
                impl_->running = true;
                impl_->live_camera = true;
                impl_->file_source = false;
                impl_->test_pattern = false;
                impl_->has_new = false;
                impl_->name = "Camera";
            }
            std::string err;
            if (!cameraPlatformOpen(impl_.get(), device_index, config, &err))
            {
                std::lock_guard<std::mutex> lock(impl_->mutex);
                impl_->open = false;
                impl_->running = false;
                impl_->live_camera = false;
                if (error) *error = err.empty() ? "failed to open camera" : err;
                return false;
            }
            return true;
        }

        bool CameraCapture::openFile(const std::string &path, std::string *error)
        {
            close();
            int w = 0, h = 0, channels = 0;
            unsigned char *data = stbi_load(path.c_str(), &w, &h, &channels, 4);
            if (!data)
            {
                if (error) *error = "cannot load image '" + path + "'";
                return false;
            }
            {
                std::lock_guard<std::mutex> lock(impl_->mutex);
                impl_->rgba.assign(data, data + static_cast<size_t>(w) * static_cast<size_t>(h) * 4u);
                impl_->width = static_cast<uint32_t>(w);
                impl_->height = static_cast<uint32_t>(h);
                impl_->serial = impl_->next_serial++;
                impl_->timestamp = 0.0;
                impl_->has_new = true;
                impl_->open = true;
                impl_->running = true;
                impl_->live_camera = false;
                impl_->file_source = true;
                impl_->test_pattern = false;
                impl_->file_path = path;
                impl_->name = "Photo: " + path;
            }
            stbi_image_free(data);
            return true;
        }

        bool CameraCapture::openTestPattern(const CameraConfig &config, SyntheticPoseMode pose_mode)
        {
            close();
            std::lock_guard<std::mutex> lock(impl_->mutex);
            impl_->config = config;
            impl_->pose_mode = pose_mode;
            impl_->synthetic_time = 0.0;
            impl_->manual_tick_mode = false;
            impl_->width = static_cast<uint32_t>(std::max(64, config.width));
            impl_->height = static_cast<uint32_t>(std::max(64, config.height));
            makeSyntheticActorFrame(impl_->rgba, impl_->width, impl_->height, 0.0, pose_mode);
            impl_->serial = impl_->next_serial++;
            impl_->timestamp = 0.0;
            impl_->has_new = true;
            impl_->open = true;
            impl_->running = true;
            impl_->live_camera = false;
            impl_->test_pattern = true;
            impl_->file_source = false;
            impl_->name = "Live Synthetic Studio Actor";
            impl_->pattern_start = std::chrono::steady_clock::now();
            return true;
        }

        void CameraCapture::setSyntheticPoseMode(SyntheticPoseMode mode)
        {
            std::lock_guard<std::mutex> lock(impl_->mutex);
            if (impl_->pose_mode == mode) return;
            impl_->pose_mode = mode;
            if (impl_->open && impl_->test_pattern)
            {
                makeSyntheticActorFrame(impl_->rgba, impl_->width, impl_->height, impl_->timestamp, mode);
                impl_->serial = impl_->next_serial++;
                impl_->has_new = true;
            }
        }

        SyntheticPoseMode CameraCapture::syntheticPoseMode() const
        {
            std::lock_guard<std::mutex> lock(impl_->mutex);
            return impl_->pose_mode;
        }

        void CameraCapture::close()
        {
            if (!impl_) return;
            cameraPlatformClose(impl_.get());
            std::lock_guard<std::mutex> lock(impl_->mutex);
            impl_->open = false;
            impl_->running = false;
            impl_->live_camera = false;
            impl_->file_source = false;
            impl_->test_pattern = false;
            impl_->rgba.clear();
            impl_->width = impl_->height = 0;
            impl_->has_new = false;
            impl_->name.clear();
            // Intentionally preserve `impl_->next_serial` so subsequent opens continue monotonically!
        }

        bool CameraCapture::isOpen() const
        {
            std::lock_guard<std::mutex> lock(impl_->mutex);
            return impl_->open;
        }

        bool CameraCapture::isRunning() const
        {
            std::lock_guard<std::mutex> lock(impl_->mutex);
            return impl_->running;
        }

        bool CameraCapture::isLiveCamera() const
        {
            std::lock_guard<std::mutex> lock(impl_->mutex);
            return impl_->live_camera;
        }

        bool CameraCapture::isFileSource() const
        {
            std::lock_guard<std::mutex> lock(impl_->mutex);
            return impl_->file_source;
        }

        bool CameraCapture::isTestPattern() const
        {
            std::lock_guard<std::mutex> lock(impl_->mutex);
            return impl_->test_pattern;
        }

        std::string CameraCapture::deviceName() const
        {
            std::lock_guard<std::mutex> lock(impl_->mutex);
            return impl_->name;
        }

        void CameraCapture::tick(double seconds)
        {
            std::lock_guard<std::mutex> lock(impl_->mutex);
            if (!impl_->open || !impl_->test_pattern) return;
            impl_->manual_tick_mode = true;
            impl_->synthetic_time += std::max(0.0, seconds);
            makeSyntheticActorFrame(impl_->rgba, impl_->width, impl_->height,
                                    impl_->synthetic_time, impl_->pose_mode);
            impl_->serial = impl_->next_serial++;
            impl_->timestamp = impl_->synthetic_time;
            impl_->has_new = true;
        }

        bool CameraCapture::readLatest(CameraFrame &out)
        {
            if (!impl_) return false;
            std::lock_guard<std::mutex> lock(impl_->mutex);
            if (!impl_->open || impl_->rgba.empty()) return false;
            if (impl_->test_pattern && !impl_->manual_tick_mode)
            {
                const auto now = std::chrono::steady_clock::now();
                const double elapsed = std::chrono::duration<double>(now - impl_->pattern_start).count();
                if (elapsed - impl_->timestamp >= kPatternFrameInterval)
                {
                    makeSyntheticActorFrame(impl_->rgba, impl_->width, impl_->height,
                                            elapsed, impl_->pose_mode);
                    impl_->serial = impl_->next_serial++;
                    impl_->timestamp = elapsed;
                    impl_->has_new = true;
                }
            }
            if (!impl_->has_new) return false;
            out.rgba = impl_->rgba;
            out.width = impl_->width;
            out.height = impl_->height;
            out.serial = impl_->serial;
            out.timestamp = impl_->timestamp;
            impl_->has_new = false;
            return true;
        }

    } // namespace Vision
} // namespace Genesis
