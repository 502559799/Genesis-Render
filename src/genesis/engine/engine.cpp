/*
 * Genesis Render - engine facade implementation
 */
#include "debug/frame_profile.hpp"
#include "engine/engine.hpp"
#if defined(GENESIS_MOBILE)
#include "platform_layer/mobile_viewport.hpp"
#endif
#include "animation/animation_system.hpp"
#include "animation/skeleton.hpp"
#include "animation/ragdoll.hpp"
#include "assets/assets.hpp"
#include "audio/audio.hpp"
#include "game/game_storage.hpp"
#include "game/game_ui.hpp"
#include "game/world_2d.hpp"
#include "game/terrain.hpp"
#include "game/ui_layout.hpp"
#include "navigation/navigation_system.hpp"
#include "navigation/behavior_tree_system.hpp"
#include "particles/particle_system.hpp"
#include "api/compute_api.hpp"
#include "api/encoder_decoder_api.hpp"
#include "api/ray_tracing_api.hpp"
#include "engine/graph_ray_sources.hpp"
#include "api/rendering_api.hpp"
#include "debug/profiler.hpp"
#include "foundation_layer/genesis_log.hpp"
#include "resource/asset_package.hpp"
#include "resource/resource_types.hpp"
#include "reflection/engine_bindings.hpp"
#include "scene/scene_loader.hpp"
#include "script/js_system.hpp"
#include "vision/vision_system.hpp"

#include <algorithm>
#include <cmath>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <filesystem>

namespace Genesis
{
    namespace
    {
        void uiPostPresentHook(RHI::RHICommandBuffer *cmd, const Render::TargetRef &target, void *user)
        {
            Engine *engine = static_cast<Engine *>(user);
            if (engine) engine->ui().renderInto(cmd, target);
        }
    } // namespace

    Engine::Engine() {}

    Engine::~Engine()
    {
        shutdown();
    }

    bool Engine::hasAudio() const
    {
        return audio_server_ != nullptr && audio_server_->isInitialized();
    }

    bool Engine::hasAssets() const
    {
        return assets_ != nullptr && assets_->isInitialized();
    }

