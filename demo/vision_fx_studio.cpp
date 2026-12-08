/*
 * Genesis Render - Vision FX Interactive Studio Scene implementation.
 */
#include "vision_fx_studio.hpp"

#include "foundation_layer/genesis_log.hpp"
#include "imgui.h"
#include "renderer/render_system.hpp"
#include "resource/resource_types.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace Demo
{
    using namespace Genesis;

    namespace
    {
        const char *inputModeLabel(VisionInputMode m)
        {
            switch (m)
            {
            case VisionInputMode::Auto: return "Auto (Mac Camera -> Synthetic Fallback)";
            case VisionInputMode::LiveCamera: return "Mac Camera (AVFoundation Live)";
            case VisionInputMode::PhotoBenchmark: return "Real Photo Benchmark (MediaPipe Neural)";
            case VisionInputMode::SyntheticActor:
            default: return "Live Synthetic Studio Actor";
            }
        }

        const char *poseModeLabel(Vision::SyntheticPoseMode p)
        {
            switch (p)
            {
            case Vision::SyntheticPoseMode::ClosedFist: return "Hold Closed Fist (Gather Core)";
            case Vision::SyntheticPoseMode::OpenPalm: return "Hold Open Palm (Spread Nebula)";
            case Vision::SyntheticPoseMode::MouthFire: return "Hold Wide Open Mouth (Dragon Flame)";
            case Vision::SyntheticPoseMode::EyeBlinkNotes: return "Rhythmic Eye Winks (Musical Notes)";
            case Vision::SyntheticPoseMode::AutoChoreography:
            default: return "Auto Choreography (Fist <-> Palm + Fire + Blinks)";
            }
        }
    } // namespace

    VisionFXStudio::VisionFXStudio()
    {
        overlay_cb_ = std::make_shared<Render::CommandBuffer>("vision_fx_overlay");
        photo_samples_ = {
            {"Closed Fist (fist.jpg)", "vision/testdata/fist.jpg", Vision::VisionEffectMode::Gesture},
            {"Open Palm (right_hands.jpg)", "vision/testdata/right_hands.jpg", Vision::VisionEffectMode::Gesture},
            {"Four Fingers Spread (hand_four.jpg)", "vision/testdata/hand_four.jpg", Vision::VisionEffectMode::Gesture},
            {"Victory Sign (victory.jpg)", "vision/testdata/victory.jpg", Vision::VisionEffectMode::Gesture},
            {"Pointing Up (pointing_up.jpg)", "vision/testdata/pointing_up.jpg", Vision::VisionEffectMode::Gesture},
            {"Thumb Up (thumb_up.jpg)", "vision/testdata/thumb_up.jpg", Vision::VisionEffectMode::Gesture},
            {"Portrait Face (portrait.jpg)", "vision/testdata/portrait.jpg", Vision::VisionEffectMode::Face},
            {"Lenna Classic Face (lenna.png)", "vision/testdata/lenna.png", Vision::VisionEffectMode::Face},
        };
    }

    VisionFXStudio::~VisionFXStudio()
    {
        stopWorkerThread();
        camera_.close();
    }

    bool VisionFXStudio::activate(Engine &engine, const std::string &asset_dir,
                                  const VisionLaunchOptions &launch)
    {
        deactivate(engine);
        asset_dir_ = asset_dir;
        deterministic_sync_ = launch.deterministic_sync;
        input_mode_ = launch.source;

        std::string model_err;
        const std::string model_dir = ResourceIO::joinPath(asset_dir_, "vision");
        if (!vision_.initialize(model_dir, &model_err))
        {
            GEN_LOG_ERROR("[VisionFX] failed to initialize MediaPipe models from '%s': %s",
                          model_dir.c_str(), model_err.c_str());
            status_message_ = "Model load error: " + model_err;
            return false;
        }

        vision_.settings().backend = launch.backend;
        shared_settings_ = vision_.settings();

        effects_.reset(20261207u);
        effects_.config().mode = launch.effect;
        effects_.ensureGpuResources(engine.device());
        synthetic_expr_fsm_.reset();

        // Match optional CLI photo preset name or custom file path
        if (!launch.photo_preset.empty())
        {
            input_mode_ = VisionInputMode::PhotoBenchmark;
            bool matched = false;
            for (size_t i = 0; i < photo_samples_.size(); ++i)
            {
                const std::string &lbl = photo_samples_[i].label;
                const std::string &rel = photo_samples_[i].rel_path;
                if (launch.photo_preset == "fist" && i == 0) { selected_photo_ = 0; matched = true; break; }
                if ((launch.photo_preset == "palm" || launch.photo_preset == "open") && i == 1) { selected_photo_ = 1; matched = true; break; }
                if (launch.photo_preset == "four" && i == 2) { selected_photo_ = 2; matched = true; break; }
                if (launch.photo_preset == "victory" && i == 3) { selected_photo_ = 3; matched = true; break; }
                if (launch.photo_preset == "pointing" && i == 4) { selected_photo_ = 4; matched = true; break; }
                if (launch.photo_preset == "thumb_up" && i == 5) { selected_photo_ = 5; matched = true; break; }
                if (launch.photo_preset == "portrait" && i == 6) { selected_photo_ = 6; matched = true; break; }
                if (launch.photo_preset == "lenna" && i == 7) { selected_photo_ = 7; matched = true; break; }
                if (rel.find(launch.photo_preset) != std::string::npos || lbl.find(launch.photo_preset) != std::string::npos)
                {
                    selected_photo_ = static_cast<int>(i);
                    matched = true;
                    break;
                }
            }
            if (!matched)
            {
                std::snprintf(custom_photo_path_, sizeof(custom_photo_path_), "%s", launch.photo_preset.c_str());
            }
        }

        camera_.setSyntheticPoseMode(launch.pose);
        refreshCameraDevices();
        openConfiguredSource(!deterministic_sync_);
        if (launch.pose != Vision::SyntheticPoseMode::AutoChoreography &&
            active_source_kind_ == VisionInputMode::SyntheticActor)
        {
            camera_.setSyntheticPoseMode(launch.pose);
        }

        active_ = true;
        if (!deterministic_sync_)
        {
            startWorkerThread();
        }
        else
        {
            // Run one immediate deterministic warm-up frame so frame 0 already has valid vision + particles.
            runSingleFrameSync(1.0f / 60.0f);
        }

        GEN_LOG_INFO("[VisionFX] studio active (source=%s, effect=%s, backend=%s)",
                     inputModeLabel(active_source_kind_),
                     Vision::visionEffectModeName(effects_.config().mode),
                     Vision::visionBackendName(vision_.settings().backend));
        return true;
    }

    void VisionFXStudio::deactivate(Engine &engine)
    {
        stopWorkerThread();
        camera_.close();
        if (overlay_cb_) overlay_cb_->clear();
        if (engine.device())
        {
            if (video_texture_) engine.render().forgetTexture(video_texture_);
            if (effects_.softGlowTexture()) engine.render().forgetTexture(effects_.softGlowTexture());
            if (effects_.flameTexture()) engine.render().forgetTexture(effects_.flameTexture());
            if (effects_.noteAtlasTexture()) engine.render().forgetTexture(effects_.noteAtlasTexture());
            engine.device()->waitIdle();
            releaseVideoTexture(engine);
            effects_.releaseGpuResources(engine.device());
        }
        displayed_frame_ = {};
        displayed_result_ = {};
        uploaded_tex_serial_ = 0;
        submitted_infer_serial_ = 0;
        completed_infer_serial_ = 0;
        consumed_result_serial_ = 0;
        active_ = false;
    }

    void VisionFXStudio::refreshCameraDevices()
    {
        devices_ = Vision::CameraCapture::enumerateDevices();
        if (selected_device_ >= static_cast<int>(devices_.size()))
            selected_device_ = 0;
    }

    bool VisionFXStudio::openConfiguredSource(bool allow_camera_prompt)
    {
        request_tracker_reset_.store(true);
        synthetic_expr_fsm_.reset();
        displayed_result_ = {};

        Vision::CameraConfig cam_cfg;
        cam_cfg.width = 1280;
        cam_cfg.height = 720;
        cam_cfg.fps = 30;
        cam_cfg.allow_permission_prompt = allow_camera_prompt;

        if (input_mode_ == VisionInputMode::Auto || input_mode_ == VisionInputMode::LiveCamera)
        {
            std::string cam_err;
            // In deterministic headless mode, Auto immediately selects the deterministic Synthetic Actor
            // unless the user explicitly requested `--vision-source camera`.
            const bool try_hw = !(deterministic_sync_ && input_mode_ == VisionInputMode::Auto);
            if (try_hw && camera_.openCamera(selected_device_, cam_cfg, &cam_err))
            {
                active_source_kind_ = VisionInputMode::LiveCamera;
                effects_.config().mirror_x = true; // natural selfie mirror for live webcam!
                status_message_ = "Live Camera: " + camera_.deviceName();
                return true;
            }
            if (input_mode_ == VisionInputMode::LiveCamera)
            {
                status_message_ = "Camera unavailable (" + cam_err + ") -> using Synthetic Actor fallback";
                GEN_LOG_WARN("[VisionFX] %s", status_message_.c_str());
            }
            else
            {
                status_message_ = cam_err.empty()
                    ? "Auto source: Synthetic Studio Actor"
                    : ("Auto fallback (" + cam_err + ") -> Synthetic Actor");
            }
            camera_.openTestPattern(cam_cfg, camera_.syntheticPoseMode());
            active_source_kind_ = VisionInputMode::SyntheticActor;
            effects_.config().mirror_x = false;
            return true;
        }

        if (input_mode_ == VisionInputMode::PhotoBenchmark)
        {
            std::string path;
            if (custom_photo_path_[0] != '\0' && ResourceIO::fileExists(custom_photo_path_))
            {
                path = custom_photo_path_;
            }
            else if (!photo_samples_.empty())
            {
                const int idx = std::max(0, std::min(selected_photo_, static_cast<int>(photo_samples_.size()) - 1));
                path = ResourceIO::joinPath(asset_dir_, photo_samples_[static_cast<size_t>(idx)].rel_path);
            }
            std::string err;
            if (camera_.openFile(path, &err))
            {
                active_source_kind_ = VisionInputMode::PhotoBenchmark;
                effects_.config().mirror_x = false;
                status_message_ = "Loaded real photo: " + path;
                return true;
            }
            status_message_ = "Photo load failed (" + err + ") -> Synthetic Actor";
            camera_.openTestPattern(cam_cfg, camera_.syntheticPoseMode());
            active_source_kind_ = VisionInputMode::SyntheticActor;
            effects_.config().mirror_x = false;
            return false;
        }

        // SyntheticActor
        camera_.openTestPattern(cam_cfg, camera_.syntheticPoseMode());
        active_source_kind_ = VisionInputMode::SyntheticActor;
        effects_.config().mirror_x = false;
        status_message_ = "Live Synthetic Studio Actor active";
        return true;
    }

    void VisionFXStudio::setEffectMode(Vision::VisionEffectMode mode)
    {
        effects_.config().mode = mode;
    }

    bool VisionFXStudio::selectPhotoPreset(int index)
    {
        if (index < 0 || index >= static_cast<int>(photo_samples_.size())) return false;
        selected_photo_ = index;
        custom_photo_path_[0] = '\0';
        input_mode_ = VisionInputMode::PhotoBenchmark;
        return openConfiguredSource(false);
    }

    void VisionFXStudio::setSyntheticPose(Vision::SyntheticPoseMode pose)
    {
        input_mode_ = VisionInputMode::SyntheticActor;
        camera_.setSyntheticPoseMode(pose);
        if (active_source_kind_ != VisionInputMode::SyntheticActor)
            openConfiguredSource(false);
    }

    void VisionFXStudio::startWorkerThread()
    {
        stopWorkerThread();
        worker_running_.store(true);
        worker_ = std::thread(&VisionFXStudio::workerLoop, this);
    }

    void VisionFXStudio::stopWorkerThread()
    {
        if (!worker_running_.exchange(false)) return;
        shared_cv_.notify_all();
        if (worker_.joinable()) worker_.join();
    }

    void VisionFXStudio::workerLoop()
    {
        uint64_t local_processed_serial = 0;
        auto last_run = std::chrono::steady_clock::now() - std::chrono::seconds(1);

        while (worker_running_.load())
        {
            Vision::CameraFrame frame_copy;
            Vision::VisionSettings settings_copy;
            {
                std::unique_lock<std::mutex> lock(shared_mutex_);
                shared_cv_.wait_for(lock, std::chrono::milliseconds(10), [&]() {
                    return !worker_running_.load() || submitted_infer_serial_ != local_processed_serial;
                });
                if (!worker_running_.load()) break;
                if (submitted_infer_serial_ == local_processed_serial || pending_infer_frame_.rgba.empty())
                    continue;
                frame_copy = pending_infer_frame_;
                settings_copy = shared_settings_;
                local_processed_serial = submitted_infer_serial_;
            }

            const double min_interval = 1.0 / static_cast<double>(std::max(5, std::min(60, target_inference_fps_)));
            const auto now = std::chrono::steady_clock::now();
            const double since_last = std::chrono::duration<double>(now - last_run).count();
            if (since_last < min_interval && active_source_kind_ != VisionInputMode::PhotoBenchmark)
            {
                std::this_thread::sleep_for(std::chrono::duration<double>(min_interval - since_last));
            }
            last_run = std::chrono::steady_clock::now();

            if (request_tracker_reset_.exchange(false))
            {
                vision_.resetTracking();
                synthetic_expr_fsm_.reset();
            }
            vision_.settings() = settings_copy;

            Vision::VisionResult res;
            if (active_source_kind_ == VisionInputMode::SyntheticActor && !run_neural_on_synthetic_)
            {
                const auto t0 = std::chrono::steady_clock::now();
                Vision::CameraCapture::synthesizeActorResult(
                    frame_copy.timestamp, camera_.syntheticPoseMode(),
                    static_cast<int>(frame_copy.width), static_cast<int>(frame_copy.height),
                    synthetic_expr_fsm_, settings_copy, res);
                res.stats.total_ms = std::chrono::duration<double, std::milli>(
                                         std::chrono::steady_clock::now() - t0)
                                         .count();
            }
            else
            {
                Vision::ImageView view;
                view.rgba = frame_copy.rgba.data();
                view.width = frame_copy.width;
                view.height = frame_copy.height;
                vision_.process(view, res);
            }

            {
                std::lock_guard<std::mutex> lock(shared_mutex_);
                shared_result_ = std::move(res);
                completed_infer_serial_ = local_processed_serial;
            }
        }
    }

    void VisionFXStudio::runSingleFrameSync(float dt)
    {
        if (active_source_kind_ == VisionInputMode::SyntheticActor)
        {
            camera_.tick(dt);
        }

        Vision::CameraFrame fresh;
        const bool has_fresh = camera_.readLatest(fresh);
        if (has_fresh)
        {
            displayed_frame_ = std::move(fresh);
        }
        if (displayed_frame_.rgba.empty()) return;

        if (request_tracker_reset_.exchange(false))
        {
            vision_.resetTracking();
            synthetic_expr_fsm_.reset();
        }

        // Run inference whenever a new frame arrived, or on photo benchmark first frame
        if (has_fresh || consumed_result_serial_ == 0)
        {
            Vision::VisionResult res;
            if (active_source_kind_ == VisionInputMode::SyntheticActor && !run_neural_on_synthetic_)
            {
                const auto t0 = std::chrono::steady_clock::now();
                Vision::CameraCapture::synthesizeActorResult(
                    displayed_frame_.timestamp, camera_.syntheticPoseMode(),
                    static_cast<int>(displayed_frame_.width), static_cast<int>(displayed_frame_.height),
                    synthetic_expr_fsm_, vision_.settings(), res);
                res.stats.total_ms = std::chrono::duration<double, std::milli>(
                                         std::chrono::steady_clock::now() - t0)
                                         .count();
            }
            else
            {
                // For single-image photo benchmarks in sync mode, run 2 passes on first load so hysteresis settles cleanly.
                Vision::ImageView view{displayed_frame_.rgba.data(), displayed_frame_.width, displayed_frame_.height, 0};
                vision_.process(view, res);
                if (active_source_kind_ == VisionInputMode::PhotoBenchmark && consumed_result_serial_ == 0)
                {
                    vision_.process(view, res);
                }
            }
            displayed_result_ = std::move(res);
            consumed_result_serial_ = displayed_frame_.serial;
        }

        effects_.update(dt, displayed_result_);
    }

    void VisionFXStudio::releaseVideoTexture(Engine &engine)
    {
        RHI::RHIDevice *dev = engine.device();
        if (!dev) return;
        if (video_texture_)
        {
            engine.render().forgetTexture(video_texture_);
            dev->destroyTexture(video_texture_);
            video_texture_ = nullptr;
        }
        if (video_sampler_)
        {
            dev->destroySampler(video_sampler_);
            video_sampler_ = nullptr;
        }
        video_tex_w_ = video_tex_h_ = 0;
    }

    void VisionFXStudio::uploadVideoFrame(Engine &engine, const Vision::CameraFrame &frame)
    {
        if (frame.rgba.empty() || frame.width == 0 || frame.height == 0) return;
        if (uploaded_tex_serial_ == frame.serial && video_texture_) return;

        RHI::RHIDevice *dev = engine.device();
        if (!dev) return;

        if (!video_sampler_)
        {
            RHI::SamplerDesc sd;
            sd.min_filter = sd.mag_filter = RHI::FilterMode::Linear;
            sd.mipmap_mode = RHI::MipmapMode::Nearest;
            sd.address_u = sd.address_v = sd.address_w = RHI::AddressMode::ClampToEdge;
            sd.name = "vision.camera.sampler";
            video_sampler_ = dev->createSampler(sd);
        }

        if (!video_texture_ || video_tex_w_ != frame.width || video_tex_h_ != frame.height)
        {
            if (video_texture_)
            {
                engine.render().forgetTexture(video_texture_);
                dev->waitIdle();
                dev->destroyTexture(video_texture_);
                video_texture_ = nullptr;
            }
            RHI::TextureDesc td;
            td.format = RHI::PixelFormat::RGBA8_UNORM;
            td.width = frame.width;
            td.height = frame.height;
            td.usage = static_cast<uint32_t>(RHI::TextureUsageFlagBits::Sampled) |
                       static_cast<uint32_t>(RHI::TextureUsageFlagBits::TransferDst);
            td.name = "vision.camera.frame";
            video_texture_ = dev->createTexture(td);
            video_tex_w_ = frame.width;
            video_tex_h_ = frame.height;
        }

        if (video_texture_)
        {
            dev->writeTexture(video_texture_, frame.rgba.data(),
                              static_cast<uint64_t>(frame.width) * frame.height * 4u,
                              frame.width, frame.height, 0, 0, 1);
            uploaded_tex_serial_ = frame.serial;
        }
    }

    void VisionFXStudio::update(Engine &engine, float dt)
    {
        if (!active_) return;
        effects_.ensureGpuResources(engine.device());

        if (deterministic_sync_)
        {
            runSingleFrameSync(dt);
            uploadVideoFrame(engine, displayed_frame_);
            return;
        }

        Vision::CameraFrame fresh;
        if (camera_.readLatest(fresh))
        {
            displayed_frame_ = fresh;
            {
                std::lock_guard<std::mutex> lock(shared_mutex_);
                pending_infer_frame_ = std::move(fresh);
                submitted_infer_serial_ = displayed_frame_.serial;
                shared_settings_ = vision_.settings();
            }
            shared_cv_.notify_one();
        }

        uploadVideoFrame(engine, displayed_frame_);

        bool got_new_result = false;
        Vision::VisionResult latest_res;
        {
            std::lock_guard<std::mutex> lock(shared_mutex_);
            if (completed_infer_serial_ != consumed_result_serial_)
            {
                latest_res = shared_result_;
                consumed_result_serial_ = completed_infer_serial_;
                got_new_result = true;
            }
        }
        if (got_new_result)
        {
            displayed_result_ = std::move(latest_res);
        }

        effects_.update(dt, displayed_result_);

        // Edge-triggered expressions (`blink_left_event` / `blink_right_event` / `mouth_open_event`)
        // belong to a single inference update; clear them after one particle update so higher render
        // frame rates (e.g. 120 Hz render vs 30 Hz inference) never spawn duplicate note bursts!
        if (!displayed_result_.faces.empty())
        {
            Vision::FaceResult &f = displayed_result_.faces.front();
            f.blink_left_event = false;
            f.blink_right_event = false;
            f.blink = false;
            f.mouth_open_event = false;
        }
    }

    void VisionFXStudio::recordCommands(Engine &engine)
    {
        if (!overlay_cb_) return;
        overlay_cb_->clear();
        if (!active_) return;

        const float sw = static_cast<float>(std::max(1u, engine.render().hdrTarget()->width()));
        const float sh = static_cast<float>(std::max(1u, engine.render().hdrTarget()->height()));

        overlay_cb_->setRenderTarget(Render::RenderTargetId::backbuffer());
        // Deep studio letterbox backdrop
        overlay_cb_->drawRect(0.0f, 0.0f, sw, sh, Math::Color(0.03f, 0.04f, 0.07f, 1.0f));

        Vision::ViewportMapping view;
        view.dst_x = 0.0f;
        view.dst_y = 0.0f;
        view.dst_w = sw;
        view.dst_h = sh;
        view.mirror_x = effects_.config().mirror_x;

        if (video_texture_ && video_sampler_ && video_tex_w_ > 0 && video_tex_h_ > 0)
        {
            // Aspect-fit letterbox / pillarbox so camera & photos never stretch!
            const float src_aspect = static_cast<float>(video_tex_w_) / static_cast<float>(video_tex_h_);
            const float dst_aspect = sw / sh;
            if (src_aspect > dst_aspect)
            {
                view.dst_w = sw;
                view.dst_h = sw / src_aspect;
                view.dst_x = 0.0f;
                view.dst_y = (sh - view.dst_h) * 0.5f;
            }
            else
            {
                view.dst_h = sh;
                view.dst_w = sh * src_aspect;
                view.dst_x = (sw - view.dst_w) * 0.5f;
                view.dst_y = 0.0f;
            }

            const float br = std::max(0.1f, std::min(1.0f, backdrop_brightness_));
            const Math::Color tint(br, br, br, 1.0f);
            const Math::Vec2 uv0(view.mirror_x ? 1.0f : 0.0f, 0.0f);
            const Math::Vec2 uv1(view.mirror_x ? 0.0f : 1.0f, 1.0f);
            overlay_cb_->drawSprite(video_texture_, video_sampler_,
                                    view.dst_x, view.dst_y, view.dst_w, view.dst_h,
                                    uv0, uv1, tint, Render::Blend2D::Alpha, 0.0f);
        }

        // Render landmarks + additive particles + SDF rotated musical notes
        effects_.render(*overlay_cb_, displayed_result_, view);

        if (show_hud_banner_)
        {
            const float pad_y = 32.0f;
            overlay_cb_->drawRect(14.0f, pad_y, std::min(sw - 28.0f, 760.0f), 64.0f,
                                  Math::Color(0.04f, 0.06f, 0.11f, 0.76f));
            overlay_cb_->drawRectOutline(14.0f, pad_y, std::min(sw - 28.0f, 760.0f), 64.0f,
                                         Math::Color(0.28f, 0.78f, 0.98f, 0.55f), 1.5f);

            char line1[256];
            std::snprintf(line1, sizeof(line1), "VISION FX STUDIO  |  %s",
                          Vision::visionEffectModeName(effects_.config().mode));
            overlay_cb_->drawText(line1, 26.0f, pad_y + 10.0f, 18.0f,
                                  Math::Color(0.92f, 0.97f, 1.0f, 0.98f));

            const float jaw = displayed_result_.faces.empty() ? 0.0f : displayed_result_.faces.front().jaw_open;
            const float bl = displayed_result_.faces.empty() ? 0.0f : displayed_result_.faces.front().eye_blink_left;
            const float br = displayed_result_.faces.empty() ? 0.0f : displayed_result_.faces.front().eye_blink_right;

            char line2[320];
            std::snprintf(line2, sizeof(line2),
                          "Hand: %s (%.0f%%, r=%.2f)   |   Face: jawOpen=%.2f  blinkL=%.2f  blinkR=%.2f   |   %.2f ms",
                          displayed_result_.primary_gesture.c_str(),
                          displayed_result_.primary_gesture_score * 100.0f,
                          effects_.gestureMeanRadius(),
                          jaw, bl, br,
                          displayed_result_.stats.total_ms);
            overlay_cb_->drawText(line2, 26.0f, pad_y + 36.0f, 15.0f,
                                  Math::Color(0.58f, 0.88f, 1.0f, 0.95f));
        }
    }

    void VisionFXStudio::drawControlPanel(Engine &engine, bool *p_open)
    {
        (void)engine;
        ImGui::SetNextWindowPos(ImVec2(16, 108), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2(430, 585), ImGuiCond_FirstUseEver);
        if (!ImGui::Begin("Vision FX Studio (Camera + MediaPipe + Particles)", p_open))
        {
            ImGui::End();
            return;
        }

        // ---- 1. Effect Selector (Primary Acceptance Switch) ----------------
        ImGui::TextColored(ImVec4(0.38f, 0.88f, 1.0f, 1.0f), "1. Particle Effect Mode");
        int mode_idx = static_cast<int>(effects_.config().mode);
        if (ImGui::RadioButton("Hand Gesture: Fist Gather / Palm Spread", mode_idx == 0))
            effects_.config().mode = Vision::VisionEffectMode::Gesture;
        if (ImGui::RadioButton("Face Expression: Mouth Flame + Blink Notes", mode_idx == 1))
            effects_.config().mode = Vision::VisionEffectMode::Face;
        if (ImGui::RadioButton("Combo Stage: Hand + Face Simultaneous", mode_idx == 2))
            effects_.config().mode = Vision::VisionEffectMode::Both;

        ImGui::SliderFloat("Particle Density", &effects_.config().particle_scale, 0.30f, 2.20f, "%.2fx");
        ImGui::SliderFloat("Gesture Sensitivity", &effects_.config().gesture_sensitivity, 0.40f, 2.00f, "%.2f");
        ImGui::SliderFloat("Flame Intensity", &effects_.config().fire_intensity, 0.30f, 2.20f, "%.2f");
        ImGui::SliderFloat("Blink Note Burst", &effects_.config().note_intensity, 0.40f, 2.20f, "%.2f");
        ImGui::Checkbox("Show 478-Face & 21-Hand Landmarks", &effects_.config().draw_landmarks);
        ImGui::SameLine();
        ImGui::Checkbox("HUD Banner", &show_hud_banner_);

        if (ImGui::Button("Pulse Fist")) effects_.triggerManualFist(1.2f);
        ImGui::SameLine();
        if (ImGui::Button("Pulse Palm")) effects_.triggerManualOpenPalm(1.2f);
        ImGui::SameLine();
        if (ImGui::Button("Pulse Fire")) effects_.triggerManualFire(1.2f);
        ImGui::SameLine();
        if (ImGui::Button("Wink L ♪")) effects_.triggerManualBlink(true, false);
        ImGui::SameLine();
        if (ImGui::Button("Wink R ♫")) effects_.triggerManualBlink(false, true);

        ImGui::Separator();

        // ---- 2. Video Input Source (macOS Camera / Photos / Actor) ---------
        ImGui::TextColored(ImVec4(0.38f, 0.88f, 1.0f, 1.0f), "2. Input Source & macOS Camera");
        const char *sources[] = {
            "Auto (Camera -> Synthetic)",
            "Mac Camera (AVFoundation)",
            "Real Photo Suite (MediaPipe)",
            "Live Synthetic Studio Actor",
        };
        int src_idx = static_cast<int>(input_mode_);
        if (ImGui::Combo("Input Mode", &src_idx, sources, 4))
        {
            input_mode_ = static_cast<VisionInputMode>(src_idx);
            openConfiguredSource(true);
        }

        if (input_mode_ == VisionInputMode::Auto || input_mode_ == VisionInputMode::LiveCamera)
        {
            if (devices_.empty())
            {
                ImGui::TextDisabled("No hardware camera enumerated on this host.");
            }
            else
            {
                std::string cur_cam = devices_[static_cast<size_t>(selected_device_)].name;
                if (ImGui::BeginCombo("Camera Device", cur_cam.c_str()))
                {
                    for (int i = 0; i < static_cast<int>(devices_.size()); ++i)
                    {
                        const bool sel = (i == selected_device_);
                        if (ImGui::Selectable(devices_[static_cast<size_t>(i)].name.c_str(), sel))
                        {
                            selected_device_ = i;
                            input_mode_ = VisionInputMode::LiveCamera;
                            openConfiguredSource(true);
                        }
                    }
                    ImGui::EndCombo();
                }
            }
            if (ImGui::Button("Open / Reconnect Camera"))
            {
                refreshCameraDevices();
                input_mode_ = VisionInputMode::LiveCamera;
                openConfiguredSource(true);
            }
            ImGui::SameLine();
            if (ImGui::Button("Refresh Devices")) refreshCameraDevices();
            ImGui::SameLine();
            ImGui::Checkbox("Mirror Selfie", &effects_.config().mirror_x);
        }
        else if (input_mode_ == VisionInputMode::PhotoBenchmark)
        {
            if (!photo_samples_.empty())
            {
                const char *cur = photo_samples_[static_cast<size_t>(selected_photo_)].label.c_str();
                if (ImGui::BeginCombo("Sample Photo", cur))
                {
                    for (int i = 0; i < static_cast<int>(photo_samples_.size()); ++i)
                    {
                        if (ImGui::Selectable(photo_samples_[static_cast<size_t>(i)].label.c_str(), i == selected_photo_))
                        {
                            selectPhotoPreset(i);
                        }
                    }
                    ImGui::EndCombo();
                }
            }
            ImGui::InputText("Custom Image", custom_photo_path_, sizeof(custom_photo_path_));
            if (ImGui::Button("Load Custom Image")) openConfiguredSource(false);
        }
        else if (input_mode_ == VisionInputMode::SyntheticActor)
        {
            int pose_idx = static_cast<int>(camera_.syntheticPoseMode());
            const char *poses[] = {
                poseModeLabel(Vision::SyntheticPoseMode::AutoChoreography),
                poseModeLabel(Vision::SyntheticPoseMode::ClosedFist),
                poseModeLabel(Vision::SyntheticPoseMode::OpenPalm),
                poseModeLabel(Vision::SyntheticPoseMode::MouthFire),
                poseModeLabel(Vision::SyntheticPoseMode::EyeBlinkNotes),
            };
            if (ImGui::Combo("Actor Pose", &pose_idx, poses, 5))
            {
                camera_.setSyntheticPoseMode(static_cast<Vision::SyntheticPoseMode>(pose_idx));
            }
            ImGui::Checkbox("Run Neural TFLite on Synthetic Frame", &run_neural_on_synthetic_);
        }

        ImGui::SliderFloat("Video Brightness", &backdrop_brightness_, 0.20f, 1.00f, "%.2f");
        ImGui::TextWrapped("Status: %s (%ux%u, frame #%llu)",
                           status_message_.c_str(),
                           displayed_frame_.width, displayed_frame_.height,
                           static_cast<unsigned long long>(displayed_frame_.serial));

        ImGui::Separator();

        // ---- 3. Vision Algorithm Backend & Thresholds ----------------------
        if (ImGui::CollapsingHeader("3. Algorithm Pipeline & Thresholds", ImGuiTreeNodeFlags_DefaultOpen))
        {
            Vision::VisionSettings &vs = vision_.settings();
            int backend_idx = static_cast<int>(vs.backend);
            const char *backends[] = {
                "MediaPipe Tasks (7-Model In-Process TFLite)",
                "Apple Vision.framework (macOS Native)",
            };
            if (ImGui::Combo("Vision Backend", &backend_idx, backends, Vision::isAppleVisionBackendAvailable() ? 2 : 1))
            {
                vs.backend = static_cast<Vision::VisionBackend>(backend_idx);
                request_tracker_reset_.store(true);
            }
            ImGui::Checkbox("Face Detection + 478 Mesh", &vs.enable_face);
            ImGui::SameLine();
            ImGui::Checkbox("52 Blendshapes", &vs.enable_expressions);
            ImGui::Checkbox("Hand 21-Joint + 3D World", &vs.enable_hands);
            ImGui::SameLine();
            ImGui::Checkbox("Gesture Classifier", &vs.enable_gestures);

            ImGui::SliderFloat("Mouth Open Enter", &vs.mouth_open_enter, 0.12f, 0.70f, "%.2f");
            ImGui::SliderFloat("Blink Enter", &vs.blink_enter, 0.22f, 0.80f, "%.2f");
            ImGui::SliderInt("Inference FPS Cap", &target_inference_fps_, 10, 60);
            {
                std::lock_guard<std::mutex> lock(shared_mutex_);
                shared_settings_ = vs;
            }
        }

        // ---- 4. Live Telemetry & 52 Blendshapes ----------------------------
        if (ImGui::CollapsingHeader("4. Live Algorithm Telemetry", ImGuiTreeNodeFlags_DefaultOpen))
        {
            const Vision::VisionStats &st = displayed_result_.stats;
            ImGui::Text("Backend : %s", Vision::visionBackendName(st.active_backend));
            ImGui::Text("Timing  : total %.2f ms (face %.2f ms | hands %.2f ms)",
                        st.total_ms, st.face_ms, st.hands_ms);
            ImGui::Text("Particles: nebula=%zu (r=%.3f) | fire=%zu | notes=%zu (blinks=%llu)",
                        effects_.gestureParticleCount(), effects_.gestureMeanRadius(),
                        effects_.activeFireParticleCount(), effects_.activeNoteParticleCount(),
                        static_cast<unsigned long long>(effects_.totalBlinksTriggered()));

            if (!displayed_result_.hands.empty())
            {
                const Vision::HandResult &h = displayed_result_.hands.front();
                ImGui::Separator();
                ImGui::Text("Hand (%s, conf %.2f): %s (%.1f%%)",
                            h.handedness_label.c_str(), h.presence,
                            h.gesture.label.c_str(), h.gesture.score * 100.0f);
                ImGui::ProgressBar(h.openness, ImVec2(-1, 0), "Openness (0=Fist .. 1=Open Palm)");
                ImGui::ProgressBar(effects_.gestureGatherFactor(), ImVec2(-1, 0), "Vortex Gather Force");
            }

            if (!displayed_result_.faces.empty())
            {
                const Vision::FaceResult &f = displayed_result_.faces.front();
                ImGui::Separator();
                ImGui::Text("Face (%zu landmarks, conf %.2f)%s",
                            f.landmarks.size(), f.presence, f.mouth_open ? "  [MOUTH OPEN - FIRE!]" : "");
                ImGui::ProgressBar(f.jaw_open, ImVec2(-1, 0), "jawOpen (Flame)");
                ImGui::ProgressBar(f.eye_blink_left, ImVec2(-1, 0), "eyeBlinkLeft (Notes L)");
                ImGui::ProgressBar(f.eye_blink_right, ImVec2(-1, 0), "eyeBlinkRight (Notes R)");
                ImGui::ProgressBar(f.smile, ImVec2(-1, 0), "mouthSmile");

                if (!f.blendshapes.empty())
                {
                    ImGui::Checkbox("Inspect all 52 ARKit Blendshapes", &show_all_blendshapes_);
                    if (show_all_blendshapes_ && ImGui::BeginChild("blendshapes_scroll", ImVec2(0, 160), true))
                    {
                        for (int i = 0; i < Vision::kBlendshapeCount && i < static_cast<int>(f.blendshapes.size()); ++i)
                        {
                            ImGui::ProgressBar(f.blendshapes[static_cast<size_t>(i)], ImVec2(140, 0));
                            ImGui::SameLine();
                            ImGui::Text("%02d %s (%.2f)", i, Vision::blendshapeName(i), f.blendshapes[static_cast<size_t>(i)]);
                        }
                        ImGui::EndChild();
                    }
                }
            }
        }

        ImGui::End();
    }

} // namespace Demo
