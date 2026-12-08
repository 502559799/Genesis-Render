/*
 * Genesis Render - Optional macOS Vision.framework hardware backend.
 */
#include "vision/vision_apple_backend.hpp"
#include "vision/vision_engine.hpp"
#include "vision/vision_image.hpp"

#if defined(__APPLE__)
#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#import <Vision/Vision.h>

#include <algorithm>
#include <chrono>
#include <cmath>

namespace Genesis
{
    namespace Vision
    {
        namespace
        {
            float saturate(float v) { return std::max(0.0f, std::min(1.0f, v)); }

            bool extractRegionPx(VNFaceLandmarkRegion2D *region, CGRect face_box,
                                 int img_w, int img_h,
                                 std::vector<Point2> *contour_out,
                                 std::vector<Landmark> *all_landmarks,
                                 Point2 *center_out,
                                 float *width_px_out,
                                 float *height_px_out)
            {
                if (!region || region.pointCount < 2) return false;
                const NSUInteger count = region.pointCount;
                const CGPoint *pts = region.normalizedPoints;
                if (!pts) return false;

                float sum_x = 0.0f, sum_y = 0.0f;
                float min_px = 1e30f, max_px = -1e30f;
                float min_py = 1e30f, max_py = -1e30f;

                if (contour_out) contour_out->clear();
                for (NSUInteger i = 0; i < count; ++i)
                {
                    const float nx = saturate(static_cast<float>(
                        face_box.origin.x + pts[i].x * face_box.size.width));
                    // Convert Vision bottom-left origin to Genesis top-left [0,1].
                    const float ny = saturate(1.0f - static_cast<float>(
                        face_box.origin.y + pts[i].y * face_box.size.height));
                    const float px = nx * static_cast<float>(img_w);
                    const float py = ny * static_cast<float>(img_h);

                    sum_x += nx;
                    sum_y += ny;
                    min_px = std::min(min_px, px);
                    max_px = std::max(max_px, px);
                    min_py = std::min(min_py, py);
                    max_py = std::max(max_py, py);

                    if (contour_out) contour_out->push_back(Point2{nx, ny});
                    if (all_landmarks) all_landmarks->push_back(Landmark{nx, ny, 0.0f});
                }

                if (center_out)
                {
                    center_out->x = sum_x / static_cast<float>(count);
                    center_out->y = sum_y / static_cast<float>(count);
                }
                if (width_px_out) *width_px_out = std::max(0.0f, max_px - min_px);
                if (height_px_out) *height_px_out = std::max(0.0f, max_py - min_py);
                return true;
            }
        } // namespace