    bool Engine::initialize(const EngineConfig &config)
    {
        config_ = config;
        timer_.reset();
#if defined(GENESIS_MOBILE)
        in_background_ = resume_simulation_ = false;
        resume_count_ = 0;
        thermal_policy_ = {};
#endif
        sim_time_ = frame_start_seconds_ = suspended_seconds_ = last_pause_change_ = 0.0;
        simulation_delta_ = 0.0f;

        // ---- window -----------------------------------------------------
        Platform::WindowDesc wdesc;
        wdesc.title = config_.app_name;
        wdesc.width = config_.width;
        wdesc.height = config_.height;
        wdesc.backend = config_.backend;
        wdesc.hidden = config_.headless;
        // Offscreen renders (tests, screenshots) must produce exactly the
        // requested pixel size, so Retina backing scale is only used on screen.
        wdesc.high_dpi = !config_.headless;
#if defined(GENESIS_MOBILE)
        wdesc.resizable = false;
        wdesc.fullscreen = true;
#else
        wdesc.resizable = config_.resizable;
#endif
        if (!window_.initialize(wdesc))
        {
            GEN_LOG_ERROR("[Engine] window initialisation failed");
            return false;
        }

        // ---- RHI device -------------------------------------------------
        RHI::DeviceDesc ddesc;
        ddesc.backend = config_.backend;
        ddesc.native_window = window_.handle();
        ddesc.width = window_.drawableWidth();
        ddesc.height = window_.drawableHeight();
        // GENESIS_VALIDATION=1 turns on API validation for any run (tests,
        // screenshots): Vulkan validation layers / per-command GL checks.
        ddesc.enable_validation = config_.enable_validation || std::getenv("GENESIS_VALIDATION") != nullptr;
        ddesc.headless = config_.headless;
        ddesc.vsync = config_.vsync;
        ddesc.srgb_backbuffer = config_.srgb_backbuffer;
        ddesc.app_name = config_.app_name;
        device_ = RHI::RHIDevice::create(ddesc);
        if (!device_)
        {
            GEN_LOG_ERROR("[Engine] failed to create the %s backend", RHI::backendTypeName(config_.backend));
            return false;
        }
        if (!config_.headless)
        {
#if defined(GENESIS_MOBILE) && defined(__APPLE__)
            SDL_ShowWindow(window_.handle());
#endif
            // SDL queries the true Retina backing resolution only after the
            // GL context / Metal view / Vulkan surface has been attached.
            window_.refreshDrawableSize();
            if (window_.drawableWidth() > 0 && window_.drawableHeight() > 0 &&
                (device_->swapchainWidth() != window_.drawableWidth() ||
                 device_->swapchainHeight() != window_.drawableHeight()))
            {
                device_->resizeSwapchain(window_.drawableWidth(), window_.drawableHeight());
            }
        }

        // ---- asset pipeline ---------------------------------------------
        assets_ = std::make_unique<Assets::AssetPipeline>();
        {
            Assets::AssetPipelineConfig pcfg;
            pcfg.asset_root = config_.asset_dir;
#if defined(GENESIS_MOBILE)
            // Packaged assets cannot change during a session.
            pcfg.auto_reimport = false;
#else
            pcfg.auto_reimport = true;
#endif
            pcfg.poll_interval_seconds = 0.75f;
            pcfg.install_io_hooks = true;
            assets_->initialize(pcfg);
            assets_->addReimportListener([this](const Assets::AssetRecord &rec) {
                onAssetReimported(rec);
            });
        }

        // ---- world + systems -------------------------------------------
        // The scheduler owns every system; `order()` decides the tick sequence
        // (Script 50 -> CameraController 90 -> Transform 100 -> Render 200).
        world_ = std::make_unique<ECS::World>("main");

        render_ = world_->scheduler().addSystem<Render::RenderSystem>(device_);
        uint32_t ram_mib = 0;
#if !defined(__EMSCRIPTEN__)
        ram_mib = uint32_t(std::max(0, SDL_GetSystemRAM()));
#endif
#if defined(GENESIS_MOBILE)
        render_->setQualityDefaults(config_.effect_tier, ram_mib, true);
#else
        render_->setQualityDefaults(config_.effect_tier, ram_mib);
#endif
        // Resolve the SDF font: explicit path, or a default under the asset dir.
        std::string font_path = config_.sdf_font_path;
        if (font_path.empty())
        {
            std::string candidate = ResourceIO::joinPath(config_.asset_dir, "fonts/DejaVuSans.ttf");
            if (ResourceIO::fileExists(candidate)) font_path = std::move(candidate);
        }
        render_->setGaussianAssetRoot(config_.asset_dir);
        if (!render_->initialize(window_.drawableWidth(), window_.drawableHeight(), font_path))
        {
            GEN_LOG_ERROR("[Engine] render system initialisation failed");
            return false;
        }

#if defined(GENESIS_MOBILE)
        const auto viewport = Platform::MobileViewport::fit(render_->width(), render_->height());
        render_->setLogicalViewportSize(viewport.width, viewport.height);
        input_.setTouchViewport(viewport.width, viewport.height);
#endif
        // The four public APIs.  Rendering/Compute are available immediately;
        // ray tracing and codecs initialise lazily but are reported here.
        rendering_ = std::make_unique<API::RenderingAPI>();
        rendering_->initialize(device_, render_, world_.get());
        compute_ = std::make_unique<API::ComputeAPI>();
        compute_->initialize(device_);
        ray_tracing_ = std::make_unique<API::RayTracingAPI>();
        ray_tracing_->initialize(compute_.get(), device_, render_);
        graph_ray_sources_ = std::make_unique<GraphRaySources>(*this);
        encoder_decoder_ = std::make_unique<API::EncoderDecoderAPI>();
        encoder_decoder_->initialize();

        // Everything scripts / tools reach through RTTI.
        Reflect::registerEngineTypes();
        Reflect::context() = Reflect::EngineContext{this, world_.get(), render_, &input_};

        world_->scheduler().addSystem<Game::TerrainSystem>()->update_mode = ECS::System::UpdateMode::Presentation;
        physics_ = world_->scheduler().addSystem<Physics::PhysicsSystem>();
        physics_->initialize(world_.get());
        world_->scheduler().addSystem<Game::World2DSystem>(render_);
        world_->scheduler().addSystem<Game::UIInputSystem>(this, render_, &input_);
        world_->scheduler().addSystem<Game::UIRenderSystem>(this, render_);
        vision_ = world_->scheduler().addSystem<Vision::VisionSystem>(
            render_, !config_.headless && config_.fixed_delta_time <= 0.f);

        animation_ = world_->scheduler().addSystem<Animation::AnimationSystem>();
        animation_->initialize(device_, render_, compute_.get());
        ragdoll_activation_system_ = world_->scheduler().addSystem<Animation::RagdollActivationSystem>();
        ragdoll_pose_system_ = world_->scheduler().addSystem<Animation::RagdollPoseSystem>();
        skeleton_system_ = world_->scheduler().addSystem<Animation::SkeletonSystem>();
        particles_ = world_->scheduler().addSystem<Particles::ParticleSystem>();
        particles_->initialize(physics_, device_->info().supports_compute);
        navigation_ = world_->scheduler().addSystem<Navigation::NavigationSystem>(render_);
        behavior_trees_ = world_->scheduler().addSystem<Navigation::BehaviorTreeSystem>(navigation_);

        audio_server_ = std::make_unique<Audio::AudioServer>();
        storage_ = std::make_unique<Game::GameStorage>();
        storage_->configure(config_.asset_dir, config_.app_name);
        game_ui_ = std::make_unique<Game::GameUI>();
        game_ui_->bind(render_, &input_, this);
        if (config_.enable_audio)
        {
            Audio::AudioServerConfig aconf;
            aconf.sample_rate = Audio::kDefaultSampleRate;
            aconf.buffer_frames = Audio::kDefaultMixBlockFrames;
            // Headless runs and fixed-dt video recordings advance audio in deterministic lockstep!
            aconf.deterministic = config_.headless || (config_.fixed_delta_time > 0.0f);
            aconf.open_output_device = !aconf.deterministic;
            std::string layout_candidate = ResourceIO::joinPath(config_.asset_dir, "audio/default_bus_layout.json");
            if (ResourceIO::fileExists(layout_candidate)) aconf.default_bus_layout_path = std::move(layout_candidate);
            audio_server_->initialize(aconf);
            if (audio_server_->isInitialized()) animation_->setAudioServer(audio_server_.get());
            audio_server_->setStreamLoadHook([this](const std::string &path, std::string *err) -> Audio::AudioStreamPtr {
                if (assets_ && assets_->isInitialized())
                    return assets_->loadImportedAudioStream(path, err);
                return nullptr;
            });

            audio_system_ = world_->scheduler().addSystem<Audio::AudioSystem>();
            audio_system_->initialize(audio_server_.get(), particles_, world_.get(), physics_);
        }

        if (config_.enable_script)
        {
            script_ = world_->scheduler().addSystem<Script::ScriptSystem>();
            if (!script_->initialize(world_.get(), render_, &input_))
            {
                GEN_LOG_WARN("[Engine] Lua initialisation failed - continuing without scripting");
                script_ = nullptr;
                config_.enable_script = false;
            }
            else if (behavior_trees_)
            {
                behavior_trees_->setLuaCallbackHandler(
                    [this](ECS::Entity ent, const std::string &fn, Navigation::Blackboard &) -> Navigation::BTStatus {
                        if (!script_) return Navigation::BTStatus::Failure;
                        const int r = script_->callBehaviorCallback(ent, fn);
                        if (r == 1) return Navigation::BTStatus::Running;
                        if (r == 2) return Navigation::BTStatus::Success;
                        return Navigation::BTStatus::Failure;
                    });
            }
        }

#if GENESIS_ENABLE_V8
        if (config_.enable_script && config_.enable_js)
        {
            js_ = world_->scheduler().addSystem<Script::JSSystem>();
            if (!js_->initialize(world_.get(), render_, &input_))
            {
                GEN_LOG_WARN("[Engine] V8 initialisation failed - continuing without JavaScript");
                js_ = nullptr;
            }
        }
#endif

        camera_controller_system_ = world_->scheduler().addSystem<ECS::CameraControllerSystem>(&input_);
        transform_system_ = world_->scheduler().addSystem<ECS::TransformSystem>();

        // Only these systems need to refresh the visible scene while paused.
        transform_system_->update_mode = ECS::System::UpdateMode::Presentation;
        skeleton_system_->update_mode = ECS::System::UpdateMode::Presentation;
        animation_->update_mode = ECS::System::UpdateMode::Presentation;
        navigation_->update_mode = ECS::System::UpdateMode::Presentation;
        render_->update_mode = ECS::System::UpdateMode::Presentation;

        // ---- UI ---------------------------------------------------------
        if (config_.enable_ui)
        {
            float ui_dpi = 1.0f;
            if (config_.ui_font_dpi_scale && window_.width() > 0)
                ui_dpi = std::max(1.0f, (float)window_.drawableWidth() / (float)window_.width());
            if (!ui_.initialize(device_, render_, window_.handle(),
                                config_.ui_font_path, config_.ui_font_size,
                                ui_dpi, config_.ui_enable_docking))
            {
                GEN_LOG_WARN("[Engine] UI initialisation failed - continuing without ImGui");
                config_.enable_ui = false;
            }
            else
            {
                render_->setPostPresentCallback(uiPostPresentHook, this);
            }
        }

        initialized_ = true;
        GEN_LOG_INFO("[Engine] ready: %s %ux%u backend=%s ui=%d script=%d",
                     config_.app_name.c_str(), window_.drawableWidth(), window_.drawableHeight(),
                     RHI::backendTypeName(config_.backend), (int)config_.enable_ui, (int)config_.enable_script);
        return true;
    }

