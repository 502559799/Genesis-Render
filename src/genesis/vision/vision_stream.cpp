#include "vision/vision_stream.hpp"
#include "vision/vision_engine.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <exception>
#include <mutex>
#include <thread>
#include <utility>

namespace Genesis::Vision
{
#if GENESIS_PLATFORM_MACOS
    // AVFoundation may need to prompt. Closing a stream must not wait for the user.
    bool cameraMacPermission(bool prompt, const std::atomic<bool> *stop, std::string *error);
#endif

    struct VisionStream::Impl
    {
        using Clock = std::chrono::steady_clock;

        struct Sample
        {
            VisionResult result;
            uint64_t serial;
        };

        StreamConfig config;
        std::shared_ptr<std::string> status = std::make_shared<std::string>("starting");
        // Single-slot mailboxes. poll never takes a camera or inference lock.
        std::shared_ptr<CameraFrame> latest_frame;
        std::shared_ptr<Sample> latest_result;

        std::mutex mutex;
        std::condition_variable wake;
        std::atomic<bool> stopping{false};
        CameraFrame pending;
        VisionEngine engine;
        std::thread capture, inference;

        explicit Impl(const StreamConfig &cfg) : config(cfg)
        {
            capture = std::thread([this] {
                try { run(); }
                catch (const std::exception &e) { stop(std::string("camera worker failed: ") + e.what()); }
            });
        }

        ~Impl()
        {
            stop();
            capture.join(); // Only capture can launch inference.
            if (inference.joinable()) inference.join();
        }

        void stop(const std::string &error = {})
        {
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (stopping) return;
                stopping = true;
                if (!error.empty()) std::atomic_store(&status, std::make_shared<std::string>(error));
            }
            wake.notify_all();
        }

        void run()
        {
            if (config.device < 0 || config.width <= 0 || config.height <= 0 || config.fps <= 0)
                return stop("invalid camera device or capture settings");
            const char *disabled = std::getenv("GENESIS_DISABLE_CAMERA");
            if (disabled && disabled[0] == '1')
                return stop("camera disabled via GENESIS_DISABLE_CAMERA=1");

            std::string error;
            const bool track = config.face || config.hands;
            if (track)
            {
                if (config.inference_fps <= 0) return stop("invalid inference rate");
                if (!engine.initialize(config.model_dir, &error))
                    return stop("vision model load failed: " + error);
                engine.settings().enable_face = config.face;
                engine.settings().enable_hands = config.hands;
            }
            if (stopping) return;
#if GENESIS_PLATFORM_MACOS
            if (!cameraMacPermission(true, &stopping, &error)) return stop(error);
#endif
            CameraCapture camera;
            CameraConfig cfg{config.width, config.height, config.fps, false};
            if (stopping) return;
            if (!camera.openCamera(config.device, cfg, &error)) return stop(error);
            if (stopping) return;
            if (track)
                inference = std::thread([this] {
                    try { infer(); }
                    catch (const std::exception &e) { stop(std::string("vision inference failed: ") + e.what()); }
                });

            bool live = false;
            auto last_frame = Clock::now();
            auto frame = std::make_shared<CameraFrame>();
            CameraFrame input;
            while (!stopping)
            {
                if (camera.readLatest(*frame))
                {
                    last_frame = Clock::now();
                    if (track) input = *frame; // Copy outside the mailbox lock; reuse storage.
                    if (!live)
                    {
                        std::atomic_store(&status, std::make_shared<std::string>("live"));
                        live = true;
                    }
                    auto old = std::atomic_exchange(&latest_frame, std::move(frame));
                    frame = old ? std::move(old) : std::make_shared<CameraFrame>();
                    if (track)
                    {
                        {
                            std::lock_guard<std::mutex> lock(mutex);
                            std::swap(pending, input);
                        }
                        wake.notify_one();
                    }
                }
                else if (Clock::now() - last_frame > std::chrono::seconds(5))
                    return stop("camera device timed out waiting for video frames");

                // CameraCapture is already a latest-only native producer with no wait API.
                std::unique_lock<std::mutex> lock(mutex);
                wake.wait_for(lock, std::chrono::milliseconds(4), [this] { return stopping.load(); });
            }
        }