        bool runAppleVisionBackend(const ImageView &image, const VisionSettings &settings,
                                   std::vector<FaceResult> &out_faces,
                                   std::vector<HandResult> &out_hands,
                                   VisionStats &stats)
        {
            out_faces.clear();
            out_hands.clear();
            if (!image.rgba || image.width == 0 || image.height == 0) return false;

            const int img_w = static_cast<int>(image.width);
            const int img_h = static_cast<int>(image.height);
            const size_t stride = image.stride ? image.stride : static_cast<size_t>(image.width) * 4u;

            @autoreleasepool
            {
                CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
                CGDataProviderRef provider = CGDataProviderCreateWithData(
                    nullptr, image.rgba, stride * image.height, nullptr);
                CGImageRef cg = CGImageCreate(
                    image.width, image.height, 8, 32, stride, cs,
                    static_cast<CGBitmapInfo>(kCGImageAlphaLast) | kCGBitmapByteOrderDefault,
                    provider, nullptr, false, kCGRenderingIntentDefault);
                CGDataProviderRelease(provider);
                CGColorSpaceRelease(cs);
                if (!cg) return false;

                VNImageRequestHandler *handler =
                    [[VNImageRequestHandler alloc] initWithCGImage:cg options:@{}];

                NSMutableArray<VNRequest *> *requests = [NSMutableArray arrayWithCapacity:2];
                VNDetectFaceLandmarksRequest *face_req = nil;
                VNDetectHumanHandPoseRequest *hand_req = nil;

                if (settings.enable_face)
                {
                    face_req = [[VNDetectFaceLandmarksRequest alloc] init];
                    [requests addObject:face_req];
                }
                if (settings.enable_hands)
                {
                    if (@available(macOS 11.0, *))
                    {
                        hand_req = [[VNDetectHumanHandPoseRequest alloc] init];
                        hand_req.maximumHandCount = static_cast<NSUInteger>(std::max(1, settings.max_hands));
                        [requests addObject:hand_req];
                    }
                }

                const auto t0 = std::chrono::steady_clock::now();
                NSError *err = nil;
                BOOL ok = [handler performRequests:requests error:&err];
                if (!ok || err != nil)
                {
                    // In restricted macOS sandboxes / headless CI, ANE XPC daemons may be blocked;
                    // retry with in-process CPU execution.
                    err = nil;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
                    for (VNRequest *req in requests) req.usesCPUOnly = YES;
#pragma clang diagnostic pop
                    ok = [handler performRequests:requests error:&err];
                }
                CGImageRelease(cg);
                if (!ok || err != nil) return false;
                const auto t_mid = std::chrono::steady_clock::now();

                if (face_req != nil)
                {
                    for (VNFaceObservation *obs in face_req.results)
                    {
                        if ((int)out_faces.size() >= settings.max_faces) break;
                        if (obs.confidence < settings.min_face_confidence) continue;
                        VNFaceLandmarks2D *lm = obs.landmarks;
                        if (!lm) continue;

                        FaceResult face;
                        face.presence = obs.confidence;
                        face.rect.x_center = static_cast<float>(obs.boundingBox.origin.x + obs.boundingBox.size.width * 0.5);
                        face.rect.y_center = 1.0f - static_cast<float>(obs.boundingBox.origin.y + obs.boundingBox.size.height * 0.5);
                        face.rect.width = static_cast<float>(obs.boundingBox.size.width);
                        face.rect.height = static_cast<float>(obs.boundingBox.size.height);

                        const float min_side_px = static_cast<float>(std::max(1, std::min(img_w, img_h)));
                        const float face_w_px = face.rect.width * static_cast<float>(img_w);
                        const float face_h_px = face.rect.height * static_cast<float>(img_h);
                        face.face_scale = std::max(face_w_px, face_h_px) / min_side_px;

                        auto add_contour = [&](VNFaceLandmarkRegion2D *reg, Point2 *center, float *w_px, float *h_px) -> bool {
                            std::vector<Point2> poly;
                            if (!extractRegionPx(reg, obs.boundingBox, img_w, img_h,
                                                 &poly, &face.landmarks, center, w_px, h_px))
                                return false;
                            if (!poly.empty()) face.contours.push_back(std::move(poly));
                            return true;
                        };

                        float outer_w_px = 0.0f, outer_h_px = 0.0f;
                        float inner_w_px = 0.0f, inner_h_px = 0.0f;
                        float le_w_px = 0.0f, le_h_px = 0.0f;
                        float re_w_px = 0.0f, re_h_px = 0.0f;

                        const bool has_outer = add_contour(lm.outerLips, &face.mouth_center, &outer_w_px, &outer_h_px);
                        Point2 inner_center = face.mouth_center;
                        const bool has_inner = add_contour(lm.innerLips, &inner_center, &inner_w_px, &inner_h_px);
                        if (has_inner) face.mouth_center = inner_center;

                        const bool has_le = add_contour(lm.leftEye, &face.left_eye_center, &le_w_px, &le_h_px);
                        const bool has_re = add_contour(lm.rightEye, &face.right_eye_center, &re_w_px, &re_h_px);
                        add_contour(lm.faceContour, nullptr, nullptr, nullptr);
                        add_contour(lm.leftEyebrow, nullptr, nullptr, nullptr);
                        add_contour(lm.rightEyebrow, nullptr, nullptr, nullptr);
                        add_contour(lm.nose, nullptr, nullptr, nullptr);

                        if (face.landmarks.empty()) continue;
                        face.valid = true;

                        // Explicit observation guards (fixes A2 missing-eye false blink)
                        // and isotropic pixel-space ratios (fixes A3 aspect bias).
                        const float mouth_ref_w = (outer_w_px > 2.0f) ? outer_w_px : inner_w_px;
                        if ((has_inner || has_outer) && mouth_ref_w > 2.0f)
                        {
                            face.mouth_observed = true;
                            const float open_h = has_inner ? inner_h_px : std::max(0.0f, outer_h_px * 0.55f);
                            const float mar = open_h / mouth_ref_w;
                            face.jaw_open = saturate((mar - 0.04f) / 0.40f);
                            face.smile = saturate((mouth_ref_w / std::max(face_w_px, 1.0f) - 0.32f) / 0.20f);
                        }
                        if (has_le && le_w_px > 2.0f && lm.leftEye.pointCount >= 4)
                        {
                            face.left_eye_observed = true;
                            const float ear_l = le_h_px / le_w_px;
                            face.eye_blink_left = saturate((0.24f - ear_l) / 0.15f);
                        }
                        if (has_re && re_w_px > 2.0f && lm.rightEye.pointCount >= 4)
                        {
                            face.right_eye_observed = true;
                            const float ear_r = re_h_px / re_w_px;
                            face.eye_blink_right = saturate((0.24f - ear_r) / 0.15f);
                        }

                        out_faces.push_back(std::move(face));
                    }
                    stats.face_detections = static_cast<int>(out_faces.size());
                }

                if (hand_req != nil)
                {
                    if (@available(macOS 11.0, *))
                    {
                        NSArray<NSString *> *joints = @[
                            VNHumanHandPoseObservationJointNameWrist,
                            VNHumanHandPoseObservationJointNameThumbCMC,
                            VNHumanHandPoseObservationJointNameThumbMP,
                            VNHumanHandPoseObservationJointNameThumbIP,
                            VNHumanHandPoseObservationJointNameThumbTip,
                            VNHumanHandPoseObservationJointNameIndexMCP,
                            VNHumanHandPoseObservationJointNameIndexPIP,
                            VNHumanHandPoseObservationJointNameIndexDIP,
                            VNHumanHandPoseObservationJointNameIndexTip,
                            VNHumanHandPoseObservationJointNameMiddleMCP,
                            VNHumanHandPoseObservationJointNameMiddlePIP,
                            VNHumanHandPoseObservationJointNameMiddleDIP,
                            VNHumanHandPoseObservationJointNameMiddleTip,
                            VNHumanHandPoseObservationJointNameRingMCP,
                            VNHumanHandPoseObservationJointNameRingPIP,
                            VNHumanHandPoseObservationJointNameRingDIP,
                            VNHumanHandPoseObservationJointNameRingTip,
                            VNHumanHandPoseObservationJointNameLittleMCP,
                            VNHumanHandPoseObservationJointNameLittlePIP,
                            VNHumanHandPoseObservationJointNameLittleDIP,
                            VNHumanHandPoseObservationJointNameLittleTip,
                        ];

                        for (VNHumanHandPoseObservation *obs in hand_req.results)
                        {
                            if ((int)out_hands.size() >= settings.max_hands) break;
                            HandResult hand;
                            hand.landmarks.resize(kHandLandmarkCount);
                            int valid_pts = 0;
                            float conf_sum = 0.0f;
                            for (int i = 0; i < kHandLandmarkCount; ++i)
                            {
                                NSError *jerr = nil;
                                VNRecognizedPoint *pt = [obs recognizedPointForJointName:joints[i] error:&jerr];
                                if (!pt || pt.confidence < 0.15f) continue;
                                hand.landmarks[(size_t)i].x = saturate(static_cast<float>(pt.location.x));
                                hand.landmarks[(size_t)i].y = saturate(1.0f - static_cast<float>(pt.location.y));
                                hand.landmarks[(size_t)i].z = 0.0f;
                                conf_sum += pt.confidence;
                                ++valid_pts;
                            }
                            if (valid_pts < 16) continue;
                            hand.valid = true;
                            hand.presence = conf_sum / static_cast<float>(valid_pts);
                            if (hand.presence < settings.min_hand_confidence) continue;

                            if (@available(macOS 12.0, *))
                            {
                                if (obs.chirality == VNChiralityRight)
                                {
                                    hand.handedness = 0.9f;
                                    hand.handedness_label = "Right";
                                }
                                else if (obs.chirality == VNChiralityLeft)
                                {
                                    hand.handedness = 0.1f;
                                    hand.handedness_label = "Left";
                                }
                            }

                            hand.rect = rectFromLandmarks(hand.landmarks, img_w, img_h, 1.4f, true);
                            evaluateHandGeometryIsotropic(hand, img_w, img_h, true);
                            out_hands.push_back(std::move(hand));
                        }
                        stats.hand_detections = static_cast<int>(out_hands.size());
                    }
                }

                const double elapsed = std::chrono::duration<double, std::milli>(t_mid - t0).count();
                stats.face_ms = elapsed * 0.5;
                stats.hands_ms = elapsed * 0.5;
                return true;
            }
        }
    } // namespace Vision
} // namespace Genesis

#else

namespace Genesis
{
    namespace Vision
    {
        bool runAppleVisionBackend(const ImageView &, const VisionSettings &,
                                   std::vector<FaceResult> &out_faces,
                                   std::vector<HandResult> &out_hands,
                                   VisionStats &)
        {
            out_faces.clear();
            out_hands.clear();
            return false;
        }
    } // namespace Vision
} // namespace Genesis

#endif