    void Engine::shutdown()
    {
        multiplayer_.close();
        if (!initialized_ && !device_) return;
        if (device_) device_->waitIdle();
        Profile::flushTraceResults();

        if (config_.enable_ui) ui_.shutdown();
        if (Reflect::context().engine == this) Reflect::context() = Reflect::EngineContext();

        // RenderSystem must release its GPU objects before the device dies.
        graph_ray_sources_.reset();
        if (vision_) vision_->stop(*world_);
        vision_ = nullptr;
        if (animation_) animation_->shutdown();
        if (render_) render_->shutdown();
        if (script_) script_->shutdown();
        if (js_) js_->shutdown();
        if (audio_system_) audio_system_->shutdown();
        if (particles_) particles_->shutdown();
        if (physics_) physics_->shutdown();
        if (ray_tracing_) ray_tracing_->shutdown();
        render_ = nullptr;
        script_ = nullptr;
        js_ = nullptr;
        physics_ = nullptr;
        animation_ = nullptr;
        skeleton_system_ = nullptr;
        ragdoll_activation_system_ = nullptr;
        ragdoll_pose_system_ = nullptr;
        particles_ = nullptr;
        navigation_ = nullptr;
        behavior_trees_ = nullptr;
        audio_system_ = nullptr;
        transform_system_ = nullptr;
        camera_controller_system_ = nullptr;

        if (world_)
        {
            world_->clear();
            world_.reset();
        }

        if (audio_server_)
        {
            audio_server_->shutdown();
            audio_server_.reset();
        }

        if (assets_)
        {
            assets_->shutdown();
            assets_.reset();
        }

        if (storage_)
        {
            if (storage_->dirty()) storage_->flush();
            storage_.reset();
        }
        if (game_ui_)
        {
            game_ui_->detach();
            game_ui_.reset();
        }

        unloadAssetPackage();
        ray_tracing_.reset();
        encoder_decoder_.reset();
        if (compute_) compute_->shutdown();
        compute_.reset();
        rendering_.reset();
        if (device_)
        {
#if defined(GENESIS_MOBILE) && defined(__APPLE__)
            if (window_.handle()) SDL_HideWindow(window_.handle());
#endif
            device_->shutdown();
            delete device_;
            device_ = nullptr;
        }
        window_.shutdown();
        initialized_ = false;
    }