        void infer()
        {
            const auto interval = std::chrono::duration_cast<Clock::duration>(
                std::chrono::duration<double>(1.0 / config.inference_fps));
            auto next = Clock::now();
            CameraFrame input;
            for (;;)
            {
                {
                    std::unique_lock<std::mutex> lock(mutex);
                    wake.wait(lock, [this] { return stopping || pending.serial != 0; });
                    if (wake.wait_until(lock, next, [this] { return stopping.load(); })) return;
                    // Take the newest frame *after* the rate limit, never a queued backlog.
                    std::swap(input, pending);
                    pending.serial = 0;
                }
                next = Clock::now() + interval;
                auto sample = std::make_shared<Sample>();
                sample->serial = input.serial;
                if (!engine.process({input.rgba.data(), input.width, input.height, input.width * 4u}, sample->result))
                    return stop("vision model inference failed: " + engine.lastError());
                if (stopping) return;
                std::atomic_store(&latest_result, std::move(sample));
            }
        }
    };

    VisionStream::VisionStream(const StreamConfig &config) : impl_(std::make_unique<Impl>(config)) {}
    VisionStream::~VisionStream() = default;

    bool VisionStream::poll(CameraFrame &frame, VisionResult &result, uint64_t &result_serial, std::string &status)
    {
        if (auto sample = std::atomic_exchange(&impl_->latest_result, std::shared_ptr<Impl::Sample>{}))
        {
            result = std::move(sample->result);
            result_serial = sample->serial;
        }
        auto image = std::atomic_exchange(&impl_->latest_frame, std::shared_ptr<CameraFrame>{});
        status = *std::atomic_load(&impl_->status);
        if (!image) return false;
        frame = std::move(*image);
        return true;
    }

    namespace
    {
        struct Viewport
        {
            float sx = 1, sy = 1;

            Viewport(bool mirror, float image, float viewport)
            {
                if (image > 0 && viewport > 0 && std::isfinite(image) && std::isfinite(viewport))
                {
                    sx = std::max(1.f, image / viewport);
                    sy = std::max(1.f, viewport / image);
                }
                if (mirror) sx = -sx;
            }

            Math::Vec3 project(const Landmark &p) const
            {
                return {0.5f + sx * (p.x - 0.5f), 0.5f + sy * (p.y - 0.5f), std::abs(sx) * p.z};
            }

            void projectAll(const std::vector<Landmark> &src, std::vector<Math::Vec3> &dst) const
            {
                dst.resize(src.size());
                std::transform(src.begin(), src.end(), dst.begin(), [this](const Landmark &p) { return project(p); });
            }
        };

        Math::Vec3 faceDirection(const std::vector<Landmark> &points, bool mirror, float aspect)
        {
            if (points.size() < 468 || !(aspect > 0) || !std::isfinite(aspect)) return {};
            // The outer eye corners and forehead-to-chin axis span the facial plane.
            // Use image-width units for all three axes; MediaPipe z increases away
            // from the viewer. A pure 30 degree turn gives |x| or |y| ~= 0.5.
            auto point = [&](size_t i) {
                const auto &p = points[i];
                return Math::Vec3{p.x, p.y / aspect, -p.z};
            };
            auto normal = Math::normalize(Math::cross(point(263) - point(33), point(152) - point(10)));
            if (normal.z < 0) normal = -normal;
            if (mirror) normal.x = -normal.x;
            return normal;
        }
    }

    void updateFace(ECS::FaceTrackerComponent &out, const VisionResult &result, uint64_t serial,
                    bool mirror, float image_aspect, float viewport_aspect)
    {
        const bool new_sample = !out.tracked || out.frame_id != serial;
        out.frame_id = serial;
        if (!out.enabled || result.faces.empty() || !result.faces.front().valid)
        {
            out.tracked = out.puckering = out.mouth_open = out.blink = false;
            out.confidence = out.pucker = out.funnel = out.jaw_open = out.smile = 0;
            out.mouth_position = out.face_direction = Math::Vec3{};
            out.landmarks.clear();
            out.blendshapes.clear();
            return;
        }
        const auto &face = result.faces.front();
        const Viewport view(mirror, image_aspect, viewport_aspect);
        view.projectAll(face.landmarks, out.landmarks);
        out.blendshapes = face.blendshapes;
        auto score = [&](size_t i) { return i < out.blendshapes.size() ? out.blendshapes[i] : 0.f; };
        out.tracked = true;
        out.confidence = face.presence;
        out.pucker = score(kBlendshapeMouthPucker);
        out.funnel = score(kBlendshapeMouthFunnel);
        out.puckering = out.blendshapes.size() > kBlendshapeMouthPucker && out.pucker >= out.pucker_threshold;
        out.jaw_open = face.jaw_open;
        out.smile = face.smile;
        out.mouth_open = face.mouth_open;
        out.blink = new_sample && face.blink; // Remapping the viewport must not replay an edge.
        const float z = face.landmarks.size() >= 468 ? (face.landmarks[13].z + face.landmarks[14].z) * 0.5f : 0.f;
        out.mouth_position = view.project({face.mouth_center.x, face.mouth_center.y, z});
        out.face_direction = faceDirection(face.landmarks, mirror, image_aspect);
    }

    void updateHand(ECS::HandTrackerComponent &out, const VisionResult &result, uint64_t serial,
                    bool mirror, float image_aspect, float viewport_aspect, float dt)
    {
        const size_t index = static_cast<size_t>(out.hand_index);
        const bool continuous = out.tracked && serial > out.frame_id && dt > 0 && std::isfinite(dt);
        out.frame_id = serial;
        if (!out.enabled || index >= result.hands.size() || !result.hands[index].valid ||
            result.hands[index].landmarks.size() < kHandLandmarkCount)
        {
            out.tracked = false;
            out.confidence = out.pinch = out.openness = 0;
            out.gesture.clear();
            out.handedness.clear();
            out.index_tip = out.velocity = Math::Vec3{};
            out.landmarks.clear();
            return;
        }
        const auto &hand = result.hands[index];
        Viewport(mirror, image_aspect, viewport_aspect).projectAll(hand.landmarks, out.landmarks);
        const auto &tip = out.landmarks[8];
        out.velocity = continuous && out.handedness == hand.handedness_label ? (tip - out.index_tip) / dt : Math::Vec3{};
        out.index_tip = tip;
        out.tracked = true;
        out.confidence = hand.presence;
        out.gesture = hand.gesture.label;
        out.handedness = hand.handedness_label;
        out.pinch = hand.pinch;
        out.openness = hand.openness;
    }
}
