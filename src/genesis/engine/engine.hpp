/*
 * Genesis Render - engine facade
 *
 * Owns the subsystems and drives the frame:
 *
 *   input.beginFrame -> window.pollEvents -> ui.beginFrame -> [demo UI panels]
 *   -> ui.endFrame (ImGui::Render) -> device.beginFrame -> world.update
 *   (ScriptSystem 50 -> CameraControllerSystem 90 -> TransformSystem 100 ->
 *    RenderSystem 200 sync) -> RenderSystem.renderFrame (HDR pass + present
 *    pass, with the ImGui draw data composited inside the present pass)
 *   -> device.endFrame (submit + present)
 */
#ifndef __GENESIS_ENGINE_HPP__
#define __GENESIS_ENGINE_HPP__

#include "api/engine_apis.hpp"
#include "ecs/components.hpp"
#include "game/multiplayer.hpp"
#include "ecs/systems.hpp"
#include "platform_layer/input_system.hpp"
#if defined(GENESIS_MOBILE)
#include "platform_layer/mobile_performance.hpp"
#endif
#include "physics/physics.hpp"
#include "platform_layer/window_system.hpp"
#include "renderer/render_system.hpp"
#include "rhi/rhi.hpp"
#include "script/script_system.hpp"
#include "ui/ui_system.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace Genesis
{
    class AssetPackage;

    namespace Script
    {
        class JSSystem;
    }
    namespace API
    {
        class ComputeAPI;
        class RenderingAPI;
        class RayTracingAPI;
        class EncoderDecoderAPI;
    }
    namespace Animation
    {
        class AnimationSystem;
        class SkeletonSystem;
        class RagdollActivationSystem;
        class RagdollPoseSystem;
    }
    namespace Particles { class ParticleSystem; }
    namespace Navigation
    {
        class NavigationSystem;
        class BehaviorTreeSystem;
    }
    namespace Vision { class VisionSystem; }
    namespace Audio
    {
        class AudioServer;
        class AudioSystem;
    }
    namespace Assets
    {
        class AssetPipeline;
        struct AssetRecord;
    }
    namespace Game
    {
        class GameStorage;
        class GameUI;
    }
    using AssetPackagePtr = std::shared_ptr<AssetPackage>;

    struct EngineConfig
    {
        std::string app_name = "Genesis Render";
        std::string asset_dir = "assets";
        uint32_t width = 1280;
        uint32_t height = 720;
        RHI::BackendType backend = RHI::BackendType::OpenGL;
        bool headless = false;          // hidden window, no presentation
        bool vsync = true;
        bool enable_validation = false;
        bool srgb_backbuffer = false;
        bool enable_ui = true;
        bool enable_script = true;
        bool enable_js = true;
        bool enable_audio = true;
        // Editor applications cancel tools on Escape instead of quitting.
        bool quit_on_escape = true;
        // Optional ImGui Docking & HiDPI TTF font configuration for standalone tools/editors.
        bool ui_enable_docking = false;
        std::string ui_font_path;
        float ui_font_size = 15.0f;
        bool ui_font_dpi_scale = true;
        float max_delta_time = 0.1f;    // clamp huge frame steps (e.g. after a stall)
        float fixed_delta_time = 0.0f;  // > 0: every frame advances by exactly this (recording)
        uint32_t max_frames = 0;        // 0 == run until the window closes
        std::string sdf_font_path;      // TTF for SDF text; "" disables text/overlay
        Render::EffectTier effect_tier = Render::EffectTier::Scene;
        Render::ResolutionPreset resolution_preset = Render::ResolutionPreset::Scene;
        bool resizable = true;
        // Concurrent players must not replace each other's file-backed assets.
        bool isolate_package_cache = false;
    };

    struct GraphRaySources;
    class Engine
    {
    public:
        Engine();
        ~Engine();

        bool initialize(const EngineConfig &config);
        void shutdown();

        // Runs until the window closes or `max_frames` is reached.
        void run();
        // Executes exactly one frame.  Returns false when the engine wants to quit.
        bool tick();

        // Host pause: keep UI, asset polling and presentation alive without
        // changing gameplay systems' own enabled, paused or time-scale settings.
        void setSimulationSuspended(bool suspended);
        bool simulationSuspended() const { return world_ && world_->simulationSuspended(); }
        float simulationDelta() const { return simulation_delta_; }

        void requestQuit() { quit_requested_ = true; }
        bool quitRequested() const { return quit_requested_; }
        void setQuitOnEscape(bool enabled) { config_.quit_on_escape = enabled; }

        // Subsystem access
        ECS::World &world() { return *world_; }
        const ECS::World &world() const { return *world_; }
        Render::RenderSystem &render() { return *render_; }
        const Render::RenderSystem &render() const { return *render_; }
        UI::UISystem &ui() { return ui_; }
        Net::Session &multiplayer() { return multiplayer_; }
        const Net::Session &multiplayer() const { return multiplayer_; }
        Script::ScriptSystem &script() { return *script_; }
        bool hasScript() const { return script_ != nullptr; }
        Script::JSSystem &js() { return *js_; }
        bool hasJS() const { return js_ != nullptr; }
        EngineAPIs apis()
        {
            return EngineAPIs{rendering_.get(), compute_.get(), ray_tracing_.get(), encoder_decoder_.get()};
        }
        API::RenderingAPI &rendering() { return *rendering_; }
        API::ComputeAPI &compute() { return *compute_; }
        API::RayTracingAPI &rayTracing() { return *ray_tracing_; }
        API::EncoderDecoderAPI &encoderDecoder() { return *encoder_decoder_; }
        Animation::AnimationSystem &animation() { return *animation_; }
        bool hasAnimation() const { return animation_ != nullptr; }
        Physics::PhysicsSystem &physics() { return *physics_; }
        bool hasPhysics() const { return physics_ != nullptr; }
        Particles::ParticleSystem &particles() { return *particles_; }
        bool hasParticles() const { return particles_ != nullptr; }
        Navigation::NavigationSystem &navigation() { return *navigation_; }
        bool hasNavigation() const { return navigation_ != nullptr; }
        Navigation::BehaviorTreeSystem &behaviorTrees() { return *behavior_trees_; }
        bool hasBehaviorTrees() const { return behavior_trees_ != nullptr; }
        Audio::AudioServer &audio() { return *audio_server_; }
        const Audio::AudioServer &audio() const { return *audio_server_; }
        bool hasAudio() const;
        Audio::AudioSystem *audioSystem() { return audio_system_; }
        Vision::VisionSystem &vision() { return *vision_; }
        Assets::AssetPipeline &assets() { return *assets_; }
        const Assets::AssetPipeline &assets() const { return *assets_; }
        bool hasAssets() const;
        Game::GameStorage &storage() { return *storage_; }
        const Game::GameStorage &storage() const { return *storage_; }
        bool hasStorage() const { return storage_ != nullptr; }
        Game::GameUI &gameUI() { return *game_ui_; }
        const Game::GameUI &gameUI() const { return *game_ui_; }
        bool hasGameUI() const { return game_ui_ != nullptr; }
        Platform::InputSystem &input() { return input_; }
        Platform::WindowSystem &window() { return window_; }
        RHI::RHIDevice *device() { return device_; }
        const EngineConfig &config() const { return config_; }
        void setAssetDir(const std::string &dir)
        {
            config_.asset_dir = dir;
            if (render_) render_->setGaussianAssetRoot(dir);
        }
        bool isInitialized() const { return initialized_; }

        // Demo / editor hook: called every frame between ImGui::NewFrame and
        // ImGui::Render, so panels can be built with the regular ImGui API.
        using UiDrawCallback = std::function<void(Engine &)>;
        void setUiDrawCallback(UiDrawCallback cb) { ui_draw_callback_ = cb; }

        // Statistics
        // With a fixed time step these report the simulated rate.
        float fps() const { return config_.fixed_delta_time > 0.0f ? 1.0f / config_.fixed_delta_time : fps_; }
        double frameTimeMs() const { return config_.fixed_delta_time > 0.0f ? config_.fixed_delta_time * 1000.0 : frame_ms_; }
        uint64_t frameCount() const { return frame_count_; }
#if defined(GENESIS_MOBILE)
        bool inBackground() const { return in_background_; }
        uint64_t resumeCount() const { return resume_count_; }
        const Platform::ThermalPolicy &thermalPolicy() const { return thermal_policy_; }
#endif
        double uptimeSeconds() const;

        // Offscreen capture (RGBA8, row 0 == top of the image).
        bool captureFrame(std::vector<uint8_t> &rgba_out, uint32_t &width, uint32_t &height);
        bool saveScreenshot(const std::string &path); // .png or .tga by extension

        // ---- dynamic asset packages ---------------------------------
        // Loads a .gpkg and extracts it into <asset_dir>/.package_cache/<name>
        // (or a private directory for isolated sessions). The
        // package stays alive (and is exposed to the package browser) until
        // unloadAssetPackage().
        AssetPackagePtr loadAssetPackage(const std::string &path, std::string *error = nullptr);
        void unloadAssetPackage();
        bool packageCacheHit() const { return package_cache_hit_; }
        const AssetPackagePtr &activePackage() const { return active_package_; }
        const std::string &packageRoot() const { return package_root_; }

        // Deferred scene transition safe to call from Lua/JS tick() hooks
        // without invalidating active ECS/script iterators. Applied at the
        // start of the next world update in Engine::tick().
        void requestLoadScene(const std::string &scene_path, const std::string &asset_root = "",
                              bool clear_world = true);
        void cancelPendingSceneLoad() { pending_scene_load_ = {}; }
        bool hasPendingSceneLoad() const { return pending_scene_load_.pending; }
        const std::string &lastSceneError() const { return last_scene_error_; }

        // Aggregated script diagnostics across Lua and JS subsystems.
        std::vector<std::string> collectScriptErrors() const;
        void clearScriptErrors();

        // Loads a model, creates an entity for it and wires up the GPU meshes.
        ECS::Entity spawnModel(const std::string &path, const Math::Vec3 &position = Math::Vec3(0.0f),
                               float scale = 1.0f, const std::string &name_override = "");
        // Shares immutable geometry, skins and clips while creating independent
        // ECS animation/skinning state and GPU mesh bindings.
        ECS::Entity spawnModel(const std::shared_ptr<ModelData> &model, const std::string &name,
                               const Math::Vec3 &position = Math::Vec3(0.0f), float scale = 1.0f);

    private:
        EngineConfig config_;
        std::unique_ptr<GraphRaySources> graph_ray_sources_;
        Platform::WindowSystem window_;
        Platform::InputSystem input_;
        Platform::Timer timer_;
        UI::UISystem ui_;
        RHI::RHIDevice *device_ = nullptr;
        std::unique_ptr<ECS::World> world_;
        // Systems are owned by the world's scheduler; the engine keeps raw
        // pointers for direct access (render settings, capture, scripting).
        Render::RenderSystem *render_ = nullptr;
        Net::Session multiplayer_;
        Script::ScriptSystem *script_ = nullptr;
        Script::JSSystem *js_ = nullptr;
        Animation::AnimationSystem *animation_ = nullptr;
        Animation::SkeletonSystem *skeleton_system_ = nullptr;
        Animation::RagdollActivationSystem *ragdoll_activation_system_ = nullptr;
        Animation::RagdollPoseSystem *ragdoll_pose_system_ = nullptr;
        Particles::ParticleSystem *particles_ = nullptr;
        Navigation::NavigationSystem *navigation_ = nullptr;
        Navigation::BehaviorTreeSystem *behavior_trees_ = nullptr;
        Audio::AudioSystem *audio_system_ = nullptr;
        Vision::VisionSystem *vision_ = nullptr;
        std::unique_ptr<Audio::AudioServer> audio_server_;
        std::unique_ptr<Assets::AssetPipeline> assets_;
        std::unique_ptr<Game::GameStorage> storage_;
        std::unique_ptr<Game::GameUI> game_ui_;
        void onAssetReimported(const Assets::AssetRecord &record);
        Physics::PhysicsSystem *physics_ = nullptr;
        ECS::TransformSystem *transform_system_ = nullptr;
        std::unique_ptr<API::RenderingAPI> rendering_;
        std::unique_ptr<API::ComputeAPI> compute_;
        std::unique_ptr<API::RayTracingAPI> ray_tracing_;
        std::unique_ptr<API::EncoderDecoderAPI> encoder_decoder_;
        ECS::CameraControllerSystem *camera_controller_system_ = nullptr;

        AssetPackagePtr active_package_;
        bool package_cache_hit_ = false;
        std::string package_root_;

        struct PendingSceneLoad
        {
            bool pending = false;
            std::string path;
            std::string asset_root;
            bool clear_world = true;
        };
        PendingSceneLoad pending_scene_load_;
        std::string last_scene_error_;
        void processPendingSceneLoad();

        UiDrawCallback ui_draw_callback_;
        bool initialized_ = false;
#if defined(GENESIS_MOBILE)
        bool in_background_ = false;
        bool resume_simulation_ = false;
        uint64_t resume_count_ = 0;
        Platform::ThermalPolicy thermal_policy_;
#endif
        bool quit_requested_ = false;
        uint64_t frame_count_ = 0;
        float fps_ = 0.0f;
        double frame_ms_ = 0.0;
        double sim_time_ = 0.0;
        double frame_start_seconds_ = 0.0;
        double suspended_seconds_ = 0.0;
        double last_pause_change_ = 0.0;
        float simulation_delta_ = 0.0f;
        float beginFrameDelta(double real_seconds);
        void updateSimulation(float frame_delta);
        double fps_accumulator_ = 0.0;
        uint32_t fps_frames_ = 0;
        uint32_t frame_acquire_failures_ = 0;
    };

} // namespace Genesis

#endif /* __GENESIS_ENGINE_HPP__ */