    bool Engine::tick()
    {
        if (!initialized_) return false;
        bool sample_resolution = render_->calibratingQuality() ||
                                 (render_->settings().dynamic_resolution && frame_count_ % 4 == 0);
#if defined(GENESIS_MOBILE)
        if (in_background_) sample_resolution = false;
#endif
        Profile::Capture frame(sample_resolution && !Profile::current ? std::make_shared<Profile::Frame>() : nullptr);
        GS_ZONE_N("Engine::tick");

        const double dt_seconds = timer_.tick();
        const float delta_time = beginFrameDelta(dt_seconds);
        frame_ms_ = dt_seconds * 1000.0;

        fps_accumulator_ += dt_seconds;
        ++fps_frames_;
        if (fps_accumulator_ >= 0.5)
        {
            fps_ = (float)((double)fps_frames_ / fps_accumulator_);
            fps_accumulator_ = 0.0;
            fps_frames_ = 0;
        }

        // ---- input ------------------------------------------------------
        {
            GS_PROFILE_SCOPE(Input);
            input_.beginFrame();
            window_.pollEvents([this](const SDL_Event &event)
                               {
                if (config_.enable_ui) ui_.processEvent(event);
#if defined(GENESIS_MOBILE)
                if (event.type == SDL_APP_LOWMEMORY)
                {
                    Assets::EvictionResult cpu, audio;
                    if (hasAssets()) cpu = assets_->trimCpuCaches(0);
                    if (hasAudio()) audio = audio_server_->trimStreamCache(0);
                    // Keep recent textures and use the normal deferred release path.
                    const auto gpu = render_->enforceGpuTextureBudget(0, 120);
                    SDL_Log("Genesis pressure cpu_bytes=%llu audio_bytes=%llu gpu_retired_bytes=%llu",
                            (unsigned long long)cpu.evicted_bytes, (unsigned long long)audio.evicted_bytes,
                            (unsigned long long)gpu.evicted_bytes);
                }
                if (event.type == SDL_APP_WILLENTERBACKGROUND || event.type == SDL_APP_DIDENTERBACKGROUND)
                {
                    if (!in_background_)
                    {
                        resume_simulation_ = !simulationSuspended();
                        setSimulationSuspended(true);
                        if (hasStorage() && storage().dirty()) storage().flush();
#if defined(__ANDROID__)
                        // The Activity can lose its ANativeWindow while the game is paused.
                        device_->destroySwapchain();
#else
                        device_->waitIdle();
#endif
                        in_background_ = true;
                        SDL_Log("Genesis suspended");
                    }
                }
                if (event.type == SDL_APP_DIDENTERFOREGROUND && in_background_)
                {
#if defined(__ANDROID__)
                    // SDL's nativeSendQuit wakes a paused event pump. It emits
                    // foreground events after QUIT even though the Surface is gone.
                    if (window_.shouldClose() || quit_requested_) return;
                    window_.refreshDrawableSize();
                    if (!device_->createSwapchain(window_.handle(), window_.drawableWidth(), window_.drawableHeight()))
                    {
                        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Could not recreate Android surface");
                        requestQuit();
                        return;
                    }
#endif
                    if (resume_simulation_) setSimulationSuspended(false);
                    in_background_ = false;
                    ++resume_count_;
                    fps_frames_ = 0;
                    fps_accumulator_ = 0;
                    SDL_Log("Genesis resumed");
                }
                const Platform::MobileViewport viewport{render_->logicalWidth(), render_->logicalHeight()};
                input_.processEvent(viewport.map(event, window_.width(), window_.height()));
#else
                input_.processEvent(event);
#endif
            });
            input_.flushSyntheticEvents();
        }

        if (window_.shouldClose() || quit_requested_) return false;
        if (config_.quit_on_escape && input_.escapePressed() && !input_.ui_wants_keyboard) return false;

        // ---- resize -----------------------------------------------------
#if defined(GENESIS_MOBILE)
        if (in_background_) { SDL_Delay(64); return true; }
        const auto now_ms = SDL_GetTicks64();
        if (thermal_policy_.due(now_ms))
        {
            thermal_policy_.update(now_ms, Platform::readThermalState());
            if (config_.resolution_preset == Render::ResolutionPreset::Adaptive)
                render_->setAdaptiveCap(thermal_policy_.ceiling());
        }
#endif
        if (!config_.headless && window_.isMinimized())
        {
            SDL_Delay(8);
            return true;
        }
        if (window_.wasResized())
        {
            GS_PROFILE_SCOPE(Resize);
            uint32_t w = window_.drawableWidth();
            uint32_t h = window_.drawableHeight();
            if (w > 0 && h > 0)
            {
                device_->resizeSwapchain(w, h);
                render_->resize(w, h);
            }
            window_.clearResizeFlag();
        }

        // ---- asset pipeline auto-reimport polling -----------------------
        if (assets_ && assets_->isInitialized())
        {
            GS_PROFILE_SCOPE(Assets);
            assets_->update(delta_time);
        }

        // ---- UI frame (must be finished before the render pass records it)
        if (config_.enable_ui)
        {
            GS_PROFILE_SCOPE(UI);
            ui_.beginFrame(&input_, delta_time);
            if (ui_draw_callback_)
            {
                GS_ZONE_N("UI/draw callback (panels)");
                ui_draw_callback_(*this);
            }
            ui_.endFrame();
        }

        // ---- simulation + render ---------------------------------------
        {
            GS_PROFILE_SCOPE(Acquire);
            if (!device_->beginFrame())
            {
                if (device_->deviceLost())
                {
                    GEN_LOG_ERROR("[Engine] rendering device was lost; terminating instead of presenting black frames");
                    return false;
                }
                if (device_->surfaceOccluded())
                {
                    frame_acquire_failures_ = 0;
                    SDL_Delay(16);
                    return true;
                }
                if (++frame_acquire_failures_ >= 120)
                {
                    GEN_LOG_ERROR("[Engine] frame acquisition failed for 120 consecutive frames");
                    return false;
                }
                if (frame_acquire_failures_ == 1 || frame_acquire_failures_ % 30 == 0)
                    GEN_LOG_WARN("[Engine] device->beginFrame() failed; retrying (%u/120)", frame_acquire_failures_);
                SDL_Delay(8);
                return true;
            }
            frame_acquire_failures_ = 0;
        }
        if (!config_.headless && device_->swapchainWidth() > 0 && device_->swapchainHeight() > 0 &&
            (device_->swapchainWidth() != render_->width() || device_->swapchainHeight() != render_->height()))
        {
            render_->resize(device_->swapchainWidth(), device_->swapchainHeight());
        }
#if defined(GENESIS_MOBILE)
        const auto viewport = Platform::MobileViewport::fit(render_->width(), render_->height());
        render_->setLogicalViewportSize(viewport.width, viewport.height);
        input_.setTouchViewport(viewport.width, viewport.height);
#endif
        if (pending_scene_load_.pending && !simulationSuspended())
        {
            GS_PROFILE_SCOPE(SceneLoad);
            processPendingSceneLoad();
        }
        {
            GS_PROFILE_SCOPE(Update);
            updateSimulation(delta_time);
        }
        {
            GS_PROFILE_SCOPE(Render);
            graph_ray_sources_->releaseUnused();
            render_->renderFrame(*world_, simulation_delta_, !config_.headless);
            if (assets_ && assets_->memoryBudget().auto_evict && assets_->memoryBudget().gpu_texture_bytes > 0)
            {
                if (render_->scene().textures().gpuBytes() > assets_->memoryBudget().gpu_texture_bytes)
                    render_->enforceGpuTextureBudget(assets_->memoryBudget().gpu_texture_bytes, 2);
            }
        }
        {
            GS_PROFILE_SCOPE(Submit);
            device_->endFrame();
            if (device_->deviceLost())
            {
                GEN_LOG_ERROR("[Engine] rendering device was lost while submitting a frame");
                return false;
            }
        }

        if (sample_resolution && Profile::current)
            render_->sampleResolution(Profile::current->gpu);
        ++frame_count_;
        if (Profile::current) Profile::current->index = render_->stats().frame_index;
        GS_PLOT_F("Engine/tick interval ms", frame_ms_);
        GS_PLOT("Engine/fps", (double)fps_);
        if (config_.max_frames > 0 && frame_count_ >= config_.max_frames) return false;
        return true;
    }

