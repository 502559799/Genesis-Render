/*
 * Genesis Render - Vision FX Interactive Studio Scene (`--scene vision`).
 *
 * Connects macOS AVFoundation live camera (with graceful fallback to real
 * MediaPipe photo benchmarks or procedural studio actor), the dual-core
 * VisionEngine (7-model MediaPipe TFLite + Apple Vision), and the two
 * algorithm-driven particle effects across OpenGL, Vulkan, Metal, and WebGPU.
 */
#ifndef __GENESIS_DEMO_VISION_FX_STUDIO_HPP__
#define __GENESIS_DEMO_VISION_FX_STUDIO_HPP__

#include "engine/engine.hpp"
#include "renderer/command_buffer.hpp"
#include "vision/camera_capture.hpp"
#include "vision/vision_effects.hpp"
#include "vision/vision_engine.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace Demo
{
    enum class VisionInputMode : int
    {
        Auto = 0,           // Try macOS live camera first; gracefully fall back to Synthetic Actor
        LiveCamera = 1,     // Explicit macOS AVFoundation / Linux V4L2 camera
        PhotoBenchmark = 2, // Built-in real photos run through the 7-model MediaPipe TFLite graph
        SyntheticActor = 3, // Procedural studio actor with synchronized ground-truth or neural inference
    };

    struct VisionLaunchOptions
    {
        VisionInputMode source = VisionInputMode::Auto;
        Genesis::Vision::VisionEffectMode effect = Genesis::Vision::VisionEffectMode::Both;
        Genesis::Vision::VisionBackend backend = Genesis::Vision::VisionBackend::MediaPipeTFLite;
        Genesis::Vision::SyntheticPoseMode pose = Genesis::Vision::SyntheticPoseMode::AutoChoreography;
        std::string photo_preset; // e.g. "fist", "palm", "victory", "portrait", or file path
        bool deterministic_sync = false;
    };

    class VisionFXStudio
    {
    public:
        VisionFXStudio();
        ~VisionFXStudio();

        VisionFXStudio(const VisionFXStudio &) = delete;
        VisionFXStudio &operator=(const VisionFXStudio &) = delete;

        bool activate(Genesis::Engine &engine, const std::string &asset_dir,
                      const VisionLaunchOptions &launch);
        void deactivate(Genesis::Engine &engine);
        bool isActive() const { return active_; }

        void update(Genesis::Engine &engine, float dt);
        void recordCommands(Genesis::Engine &engine);
        void drawControlPanel(Genesis::Engine &engine, bool *p_open);

        // Programmatic hooks for `--selftest` & automated verification.
        void setEffectMode(Genesis::Vision::VisionEffectMode mode);
        Genesis::Vision::VisionEffectMode effectMode() const { return effects_.config().mode; }
        bool selectPhotoPreset(int index);
        void setSyntheticPose(Genesis::Vision::SyntheticPoseMode pose);

        const Genesis::Vision::VisionResult &latestResult() const { return displayed_result_; }
        const Genesis::Vision::VisionParticleEffects &effects() const { return effects_; }
        Genesis::Vision::VisionParticleEffects &effects() { return effects_; }
        Genesis::Render::CommandBufferPtr commandBuffer() const { return overlay_cb_; }

    private:
        struct PhotoSample
        {
            std::string label;
            std::string rel_path;
            Genesis::Vision::VisionEffectMode recommended_effect;
        };

        bool openConfiguredSource(bool allow_camera_prompt);
        void refreshCameraDevices();
        void startWorkerThread();
        void stopWorkerThread();
        void workerLoop();
        void runSingleFrameSync(float dt);
        void uploadVideoFrame(Genesis::Engine &engine, const Genesis::Vision::CameraFrame &frame);
        void releaseVideoTexture(Genesis::Engine &engine);

        bool active_ = false;
        bool deterministic_sync_ = false;
        std::string asset_dir_;

        // Input & algorithm instances
        Genesis::Vision::CameraCapture camera_;
        Genesis::Vision::VisionEngine vision_;
        Genesis::Vision::ExpressionStateMachine synthetic_expr_fsm_;
        Genesis::Vision::VisionParticleEffects effects_;

        VisionInputMode input_mode_ = VisionInputMode::Auto;
        VisionInputMode active_source_kind_ = VisionInputMode::SyntheticActor;
        std::vector<Genesis::Vision::CameraDevice> devices_;
        int selected_device_ = 0;
        std::vector<PhotoSample> photo_samples_;
        int selected_photo_ = 0;
        char custom_photo_path_[512] = "";
        bool run_neural_on_synthetic_ = false;
        std::string status_message_;

        // Display & HUD options
        float backdrop_brightness_ = 0.86f;
        bool show_hud_banner_ = true;
        bool show_all_blendshapes_ = false;
        int target_inference_fps_ = 30;

        // Async worker synchronization (interactive mode)
        std::thread worker_;
        std::atomic<bool> worker_running_{false};
        std::mutex shared_mutex_;
        std::condition_variable shared_cv_;
        Genesis::Vision::CameraFrame pending_infer_frame_;
        uint64_t submitted_infer_serial_ = 0;
        uint64_t completed_infer_serial_ = 0;
        Genesis::Vision::VisionSettings shared_settings_;
        Genesis::Vision::VisionResult shared_result_;
        std::atomic<bool> request_tracker_reset_{false};

        // Main-thread presentation state
        Genesis::Vision::CameraFrame displayed_frame_;
        uint64_t uploaded_tex_serial_ = 0;
        uint64_t consumed_result_serial_ = 0;
        Genesis::Vision::VisionResult displayed_result_;

        Genesis::RHI::RHITexture *video_texture_ = nullptr;
        Genesis::RHI::RHISampler *video_sampler_ = nullptr;
        uint32_t video_tex_w_ = 0;
        uint32_t video_tex_h_ = 0;
        Genesis::Render::CommandBufferPtr overlay_cb_;
    };

} // namespace Demo

#endif /* __GENESIS_DEMO_VISION_FX_STUDIO_HPP__ */