    void Engine::run()
    {
        while (tick())
        {
        }
        GEN_LOG_INFO("[Engine] main loop finished after %llu frames", (unsigned long long)frame_count_);
    }

    void Engine::setSimulationSuspended(bool suspended)
    {
        if (!world_ || suspended == simulationSuspended()) return;
        const double now = timer_.seconds();
        if (!suspended) suspended_seconds_ += now - last_pause_change_;
        last_pause_change_ = now;
        simulation_delta_ = 0.0f;
        world_->setSimulationSuspended(suspended);
        if (suspended && multiplayer_.active()) multiplayer_.close();
        if (suspended && vision_) vision_->stop(*world_);
        if (hasAudio()) audio_server_->setSimulationSuspended(suspended);
    }

    double Engine::uptimeSeconds() const
    {
        if (config_.fixed_delta_time > 0.0f) return sim_time_;
        return (simulationSuspended() ? last_pause_change_ : timer_.seconds()) - suspended_seconds_;
    }

    float Engine::beginFrameDelta(double real_seconds)
    {
        frame_start_seconds_ += real_seconds;
        simulation_delta_ = 0.0f;
        return config_.fixed_delta_time > 0.0f ? config_.fixed_delta_time
                                               : (float)std::min<double>(real_seconds, config_.max_delta_time);
    }

    void Engine::updateSimulation(float frame_delta)
    {
        // UI can resume after the frame clock was sampled. Only count the
        // portion of that interval after resume, including on the next tick.
        if (!simulationSuspended())
        {
            simulation_delta_ = frame_delta;
            if (config_.fixed_delta_time <= 0.0f)
                simulation_delta_ = std::min(frame_delta, float(std::max(0.0, frame_start_seconds_ - last_pause_change_)));
            sim_time_ += simulation_delta_;
        }
        // Receive before scripts and transform propagation. Publish the completed
        // host frame after gameplay and physics, without touching offline worlds.
        if (multiplayer_.active()) multiplayer_.receive(*world_, simulation_delta_);
        world_->update(simulation_delta_);
        if (multiplayer_.active()) multiplayer_.send(*world_);
    }

    bool Engine::captureFrame(std::vector<uint8_t> &rgba_out, uint32_t &width, uint32_t &height)
    {
        if (!initialized_ || !render_) return false;
        const float delta_time = beginFrameDelta(timer_.tick());
        // Same order as tick(): UI frame, simulation systems, render.
        if (config_.enable_ui)
        {
            ui_.beginFrame(&input_, delta_time);
            if (ui_draw_callback_) ui_draw_callback_(*this);
            ui_.endFrame();
        }
        updateSimulation(delta_time);
        graph_ray_sources_->releaseUnused();
        return render_->renderAndCapture(*world_, simulation_delta_, rgba_out, width, height);
    }

    bool Engine::saveScreenshot(const std::string &path)
    {
        std::vector<uint8_t> rgba;
        uint32_t w = 0, h = 0;
        if (!captureFrame(rgba, w, h)) return false;
        std::string ext = ResourceIO::pathExtension(path);
        if (ext == "tga") return ResourceIO::writeImageTGA(path, w, h, rgba.data());
        return ResourceIO::writeImagePNG(path, w, h, rgba.data());
    }

    AssetPackagePtr Engine::loadAssetPackage(const std::string &path, std::string *error)
    {
        AssetPackagePtr package = std::make_shared<AssetPackage>();
        if (!package->loadFromFile(path, error)) return nullptr;

        std::string safe_name = package->name();
        for (char &c : safe_name)
            if (!(std::isalnum((unsigned char)c) || c == '-' || c == '_')) c = '_';
        const auto cache = ResourceIO::joinPath(config_.asset_dir, ".package_cache");
        std::string root;
        std::error_code ec;
        bool reuse = false;
        if (config_.isolate_package_cache)
        {
            // Claim a new directory atomically. No process may clear another player's
            // files while scripts, streamed textures or audio are still using them.
            std::filesystem::create_directories(cache, ec);
            for (int i = 0; !ec && i < 16; ++i)
            {
                const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
                const auto candidate = ResourceIO::joinPath(cache, ".session-" + std::to_string(stamp) + "-" + std::to_string(i));
                if (std::filesystem::create_directory(candidate, ec)) { root = candidate; break; }
            }
            if (root.empty())
            {
                if (error) *error = "Cannot reserve a private package directory in " + cache;
                return nullptr;
            }
        }
        else
        {
            root = ResourceIO::joinPath(cache, safe_name.empty() ? "unnamed" : safe_name);
#if defined(GENESIS_MOBILE)
            reuse = package->matchesExtraction(root);
#endif
            if (!reuse)
            {
                std::filesystem::remove_all(root, ec);
                if (ec)
                {
                    if (error) *error = "Cannot replace package cache: " + ec.message();
                    return nullptr;
                }
            }
        }
        if (!reuse && !package->extractAll(root, error))
        {
            if (config_.isolate_package_cache) std::filesystem::remove_all(root, ec);
            GEN_LOG_ERROR("[Package] extraction failed for %s", path.c_str());
            return nullptr;
        }
        unloadAssetPackage();
        active_package_ = package;
        package_cache_hit_ = reuse;
        package_root_ = root;
        GEN_LOG_INFO("[Package] '%s' ready at %s", package->name().c_str(), root.c_str());
        return package;
    }

    void Engine::unloadAssetPackage()
    {
        active_package_.reset();
        package_cache_hit_ = false;
        if (config_.isolate_package_cache && !package_root_.empty())
        {
            std::error_code ec;
            std::filesystem::remove_all(package_root_, ec);
        }
        package_root_.clear();
    }

    ECS::Entity Engine::spawnModel(const std::string &path, const Math::Vec3 &position, float scale,
                                   const std::string &name_override)
    {
        std::shared_ptr<ModelData> model = ResourceIO::loadModel(path);
        if (!model)
        {
            GEN_LOG_ERROR("[Engine] spawnModel failed for '%s'", path.c_str());
            return ECS::nullEntity();
        }
        return spawnModel(model, name_override.empty() ? ResourceIO::pathFilename(path) : name_override, position, scale);
    }

    ECS::Entity Engine::spawnModel(const std::shared_ptr<ModelData> &model, const std::string &name,
                                   const Math::Vec3 &position, float scale)
    {
        if (!model) return ECS::nullEntity();
        ECS::Entity entity = world_->createEntity(name.empty() ? model->name : name);

        ECS::TransformComponent transform;
        transform.position = position;
        transform.scale = Math::Vec3(scale);
        world_->addComponent<ECS::TransformComponent>(entity, transform);

        ECS::MeshComponent mesh;
        mesh.model = model;
        mesh.source_kind = model->source_path.empty() ? "" : "model";
        mesh.source_path = model->source_path;
        mesh.visible = true;
        mesh.pick_id = entity.id + 1;
        world_->addComponent<ECS::MeshComponent>(entity, mesh);

        std::vector<uint32_t> gpu_meshes = render_->scene().uploadModel(*model, name);
        Render::RenderSystem::EntityMeshBinding binding;
        binding.entity = entity;
        binding.mesh_indices = gpu_meshes;
        render_->bindEntityMeshes(binding);
        if (model->needsPose())
        {
            Animation::SkeletonSystem::initializeSkeleton(*world_, entity);
            animation_->setupModel(*world_, entity);
        }

        GEN_LOG_INFO("[Engine] spawned '%s' from %s (%zu meshes, %zu triangles)", name.c_str(), model->source_path.c_str(),
                     model->meshes.size(),
                     [&] { size_t t = 0; for (const auto &m : model->meshes) t += m.indices.size() / 3; return t; }());
        return entity;
    }

    void Engine::requestLoadScene(const std::string &scene_path, const std::string &asset_root, bool clear_world)
    {
        pending_scene_load_.pending = true;
        pending_scene_load_.path = scene_path;
        pending_scene_load_.asset_root = asset_root;
        pending_scene_load_.clear_world = clear_world;
    }

    void Engine::processPendingSceneLoad()
    {
        PendingSceneLoad req = std::move(pending_scene_load_);
        pending_scene_load_ = PendingSceneLoad{};
        last_scene_error_.clear();
        if (!initialized_ || !world_ || !render_ || req.path.empty())
        {
            last_scene_error_ = "invalid deferred scene load request";
            return;
        }

        const std::string root = !req.asset_root.empty()
                                     ? req.asset_root
                                     : (!package_root_.empty() ? package_root_ : config_.asset_dir);
        std::string resolved_path = req.path;
        if (!ResourceIO::fileExists(resolved_path) && !root.empty())
        {
            std::string candidate = ResourceIO::joinPath(root, req.path);
            if (ResourceIO::fileExists(candidate)) resolved_path = candidate;
        }
        if (!ResourceIO::fileExists(resolved_path))
        {
            last_scene_error_ = "scene file not found: " + req.path;
            GEN_LOG_ERROR("[Engine] deferred loadScene failed: %s", last_scene_error_.c_str());
            return;
        }

        // Preserve the running scene (including scripts) if preflight rejects the replacement.
        Scene::LoadResult res = Scene::loadFromFile(*this, resolved_path, root, [&] {
            if (!req.clear_world) return;
            world_->clear();
            // Components removed before the transition can still own script environments.
            if (script_) script_->onWorldCleared();
            if (js_) js_->onWorldCleared();
            if (game_ui_) game_ui_->clear();
            render_->clearCommandBuffers();
            render_->clearDebugLines();
        });
        if (!res.ok)
        {
            last_scene_error_ = res.error;
            GEN_LOG_ERROR("[Engine] deferred loadScene '%s' failed: %s", resolved_path.c_str(), res.error.c_str());
        }
        else
        {
            GEN_LOG_INFO("[Engine] deferred loadScene '%s' loaded (%zu entities, %zu scripts)",
                         resolved_path.c_str(), res.entities, res.scripts);
        }
    }

    std::vector<std::string> Engine::collectScriptErrors() const
    {
        std::vector<std::string> out;
        if (script_)
        {
            for (const std::string &e : script_->errors()) out.push_back("[lua] " + e);
        }
        if (js_)
        {
            for (const std::string &e : js_->errors()) out.push_back("[js] " + e);
        }
        return out;
    }

    void Engine::clearScriptErrors()
    {
        if (script_) script_->clearErrors();
        if (js_) js_->clearErrors();
    }

    void Engine::onAssetReimported(const Assets::AssetRecord &record)
    {
        if (!initialized_) return;

        // 1. Hot-reload GPU textures, materials, IBL & 2D sprite caches
        if (record.import_type == Assets::ImportResourceType::VideoStream)
        {
            // Reimport rewrites the poster under the same UID as the old one.
            if (!record.secondary_artifact.empty())
            {
                if (render_) render_->reloadImportedTexture(record.secondary_artifact);
                if (animation_) animation_->invalidateSpriteTexture(record.secondary_artifact);
            }
            if (animation_) animation_->invalidateVideo(record.source_path);
            return;
        }
        if (Assets::isImageImportType(record.import_type) || record.import_type == Assets::ImportResourceType::Ktx2)
        {
            if (record.import_type == Assets::ImportResourceType::SpriteSequence)
            {
                if (render_) render_->reloadImportedTexture(record.artifact_path);
                if (animation_) animation_->invalidateSpriteTexture(record.artifact_path);
            }
            if (render_) render_->reloadImportedTexture(record.source_path);
            if (animation_) animation_->invalidateSpriteTexture(record.source_path);
            return;
        }

        if (record.import_type == Assets::ImportResourceType::GaussianSplat)
        {
            if (render_) render_->invalidateGaussianCloud(record.source_path);
            return;
        }

        // 2. Hot-reload active ECS 3D model / skeletal character instances
        if (Assets::isModelImportType(record.import_type) && world_ && render_ && assets_)
        {
            std::vector<ECS::Entity> matching;
            world_->each<ECS::MeshComponent>([&](ECS::Entity e, ECS::MeshComponent &mc) {
                if (mc.model && !mc.model->source_path.empty() &&
                    ResourceIO::samePhysicalFile(mc.model->source_path, record.source_path))
                {
                    matching.push_back(e);
                }
            });

            if (!matching.empty())
            {
                std::shared_ptr<ModelData> fresh = assets_->loadImportedModel(record.source_path);
                if (fresh)
                {
                    for (ECS::Entity e : matching)
                    {
                        ECS::MeshComponent *mc = world_->getComponent<ECS::MeshComponent>(e);
                        if (!mc) continue;

                        std::string prev_clip;
                        bool was_playing = false;
                        if (animation_)
                        {
                            if (Animation::AnimationPlayer *pl = animation_->player(*world_, e))
                            {
                                was_playing = pl->isPlaying();
                                prev_clip = pl->currentClip();
                            }
                        }

                        std::vector<int32_t> prev_overrides;
                        if (const auto *old_bind = render_->binding(e))
                            prev_overrides = old_bind->material_overrides;

                        fresh->source_path = mc->model ? mc->model->source_path : record.source_path;
                        mc->model = fresh;

                        std::vector<uint32_t> gpu_meshes =
                            render_->scene().uploadModel(*fresh, world_->entityName(e));
                        Render::RenderSystem::EntityMeshBinding binding;
                        binding.entity = e;
                        binding.mesh_indices = std::move(gpu_meshes);
                        binding.material_overrides = std::move(prev_overrides);
                        render_->bindEntityMeshes(binding);

                        world_->removeComponent<ECS::AnimationPlayerComponent>(e);
                        world_->removeComponent<ECS::SkeletonComponent>(e);
                        if (fresh->needsPose())
                        {
                            Animation::SkeletonSystem::initializeSkeleton(*world_, e);
                            if (animation_)
                            {
                                animation_->setupModel(*world_, e);
                                if (was_playing && !fresh->animations.empty())
                                {
                                    if (Animation::AnimationPlayer *pl = animation_->player(*world_, e))
                                    {
                                        if (!prev_clip.empty() && pl->library() && pl->library()->contains(prev_clip))
                                            pl->play(prev_clip);
                                        else
                                            pl->play(fresh->animations[0]->name);
                                    }
                                }
                            }
                        }
                    }
                }
            }
            return;
        }

        // 3. Hot-invalidate AudioServer stream cache
        if (record.import_type == Assets::ImportResourceType::AudioStream)
        {
            if (hasAudio()) audio_server_->invalidateStream(record.source_path);
            return;
        }

        // 4. Hot-reload global SDF font when matching active font or `apply_to_renderer` is enabled
        if (record.import_type == Assets::ImportResourceType::FontSDF && render_)
        {
            const bool apply_flag = record.params.value("apply_to_renderer", false);
            const bool is_current_font = render_->font() &&
                                         ResourceIO::samePhysicalFile(render_->font()->path(), record.source_path);
            if (apply_flag || is_current_font)
            {
                const uint32_t atlas_sz = (uint32_t)record.params.value("atlas_size", 1024);
                const float glyph_px = (float)record.params.value("glyph_pixels", 56.0);
                render_->reloadFont(record.source_path, atlas_sz, glyph_px);
            }
        }
    }

} // namespace Genesis
