/*
 * Genesis Render - Audio Reactive Studio & DAW Workbench implementation
 */
#include "audio_fx_studio.hpp"

#include "foundation_layer/genesis_log.hpp"
#include "particles/particle_system.hpp"
#include "reflection/engine_bindings.hpp"
#include "renderer/render_system.hpp"
#include "resource/procedural_mesh.hpp"
#include "resource/resource_types.hpp"

#include "imgui.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>

namespace Demo
{
    using namespace Genesis;

    namespace
    {
        Math::Color hsvColor(float h, float s, float v, float a = 1.0f)
        {
            h = h - std::floor(h);
            const float i_f = std::floor(h * 6.0f);
            const int i = static_cast<int>(i_f) % 6;
            const float f = h * 6.0f - i_f;
            const float p = v * (1.0f - s);
            const float q = v * (1.0f - f * s);
            const float t = v * (1.0f - (1.0f - f) * s);
            switch (i)
            {
            case 0: return Math::Color(v, t, p, a);
            case 1: return Math::Color(q, v, p, a);
            case 2: return Math::Color(p, v, t, a);
            case 3: return Math::Color(p, q, v, a);
            case 4: return Math::Color(t, p, v, a);
            default: return Math::Color(v, p, q, a);
            }
        }

        bool hasAudioExtension(const std::string &path)
        {
            const auto dot = path.find_last_of('.');
            if (dot == std::string::npos) return false;
            std::string ext = path.substr(dot);
            for (char &c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return ext == ".mp3" || ext == ".wav";
        }

        std::string shortFileName(const std::string &path)
        {
            const auto slash = path.find_last_of("/\\");
            return (slash == std::string::npos) ? path : path.substr(slash + 1);
        }

        void sectionHeader(const char *label)
        {
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::TextColored(ImVec4(0.55f, 0.86f, 1.0f, 1.0f), "%s", label);
        }

        ECS::Entity spawnStageMesh(ECS::World &world,
                                   const std::string &name,
                                   const Reflect::MeshAssetPtr &mesh,
                                   const Render::MaterialPtr &mat,
                                   const Math::Vec3 &pos,
                                   const Math::Vec3 &scale = Math::Vec3(1.0f),
                                   bool cast_shadow = false)
        {
            ECS::Entity e = world.createEntity(name);
            auto &tr = world.addComponent<ECS::TransformComponent>(e);
            tr.setPosition(pos);
            tr.setScale(scale);

            if (mesh)
            {
                Reflect::attachMesh(e, mesh, mat);
                if (auto *mc = world.getComponent<ECS::MeshComponent>(e))
                {
                    mc->cast_shadow = cast_shadow;
                    mc->receive_shadow = true;
                }
            }
            return e;
        }
    } // namespace

    AudioFXStudio::AudioFXStudio()
    {
        track_presets_ = {
            {"Neon Pulse (120 BPM Synthwave MP3)", "audio/neon_pulse.mp3", Audio::AudioWaveform::Sine, 440.0f},
            {"Crystal Drift (Ambient Pad MP3)", "audio/crystal_drift.mp3", Audio::AudioWaveform::Sine, 440.0f},
            {"Deep Bass Reactor (Sub-Groove MP3)", "audio/deep_bass.mp3", Audio::AudioWaveform::Sine, 110.0f},
            {"Spatial Chime Motif (MP3)", "audio/spatial_chime.mp3", Audio::AudioWaveform::Sine, 880.0f},
            {"UI Confirmation Blip (WAV)", "audio/ui_blip.wav", Audio::AudioWaveform::Sine, 660.0f},
            {"Procedural Harmonic SynthChord", "", Audio::AudioWaveform::SynthChord, 220.0f},
            {"Procedural Sawtooth Lead (110 Hz)", "", Audio::AudioWaveform::Saw, 110.0f},
        };
    }

    AudioFXStudio::~AudioFXStudio() = default;

    bool AudioFXStudio::activate(Engine &engine, const std::string &asset_dir, const AudioLaunchOptions &launch)
    {
        deactivate(engine);

        asset_dir_ = asset_dir;
        stage_time_ = 0.0;
        visual_beat_inited_ = false;
        last_visual_beat_seq_ = 0;
        shockwaves_.clear();
        spectrum_view_bus_ = "Master";

        // Load clean studio default bus layout
        if (engine.hasAudio())
        {
            engine.audio().stopAll();
            const std::string default_layout = ResourceIO::joinPath(asset_dir_, "audio/default_bus_layout.json");
            if (ResourceIO::fileExists(default_layout))
            {
                engine.audio().loadBusLayoutFile(default_layout);
            }
            else
            {
                engine.audio().resetDefaultBusLayout();
            }
            selected_bus_idx_ = std::max(0, engine.audio().getBusIndex("Music"));
        }

        const std::string default_audio_dir = ResourceIO::joinPath(asset_dir_, "audio");
        std::snprintf(browse_dir_buf_, sizeof(browse_dir_buf_), "%s", default_audio_dir.c_str());
        std::snprintf(layout_file_path_, sizeof(layout_file_path_), "%s",
                      ResourceIO::joinPath(asset_dir_, "audio/default_bus_layout.json").c_str());
        refreshDirectoryAudioFiles(default_audio_dir);

        overlay_cb_ = std::make_shared<Render::CommandBuffer>("AudioFXStudioOverlay");

        buildStageGeometry(engine);
        buildAudioPlayersAndParticles(engine, launch);

        active_ = true;
        status_message_ = "Audio Reactive Studio ready - drag & drop any .mp3/.wav into the window!";
        GEN_LOG_INFO("[AudioFX] studio activated (driver=%s, %u Hz, %d buses)",
                     engine.hasAudio() ? engine.audio().driverName().c_str() : "none",
                     engine.hasAudio() ? engine.audio().sampleRate() : 0u,
                     engine.hasAudio() ? engine.audio().busCount() : 0);
        return true;
    }

    void AudioFXStudio::deactivate(Engine &engine)
    {
        if (overlay_cb_) overlay_cb_->clear();
        overlay_cb_.reset();
        if (active_)
        {
            engine.render().settings().show_skybox = true;
        }

        if (engine.hasAudio())
        {
            engine.audio().stopAll();
            engine.audio().setPlaybackSpeedScale(1.0f);
            const std::string default_layout = ResourceIO::joinPath(asset_dir_, "audio/default_bus_layout.json");
            if (!asset_dir_.empty() && ResourceIO::fileExists(default_layout))
            {
                engine.audio().loadBusLayoutFile(default_layout);
            }
            else
            {
                engine.audio().resetDefaultBusLayout();
            }
        }

        core_mat_.reset();
        gyro_a_mat_.reset();
        gyro_b_mat_.reset();
        for (auto &m : bar_materials_) m.reset();
        bar_entities_.fill(ECS::nullEntity());
        cap_entities_.fill(ECS::nullEntity());

        main_player_entity_ = ECS::nullEntity();
        player_2d_entity_ = ECS::nullEntity();
        orbit_a_entity_ = ECS::nullEntity();
        orbit_b_entity_ = ECS::nullEntity();
        reactor_core_ = gyro_ring_a_ = gyro_ring_b_ = ECS::nullEntity();
        fountain_particles_ = ring_particles_ = swirl_particles_ = star_particles_ = ECS::nullEntity();
        ui_blip_stream_.reset();
        shockwaves_.clear();
        active_ = false;
    }

    void AudioFXStudio::buildStageGeometry(Engine &engine)
    {
        ECS::World &world = engine.world();
        Render::RenderScene &rscene = engine.render().scene();
        Render::RenderSettings &rset = engine.render().settings();

        // Rich dark sci-fi stage lighting so emissive bars & additive particles pop vividly
        rset.show_skybox = false;
        rset.use_ibl = true;
        rset.exposure = 1.12f;
        rset.ambient_intensity = 0.42f;
        rset.ambient_color = Math::Color(0.03f, 0.045f, 0.095f, 1.0f);
        rset.env_intensity = 0.42f;
        rset.vignette = 0.25f;

        ECS::Entity env_e = world.findEntity("Environment");
        if (world.isAlive(env_e))
        {
            if (auto *env = world.getComponent<ECS::EnvironmentComponent>(env_e))
            {
                env->show_skybox = false;
                env->env_intensity = 0.42f;
            }
        }
        ECS::Entity sun_e = world.findEntity("Sun");
        if (world.isAlive(sun_e))
        {
            if (auto *tr = world.getComponent<ECS::TransformComponent>(sun_e))
            {
                tr->setEulerDegrees(-52.0f, 32.0f, 0.0f);
            }
            if (auto *lc = world.getComponent<ECS::LightComponent>(sun_e))
            {
                lc->intensity = 1.65f;
                lc->color = Math::Color(0.62f, 0.78f, 1.0f);
            }
        }

        // Position camera slightly angled so stage sits prominently on left/center while DAW UI docks right
        ECS::Entity cam_e = world.findEntity("MainCamera");
        if (world.isAlive(cam_e))
        {
            if (auto *cam = world.getComponent<ECS::CameraComponent>(cam_e))
            {
                cam->clear_color = Math::Color(0.016f, 0.020f, 0.045f, 1.0f);
                cam->fov_degrees = 52.0f;
            }
            if (auto *ctrl = world.getComponent<ECS::CameraControllerComponent>(cam_e))
            {
                const float x_offset = engine.config().enable_ui ? 1.75f : 0.0f;
                ctrl->orbit_target = Math::Vec3(x_offset, 1.15f, 0.0f);
                ctrl->orbit_distance = 11.2f;
                ctrl->orbit_yaw_degrees = 16.0f;
                ctrl->orbit_pitch_degrees = 24.0f;
            }
            // Attach explicit 3D AudioListener with Doppler velocity tracking to MainCamera
            if (!world.hasComponent<ECS::AudioListener3DComponent>(cam_e))
            {
                ECS::AudioListener3DComponent listener;
                listener.current = true;
                listener.doppler_tracking = Audio::DopplerTracking::IdleStep;
                world.addComponent<ECS::AudioListener3DComponent>(cam_e, listener);
            }
        }

        // Accent point lights (cyan & magenta stage wash)
        {
            ECS::Entity key_l = world.createEntity("StageCyanLight");
            auto &tr = world.addComponent<ECS::TransformComponent>(key_l);
            tr.setPosition(Math::Vec3(-4.5f, 4.8f, 3.8f));
            ECS::LightComponent lc;
            lc.type = ECS::LightType::Point;
            lc.color = Math::Color(0.18f, 0.82f, 1.0f);
            lc.intensity = 18.0f;
            lc.range = 18.0f;
            world.addComponent<ECS::LightComponent>(key_l, lc);

            ECS::Entity rim_l = world.createEntity("StageMagentaLight");
            auto &tr2 = world.addComponent<ECS::TransformComponent>(rim_l);
            tr2.setPosition(Math::Vec3(4.5f, 4.2f, -3.5f));
            ECS::LightComponent lc2;
            lc2.type = ECS::LightType::Point;
            lc2.color = Math::Color(1.0f, 0.25f, 0.78f);
            lc2.intensity = 15.0f;
            lc2.range = 18.0f;
            world.addComponent<ECS::LightComponent>(rim_l, lc2);
        }

        Reflect::MeshAssetPtr box_mesh = Reflect::createMeshAsset("box", 1.0f, 1);
        Reflect::MeshAssetPtr sphere_mesh = Reflect::createMeshAsset("sphere", 1.0f, 32);
        Reflect::MeshAssetPtr torus_mesh = Reflect::createMeshAsset("torus", 1.0f, 48);

        // Dark brushed-metallic resonator deck + glowing inner rim
        Render::MaterialPtr deck_mat = rscene.createMaterial("AudioStageDeck");
        deck_mat->base_color = Math::Color(0.035f, 0.045f, 0.078f, 1.0f);
        deck_mat->metallic = 0.88f;
        deck_mat->roughness = 0.18f;
        rscene.addMaterial(deck_mat);
        spawnStageMesh(world, "StageDeck", box_mesh, deck_mat,
                       Math::Vec3(0.0f, -0.15f, 0.0f), Math::Vec3(13.5f, 0.24f, 13.5f));

        Render::MaterialPtr pedestal_mat = rscene.createMaterial("AudioPedestalRing");
        pedestal_mat->base_color = Math::Color(0.10f, 0.65f, 0.95f, 1.0f);
        pedestal_mat->metallic = 0.90f;
        pedestal_mat->roughness = 0.16f;
        pedestal_mat->emissive = Math::Color(0.06f, 0.45f, 0.82f, 1.0f);
        pedestal_mat->emissive_strength = 1.6f;
        rscene.addMaterial(pedestal_mat);
        spawnStageMesh(world, "StageOuterHalo", torus_mesh, pedestal_mat,
                       Math::Vec3(0.0f, 0.02f, 0.0f), Math::Vec3(8.4f, 0.14f, 8.4f));

        // Central Sonic Reactor Core + dual counter-rotating gyroscopic torus rings
        core_mat_ = rscene.createMaterial("ReactorCoreMat");
        core_mat_->base_color = Math::Color(0.18f, 0.88f, 1.0f, 1.0f);
        core_mat_->metallic = 0.35f;
        core_mat_->roughness = 0.12f;
        core_mat_->emissive = Math::Color(0.12f, 0.72f, 1.0f, 1.0f);
        core_mat_->emissive_strength = 3.2f;
        rscene.addMaterial(core_mat_);
        reactor_core_ = spawnStageMesh(world, "SonicReactorCore", sphere_mesh, core_mat_,
                                       Math::Vec3(0.0f, 1.45f, 0.0f), Math::Vec3(0.95f));

        gyro_a_mat_ = rscene.createMaterial("GyroRingAMat");
        gyro_a_mat_->base_color = Math::Color(0.20f, 0.95f, 0.85f, 1.0f);
        gyro_a_mat_->metallic = 0.8f;
        gyro_a_mat_->roughness = 0.2f;
        gyro_a_mat_->emissive = Math::Color(0.10f, 0.85f, 0.95f, 1.0f);
        gyro_a_mat_->emissive_strength = 2.4f;
        rscene.addMaterial(gyro_a_mat_);
        gyro_ring_a_ = spawnStageMesh(world, "GyroRingA", torus_mesh, gyro_a_mat_,
                                      Math::Vec3(0.0f, 1.45f, 0.0f), Math::Vec3(1.65f, 0.35f, 1.65f));

        gyro_b_mat_ = rscene.createMaterial("GyroRingBMat");
        gyro_b_mat_->base_color = Math::Color(1.0f, 0.32f, 0.82f, 1.0f);
        gyro_b_mat_->metallic = 0.8f;
        gyro_b_mat_->roughness = 0.2f;
        gyro_b_mat_->emissive = Math::Color(1.0f, 0.24f, 0.72f, 1.0f);
        gyro_b_mat_->emissive_strength = 2.2f;
        rscene.addMaterial(gyro_b_mat_);
        gyro_ring_b_ = spawnStageMesh(world, "GyroRingB", torus_mesh, gyro_b_mat_,
                                      Math::Vec3(0.0f, 1.45f, 0.0f), Math::Vec3(2.15f, 0.30f, 2.15f));

        // 32-Bar Radial 3D Spectrum Ring + floating Peak-Hold Crystal Caps
        Render::MaterialPtr cap_mat = rscene.createMaterial("SpectrumPeakCapMat");
        cap_mat->base_color = Math::Color(1.0f, 0.96f, 0.88f, 1.0f);
        cap_mat->metallic = 0.2f;
        cap_mat->roughness = 0.1f;
        cap_mat->emissive = Math::Color(1.0f, 0.92f, 0.78f, 1.0f);
        cap_mat->emissive_strength = 3.6f;
        rscene.addMaterial(cap_mat);

        constexpr float kRingRadius = 3.72f;
        for (uint32_t i = 0; i < Audio::kSpectrumBandCount; ++i)
        {
            const float t = static_cast<float>(i) / static_cast<float>(Audio::kSpectrumBandCount);
            // Arrange low-frequency bars prominently toward front (+Z) wrapping symmetrically around the circle
            const float angle = t * Math::TWO_PI;
            const float x = std::sin(angle) * kRingRadius;
            const float z = std::cos(angle) * kRingRadius;

            const float hue = 0.53f + t * 0.42f; // Cyan -> Blue -> Violet -> Magenta -> Amber
            const Math::Color col = hsvColor(hue, 0.82f, 1.0f);

            Render::MaterialPtr bmat = rscene.createMaterial("SpectrumBarMat_" + std::to_string(i));
            bmat->base_color = col;
            bmat->metallic = 0.55f;
            bmat->roughness = 0.22f;
            bmat->emissive = col;
            bmat->emissive_strength = 1.6f;
            rscene.addMaterial(bmat);
            bar_materials_[i] = bmat;

            ECS::Entity bar = spawnStageMesh(world, "SpectrumBar_" + std::to_string(i), box_mesh, bmat,
                                             Math::Vec3(x, 0.25f, z), Math::Vec3(0.30f, 0.50f, 0.30f));
            if (auto *tr = world.getComponent<ECS::TransformComponent>(bar))
            {
                tr->setEulerDegrees(0.0f, Math::toDegrees(angle), 0.0f);
            }
            bar_entities_[i] = bar;

            ECS::Entity cap = spawnStageMesh(world, "SpectrumCap_" + std::to_string(i), box_mesh, cap_mat,
                                             Math::Vec3(x, 0.62f, z), Math::Vec3(0.32f, 0.07f, 0.32f));
            if (auto *tr = world.getComponent<ECS::TransformComponent>(cap))
            {
                tr->setEulerDegrees(0.0f, Math::toDegrees(angle), 0.0f);
            }
            cap_entities_[i] = cap;
        }
    }

    void AudioFXStudio::buildAudioPlayersAndParticles(Engine &engine, const AudioLaunchOptions &launch)
    {
        ECS::World &world = engine.world();
        Render::RenderScene &rscene = engine.render().scene();

        // Preload UI 2D blip stream
        const std::string blip_path = ResourceIO::joinPath(asset_dir_, "audio/ui_blip.wav");
        if (engine.hasAudio() && ResourceIO::fileExists(blip_path))
        {
            ui_blip_stream_ = engine.audio().loadStream(blip_path);
        }

        // 1. Main Global Music Player (routed to "Music" bus)
        main_player_entity_ = world.createEntity("MainMusicPlayer");
        world.addComponent<ECS::TransformComponent>(main_player_entity_);
        {
            ECS::AudioStreamPlayerComponent mp;
            mp.bus = "Music";
            mp.volume_db = 0.0f;
            mp.pitch_scale = 1.0f;
            mp.loop = true;
            mp.autoplay = true;
            mp.playing = true;
            world.addComponent<ECS::AudioStreamPlayerComponent>(main_player_entity_, mp);
        }

        if (!launch.initial_audio_path.empty() && ResourceIO::fileExists(launch.initial_audio_path))
        {
            loadTrackFromFile(engine, launch.initial_audio_path);
        }
        else
        {
            selectTrackPreset(engine, launch.preset_index);
        }

        // 2. 2D Spatial Player Entity (routed to "UI" bus, interactive via 2D pad)
        player_2d_entity_ = world.createEntity("Spatial2DPadPlayer");
        {
            auto &tr = world.addComponent<ECS::TransformComponent>(player_2d_entity_);
            tr.setPosition(Math::Vec3(pad_2d_pos_.x, pad_2d_pos_.y, 0.0f));
            ECS::AudioStreamPlayer2DComponent p2d;
            p2d.bus = "UI";
            p2d.stream = ui_blip_stream_;
            p2d.volume_db = -1.0f;
            p2d.max_distance = 750.0f;
            p2d.loop = false;
            p2d.playing = false;
            world.addComponent<ECS::AudioStreamPlayer2DComponent>(player_2d_entity_, p2d);
        }

        // 3. Two Orbiting 3D Spatial + Doppler Point Sources with trailing 3D particles!
        Reflect::MeshAssetPtr sphere_mesh = Reflect::createMeshAsset("sphere", 1.0f, 24);

        // Orbit A: Spatial Chime MP3 on "Ambient" bus
        {
            Render::MaterialPtr mat_a = rscene.createMaterial("OrbitSourceAMat");
            mat_a->base_color = Math::Color(0.25f, 1.0f, 0.72f, 1.0f);
            mat_a->emissive = Math::Color(0.18f, 0.95f, 0.65f, 1.0f);
            mat_a->emissive_strength = 3.8f;
            rscene.addMaterial(mat_a);

            orbit_a_entity_ = spawnStageMesh(world, "OrbitChime3D_A", sphere_mesh, mat_a,
                                             Math::Vec3(orbit_radius_a_, 1.65f, 0.0f), Math::Vec3(0.36f));

            ECS::AudioStreamPlayer3DComponent p3d;
            p3d.stream_path = ResourceIO::joinPath(asset_dir_, "audio/spatial_chime.mp3");
            p3d.bus = "Ambient";
            p3d.volume_db = -2.5f;
            p3d.unit_size = 4.8f;
            p3d.max_db = 2.0f;
            p3d.doppler_tracking = Audio::DopplerTracking::IdleStep;
            p3d.doppler_scale = 1.0f;
            p3d.emission_angle_enabled = true;
            p3d.emission_angle_degrees = 65.0f;
            p3d.autoplay = true;
            p3d.loop = true;
            p3d.playing = true;
            world.addComponent<ECS::AudioStreamPlayer3DComponent>(orbit_a_entity_, p3d);

            // World-space glowing emerald comet tail
            ECS::ParticleEmitterComponent tail;
            Particles::applyPreset(tail, Particles::ParticlePreset::Magic);
            tail.capacity = 380;
            tail.emission_rate = 55.0f;
            tail.lifetime_min = 0.55f;
            tail.lifetime_max = 1.05f;
            tail.speed_min = 0.15f;
            tail.speed_max = 0.55f;
            tail.base_size = 0.12f;
            tail.local_coords = false;
            tail.blend_mode = ECS::BlendMode::Additive;
            tail.additive = true;
            tail.color_gradient = {
                {0.0f, Math::Color(0.30f, 1.0f, 0.78f, 0.95f)},
                {0.6f, Math::Color(0.10f, 0.72f, 1.0f, 0.55f)},
                {1.0f, Math::Color(0.05f, 0.30f, 0.90f, 0.0f)},
            };
            world.addComponent<ECS::ParticleEmitterComponent>(orbit_a_entity_, std::move(tail));
        }

        // Orbit B: Harmonic Beacon on "SFX" bus
        {
            Render::MaterialPtr mat_b = rscene.createMaterial("OrbitSourceBMat");
            mat_b->base_color = Math::Color(1.0f, 0.62f, 0.22f, 1.0f);
            mat_b->emissive = Math::Color(1.0f, 0.52f, 0.15f, 1.0f);
            mat_b->emissive_strength = 3.8f;
            rscene.addMaterial(mat_b);

            orbit_b_entity_ = spawnStageMesh(world, "OrbitBeacon3D_B", sphere_mesh, mat_b,
                                             Math::Vec3(-orbit_radius_b_, 2.15f, 0.0f), Math::Vec3(0.32f));

            ECS::AudioStreamPlayer3DComponent p3d;
            p3d.stream = std::make_shared<Audio::AudioStreamGenerator>(
                Audio::AudioWaveform::SynthChord, 329.63f, 0.20f, 0.0, Audio::kDefaultSampleRate);
            p3d.bus = "SFX";
            p3d.volume_db = -7.5f;
            p3d.unit_size = 4.2f;
            p3d.max_db = 1.5f;
            p3d.doppler_tracking = Audio::DopplerTracking::IdleStep;
            p3d.doppler_scale = 1.15f;
            p3d.autoplay = true;
            p3d.loop = true;
            p3d.playing = true;
            world.addComponent<ECS::AudioStreamPlayer3DComponent>(orbit_b_entity_, p3d);

            ECS::ParticleEmitterComponent tail;
            Particles::applyPreset(tail, Particles::ParticlePreset::Sparks);
            tail.capacity = 340;
            tail.emission_rate = 48.0f;
            tail.lifetime_min = 0.45f;
            tail.lifetime_max = 0.90f;
            tail.speed_min = 0.20f;
            tail.speed_max = 0.65f;
            tail.gravity = Math::Vec3(0.0f, -0.4f, 0.0f);
            tail.base_size = 0.11f;
            tail.local_coords = false;
            tail.blend_mode = ECS::BlendMode::Additive;
            tail.additive = true;
            tail.color_gradient = {
                {0.0f, Math::Color(1.0f, 0.82f, 0.30f, 0.95f)},
                {0.55f, Math::Color(1.0f, 0.38f, 0.18f, 0.55f)},
                {1.0f, Math::Color(0.85f, 0.12f, 0.45f, 0.0f)},
            };
            world.addComponent<ECS::ParticleEmitterComponent>(orbit_b_entity_, std::move(tail));
        }

        //======================================================================
        // 4 Main Audio-Synchronized Stage Particle Systems
        //======================================================================

        // [Particle 1] Bass Plasma Fountain (central vertical plasma plume + beat bursts)
        fountain_particles_ = world.createEntity("BassPlasmaFountain");
        {
            auto &tr = world.addComponent<ECS::TransformComponent>(fountain_particles_);
            tr.setPosition(Math::Vec3(0.0f, 1.45f, 0.0f));

            ECS::ParticleEmitterComponent pe;
            Particles::applyPreset(pe, Particles::ParticlePreset::Fountain);
            pe.capacity = 1400;
            pe.shape = ECS::EmissionShape::Cone;
            pe.shape_radius = 0.42f;
            pe.shape_angle = 26.0f;
            pe.direction = Math::Vec3(0.0f, 1.0f, 0.0f);
            pe.gravity = Math::Vec3(0.0f, -3.6f, 0.0f);
            pe.damping = 0.45f;
            pe.lifetime_min = 0.95f;
            pe.lifetime_max = 1.75f;
            pe.base_size = 0.13f;
            pe.blend_mode = ECS::BlendMode::Additive;
            pe.additive = true;
            pe.prewarm = 0.35f;
            pe.color_gradient = {
                {0.0f, Math::Color(0.25f, 0.92f, 1.0f, 0.98f)},
                {0.45f, Math::Color(0.32f, 0.55f, 1.0f, 0.78f)},
                {0.80f, Math::Color(0.85f, 0.25f, 1.0f, 0.42f)},
                {1.0f, Math::Color(1.0f, 0.20f, 0.65f, 0.0f)},
            };
            pe.size_curve = {{0.0f, 0.7f}, {0.3f, 1.25f}, {1.0f, 0.15f}};
            world.addComponent<ECS::ParticleEmitterComponent>(fountain_particles_, std::move(pe));

            ECS::AudioReactiveComponent ar;
            ar.bus = "Master";
            ar.band = Audio::ReactiveBand::Bass;
            ar.gain = 1.25f;
            ar.smoothing = 0.20f;
            ar.base_emission_rate = 14.0f;
            ar.reactive_emission_rate = 260.0f;
            ar.base_speed_min = 2.2f;
            ar.base_speed_max = 3.8f;
            ar.reactive_speed_boost = 6.2f;
            ar.base_particle_size = 0.10f;
            ar.reactive_size_boost = 0.13f;
            ar.base_turbulence = 0.55f;
            ar.reactive_turbulence_boost = 2.0f;
            ar.modulate_color = true;
            ar.idle_color = Math::Color(0.18f, 0.85f, 1.0f, 0.95f);
            ar.peak_color = Math::Color(1.0f, 0.88f, 0.35f, 1.0f);
            ar.burst_on_beat = true;
            ar.beat_burst_count = 54;
            ar.min_beat_energy = 0.08f;
            world.addComponent<ECS::AudioReactiveComponent>(fountain_particles_, ar);
        }

        // [Particle 2] Beat Shockwave Ring (radial outward Sub-Bass shockwave burst ring)
        ring_particles_ = world.createEntity("BeatShockwaveRing");
        {
            auto &tr = world.addComponent<ECS::TransformComponent>(ring_particles_);
            tr.setPosition(Math::Vec3(0.0f, 0.14f, 0.0f));

            ECS::ParticleEmitterComponent pe;
            pe.texture = "builtin:soft";
            pe.capacity = 1100;
            pe.shape = ECS::EmissionShape::Ring;
            pe.shape_radius = 2.85f;
            pe.direction = Math::Vec3(0.0f, 0.32f, 0.0f);
            pe.spread = 155.0f;
            pe.gravity = Math::Vec3(0.0f, 0.35f, 0.0f);
            pe.damping = 1.15f;
            pe.lifetime_min = 0.70f;
            pe.lifetime_max = 1.35f;
            pe.base_size = 0.12f;
            pe.blend_mode = ECS::BlendMode::Additive;
            pe.additive = true;
            pe.color_gradient = {
                {0.0f, Math::Color(1.0f, 0.35f, 0.82f, 0.95f)},
                {0.5f, Math::Color(1.0f, 0.62f, 0.22f, 0.65f)},
                {1.0f, Math::Color(0.55f, 0.12f, 0.85f, 0.0f)},
            };
            pe.size_curve = {{0.0f, 0.85f}, {0.4f, 1.3f}, {1.0f, 0.1f}};
            world.addComponent<ECS::ParticleEmitterComponent>(ring_particles_, std::move(pe));

            ECS::AudioReactiveComponent ar;
            ar.bus = "Master";
            ar.band = Audio::ReactiveBand::SubBass;
            ar.gain = 1.30f;
            ar.smoothing = 0.18f;
            ar.base_emission_rate = 8.0f;
            ar.reactive_emission_rate = 175.0f;
            ar.base_speed_min = 0.8f;
            ar.base_speed_max = 1.8f;
            ar.reactive_speed_boost = 4.6f;
            ar.base_particle_size = 0.09f;
            ar.reactive_size_boost = 0.12f;
            ar.base_turbulence = 0.8f;
            ar.reactive_turbulence_boost = 2.6f;
            ar.burst_on_beat = true;
            ar.beat_burst_count = 72;
            ar.min_beat_energy = 0.08f;
            world.addComponent<ECS::AudioReactiveComponent>(ring_particles_, ar);
        }

        // [Particle 3] Mid-Band Harmonic Vortex Nebula
        swirl_particles_ = world.createEntity("MidSwirlNebula");
        {
            auto &tr = world.addComponent<ECS::TransformComponent>(swirl_particles_);
            tr.setPosition(Math::Vec3(0.0f, 1.55f, 0.0f));

            ECS::ParticleEmitterComponent pe;
            Particles::applyPreset(pe, Particles::ParticlePreset::Magic);
            pe.capacity = 900;
            pe.shape = ECS::EmissionShape::Ring;
            pe.shape_radius = 3.55f;
            pe.lifetime_min = 1.2f;
            pe.lifetime_max = 2.3f;
            pe.gravity = Math::Vec3(0.0f, 0.45f, 0.0f);
            pe.turbulence_frequency = 1.8f;
            pe.blend_mode = ECS::BlendMode::Additive;
            pe.additive = true;
            pe.color_gradient = {
                {0.0f, Math::Color(0.38f, 0.58f, 1.0f, 0.90f)},
                {0.5f, Math::Color(0.22f, 0.95f, 0.82f, 0.65f)},
                {1.0f, Math::Color(0.15f, 0.25f, 0.95f, 0.0f)},
            };
            world.addComponent<ECS::ParticleEmitterComponent>(swirl_particles_, std::move(pe));

            ECS::AudioReactiveComponent ar;
            ar.bus = "Master";
            ar.band = Audio::ReactiveBand::Mid;
            ar.gain = 1.2f;
            ar.smoothing = 0.28f;
            ar.base_emission_rate = 10.0f;
            ar.reactive_emission_rate = 155.0f;
            ar.base_speed_min = 0.45f;
            ar.base_speed_max = 1.25f;
            ar.reactive_speed_boost = 2.8f;
            ar.base_particle_size = 0.08f;
            ar.reactive_size_boost = 0.09f;
            ar.base_turbulence = 1.2f;
            ar.reactive_turbulence_boost = 3.5f;
            ar.burst_on_beat = false;
            world.addComponent<ECS::AudioReactiveComponent>(swirl_particles_, ar);
        }

        // [Particle 4] Treble Shimmer Canopy
        star_particles_ = world.createEntity("TrebleStarlight");
        {
            auto &tr = world.addComponent<ECS::TransformComponent>(star_particles_);
            tr.setPosition(Math::Vec3(0.0f, 3.65f, 0.0f));

            ECS::ParticleEmitterComponent pe;
            pe.texture = "builtin:soft";
            pe.capacity = 700;
            pe.shape = ECS::EmissionShape::Box;
            pe.shape_extents = Math::Vec3(3.8f, 0.45f, 3.8f);
            pe.direction = Math::Vec3(0.0f, -1.0f, 0.0f);
            pe.spread = 65.0f;
            pe.gravity = Math::Vec3(0.0f, -0.55f, 0.0f);
            pe.lifetime_min = 0.65f;
            pe.lifetime_max = 1.40f;
            pe.blend_mode = ECS::BlendMode::Additive;
            pe.additive = true;
            pe.color_gradient = {
                {0.0f, Math::Color(0.92f, 0.98f, 1.0f, 0.95f)},
                {0.5f, Math::Color(0.45f, 0.88f, 1.0f, 0.65f)},
                {1.0f, Math::Color(0.85f, 0.45f, 1.0f, 0.0f)},
            };
            pe.size_curve = {{0.0f, 0.5f}, {0.25f, 1.2f}, {1.0f, 0.0f}};
            world.addComponent<ECS::ParticleEmitterComponent>(star_particles_, std::move(pe));

            ECS::AudioReactiveComponent ar;
            ar.bus = "Master";
            ar.band = Audio::ReactiveBand::Treble;
            ar.gain = 1.35f;
            ar.smoothing = 0.22f;
            ar.base_emission_rate = 6.0f;
            ar.reactive_emission_rate = 165.0f;
            ar.base_speed_min = 0.35f;
            ar.base_speed_max = 1.15f;
            ar.reactive_speed_boost = 2.6f;
            ar.base_particle_size = 0.06f;
            ar.reactive_size_boost = 0.08f;
            ar.base_turbulence = 0.7f;
            ar.reactive_turbulence_boost = 2.0f;
            ar.burst_on_beat = false;
            world.addComponent<ECS::AudioReactiveComponent>(star_particles_, ar);
        }
    }

    void AudioFXStudio::refreshDirectoryAudioFiles(const std::string &dir_path)
    {
        browsed_audio_files_.clear();
        selected_browsed_file_ = -1;
        std::error_code ec;
        if (!std::filesystem::exists(dir_path, ec) || !std::filesystem::is_directory(dir_path, ec)) return;

        for (const auto &entry : std::filesystem::directory_iterator(dir_path, ec))
        {
            if (entry.is_regular_file(ec))
            {
                const std::string p = entry.path().string();
                if (hasAudioExtension(p)) browsed_audio_files_.push_back(p);
            }
        }
        std::sort(browsed_audio_files_.begin(), browsed_audio_files_.end());
    }

    bool AudioFXStudio::loadTrackFromFile(Engine &engine, const std::string &path)
    {
        if (!engine.hasAudio() || !engine.world().isAlive(main_player_entity_)) return false;
        std::string err;
        Audio::AudioStreamPtr stream = engine.audio().loadStream(path, true, &err);
        if (!stream)
        {
            status_message_ = "Load failed: " + err;
            GEN_LOG_WARN("[AudioFX] %s", status_message_.c_str());
            return false;
        }

        if (auto *mp = engine.world().getComponent<ECS::AudioStreamPlayerComponent>(main_player_entity_))
        {
            if (mp->runtime_voice != Audio::kInvalidVoiceId)
            {
                engine.audio().stop(mp->runtime_voice);
                mp->runtime_voice = Audio::kInvalidVoiceId;
            }
            mp->stream_path.clear();
            mp->loaded_stream_path.clear();
            mp->stream = stream;
            mp->loop = true;
            mp->playing = true;
            mp->paused = false;
            mp->seek_to_seconds = 0.0;
        }

        std::snprintf(custom_audio_path_, sizeof(custom_audio_path_), "%s", path.c_str());
        active_track_label_ = shortFileName(path) + " [" + stream->formatName() + " " +
                              std::to_string(stream->sampleRate()) + "Hz]";
        status_message_ = "Loaded track: " + path;
        return true;
    }

    bool AudioFXStudio::selectTrackPreset(Engine &engine, int index)
    {
        if (track_presets_.empty() || !engine.world().isAlive(main_player_entity_)) return false;
        index = std::clamp(index, 0, static_cast<int>(track_presets_.size()) - 1);
        selected_preset_ = index;
        const TrackPreset &tp = track_presets_[static_cast<size_t>(index)];

        if (!tp.rel_path.empty())
        {
            const std::string full = ResourceIO::joinPath(asset_dir_, tp.rel_path);
            const bool ok = loadTrackFromFile(engine, full);
            if (ok) active_track_label_ = tp.label;
            return ok;
        }

        auto gen = std::make_shared<Audio::AudioStreamGenerator>(
            tp.waveform, tp.freq_hz, 0.38f, 0.0, Audio::kDefaultSampleRate);
        if (auto *mp = engine.world().getComponent<ECS::AudioStreamPlayerComponent>(main_player_entity_))
        {
            if (mp->runtime_voice != Audio::kInvalidVoiceId && engine.hasAudio())
            {
                engine.audio().stop(mp->runtime_voice);
                mp->runtime_voice = Audio::kInvalidVoiceId;
            }
            mp->stream_path.clear();
            mp->loaded_stream_path.clear();
            mp->stream = gen;
            mp->loop = true;
            mp->playing = true;
            mp->paused = false;
        }
        active_track_label_ = tp.label;
        status_message_ = "Switched to procedural stream: " + tp.label;
        return true;
    }

    void AudioFXStudio::applyDspShowcasePreset(Engine &engine, int preset_id)
    {
        if (!engine.hasAudio()) return;
        Audio::AudioServer &as = engine.audio();
        const int music_idx = as.getBusIndex("Music");
        if (music_idx < 0) return;

        as.clearBusEffects(music_idx);
        switch (preset_id)
        {
        case 0: // Clean Studio Polish
        {
            int eq = as.addBusEffectByType(music_idx, Audio::AudioEffectType::EQ);
            as.setBusEffectParam(music_idx, eq, "low_db", 1.8f);
            as.setBusEffectParam(music_idx, eq, "high_db", 1.5f);
            int se = as.addBusEffectByType(music_idx, Audio::AudioEffectType::StereoEnhance);
            as.setBusEffectParam(music_idx, se, "pan_pullout", 1.25f);
            status_message_ = "Preset: Studio Polish (EQ + StereoEnhance on Music)";
            break;
        }
        case 1: // Underwater Low-Pass Sweep
        {
            int lpf = as.addBusEffectByType(music_idx, Audio::AudioEffectType::LowPassFilter);
            as.setBusEffectParam(music_idx, lpf, "cutoff_hz", 420.0f);
            as.setBusEffectParam(music_idx, lpf, "resonance", 2.4f);
            int ch = as.addBusEffectByType(music_idx, Audio::AudioEffectType::Chorus);
            as.setBusEffectParam(music_idx, ch, "wet", 0.55f);
            status_message_ = "Preset: Underwater Dive (420Hz Resonant LPF + Chorus)";
            break;
        }
        case 2: // Cathedral Space Reverb + Echo
        {
            int rev = as.addBusEffectByType(music_idx, Audio::AudioEffectType::Reverb);
            as.setBusEffectParam(music_idx, rev, "room_size", 0.92f);
            as.setBusEffectParam(music_idx, rev, "wet", 0.58f);
            as.setBusEffectParam(music_idx, rev, "dry", 0.72f);
            int dly = as.addBusEffectByType(music_idx, Audio::AudioEffectType::Delay);
            as.setBusEffectParam(music_idx, dly, "delay_ms", 375.0f);
            as.setBusEffectParam(music_idx, dly, "feedback_db", -7.5f);
            as.setBusEffectParam(music_idx, dly, "pan", 0.55f);
            as.setBusEffectParam(music_idx, dly, "wet", 0.34f);
            status_message_ = "Preset: Cathedral Hall (Large Reverb + Dotted-8th Delay)";
            break;
        }
        case 3: // Cyber Overdrive + Octave Up Shimmer
        default:
        {
            int dist = as.addBusEffectByType(music_idx, Audio::AudioEffectType::Distortion);
            as.setBusEffectParam(music_idx, dist, "mode", 2.0f); // Bitcrush
            as.setBusEffectParam(music_idx, dist, "drive", 0.52f);
            as.setBusEffectParam(music_idx, dist, "mix", 0.55f);
            int ps = as.addBusEffectByType(music_idx, Audio::AudioEffectType::PitchShift);
            as.setBusEffectParam(music_idx, ps, "semitones", 12.0f);
            as.setBusEffectParam(music_idx, ps, "mix", 0.38f);
            status_message_ = "Preset: Cyber Shimmer (Bitcrush + +12st Octave PitchShift)";
            break;
        }
        }
    }

    void AudioFXStudio::triggerOneShot2D(Engine &engine, const Math::Vec2 &pos_2d)
    {
        pad_2d_pos_ = pos_2d;
        if (!engine.hasAudio() || !ui_blip_stream_) return;

        Audio::VoiceParams vp;
        vp.bus = (engine.audio().getBusIndex("UI") >= 0) ? "UI" : "Master";
        vp.volume_db = 0.0f;
        vp.spatial_mode = Audio::VoiceSpatialMode::Spatial2D;
        vp.position_2d = pos_2d;
        vp.max_distance_2d = 650.0f;
        vp.attenuation_2d = 1.15f;
        vp.panning_strength_2d = 1.15f;
        engine.audio().play(ui_blip_stream_, vp);
    }

    uint32_t AudioFXStudio::totalAliveParticles(Engine &engine) const
    {
        uint32_t total = 0;
        engine.world().each<ECS::ParticleEmitterComponent>(
            [&](ECS::Entity, ECS::ParticleEmitterComponent &pe) { total += pe.alive_count; });
        return total;
    }

    void AudioFXStudio::update(Engine &engine, float dt)
    {
        if (!active_ || !engine.hasAudio()) return;

        // Handle OS drag-and-drop of .mp3 / .wav files directly onto the window!
        for (const std::string &dropped : engine.input().droppedFiles())
        {
            if (hasAudioExtension(dropped))
            {
                loadTrackFromFile(engine, dropped);
            }
        }

        stage_time_ += static_cast<double>(dt);
        ECS::World &world = engine.world();

        // Animate orbiting 3D spatial point sources (feeds real velocity into Doppler!)
        if (orbit_sources_enabled_)
        {
            const float ang_a = static_cast<float>(stage_time_) * orbit_speed_;
            const float ang_b = -static_cast<float>(stage_time_) * (orbit_speed_ * 1.32f) + 1.8f;

            if (auto *tr_a = world.getComponent<ECS::TransformComponent>(orbit_a_entity_))
            {
                const Math::Vec3 pos_a(std::cos(ang_a) * orbit_radius_a_,
                                       1.45f + 0.55f * std::sin(ang_a * 2.0f),
                                       std::sin(ang_a) * orbit_radius_a_);
                tr_a->setPosition(pos_a);
                // Point directional cone inward toward stage center / listener area
                const float yaw_to_center = std::atan2(pos_a.x, pos_a.z);
                tr_a->setEulerDegrees(0.0f, Math::toDegrees(yaw_to_center), 0.0f);
            }
            if (auto *tr_b = world.getComponent<ECS::TransformComponent>(orbit_b_entity_))
            {
                const Math::Vec3 pos_b(std::cos(ang_b) * orbit_radius_b_,
                                       2.05f + 0.65f * std::cos(ang_b * 1.5f),
                                       std::sin(ang_b) * orbit_radius_b_);
                tr_b->setPosition(pos_b);
            }
        }

        // Fetch real-time spectrum for visual reactor stage
        const Audio::SpectrumSnapshot spec = engine.audio().busSpectrumByName(spectrum_view_bus_);
        const Audio::AudioBandLevels &sum = spec.summary;

        // Spawn expanding 3D shockwave ring on each distinct beat_sequence
        if (!visual_beat_inited_)
        {
            last_visual_beat_seq_ = sum.beat_sequence;
            visual_beat_inited_ = true;
        }
        else if (sum.beat_sequence > last_visual_beat_seq_)
        {
            last_visual_beat_seq_ = sum.beat_sequence;
            ShockwaveRing ring;
            ring.radius = 1.0f;
            ring.age = 0.0f;
            ring.lifetime = 1.15f;
            ring.intensity = std::max(0.55f, sum.beat_strength);
            shockwaves_.push_back(ring);
            if (shockwaves_.size() > 6) shockwaves_.erase(shockwaves_.begin());
        }

        for (auto it = shockwaves_.begin(); it != shockwaves_.end();)
        {
            it->age += dt;
            it->radius += dt * 5.6f;
            if (it->age >= it->lifetime)
                it = shockwaves_.erase(it);
            else
                ++it;
        }

        // Update 32 3D spectrum pillars + peak-hold caps
        constexpr float kRingRadius = 3.72f;
        for (uint32_t i = 0; i < Audio::kSpectrumBandCount; ++i)
        {
            const float lvl = spec.bands[i];
            const float peak = spec.band_peaks[i];
            const float bar_h = 0.18f + lvl * 3.85f;
            const float angle = (static_cast<float>(i) / static_cast<float>(Audio::kSpectrumBandCount)) * Math::TWO_PI;
            const float x = std::sin(angle) * kRingRadius;
            const float z = std::cos(angle) * kRingRadius;

            if (auto *tr = world.getComponent<ECS::TransformComponent>(bar_entities_[i]))
            {
                tr->setPosition(Math::Vec3(x, bar_h * 0.5f, z));
                tr->setScale(Math::Vec3(0.28f + lvl * 0.08f, bar_h, 0.28f + lvl * 0.08f));
            }
            if (bar_materials_[i])
            {
                bar_materials_[i]->emissive_strength = 0.85f + lvl * 5.2f + sum.beat_strength * 1.4f;
                bar_materials_[i]->touch();
            }
            if (auto *cap_tr = world.getComponent<ECS::TransformComponent>(cap_entities_[i]))
            {
                const float cap_y = std::max(bar_h + 0.08f, 0.24f + peak * 3.92f);
                cap_tr->setPosition(Math::Vec3(x, cap_y, z));
            }
        }

        // Animate central Sonic Reactor Core & dual gyroscopic rings
        const float core_pulse = 0.82f + sum.bass * 0.62f + sum.beat_strength * 0.42f;
        if (auto *tr = world.getComponent<ECS::TransformComponent>(reactor_core_))
        {
            tr->setScale(Math::Vec3(core_pulse));
            tr->setEulerDegrees(static_cast<float>(stage_time_ * 28.0),
                                static_cast<float>(stage_time_ * 46.0), 0.0f);
        }
        if (core_mat_)
        {
            core_mat_->emissive = hsvColor(0.52f + sum.beat_strength * 0.35f, 0.78f, 1.0f);
            core_mat_->emissive_strength = 2.0f + sum.bass * 4.5f + sum.beat_strength * 3.5f;
            core_mat_->touch();
        }

        const float spin_boost = 1.0f + sum.mid * 2.4f;
        if (auto *tr = world.getComponent<ECS::TransformComponent>(gyro_ring_a_))
        {
            tr->setEulerDegrees(32.0f + static_cast<float>(stage_time_ * 52.0 * spin_boost),
                                static_cast<float>(stage_time_ * 38.0), 18.0f);
            tr->setScale(Math::Vec3(1.55f + sum.mid * 0.35f, 0.32f, 1.55f + sum.mid * 0.35f));
        }
        if (auto *tr = world.getComponent<ECS::TransformComponent>(gyro_ring_b_))
        {
            tr->setEulerDegrees(-42.0f,
                                static_cast<float>(-stage_time_ * 64.0 * spin_boost),
                                28.0f + static_cast<float>(stage_time_ * 41.0));
            tr->setScale(Math::Vec3(2.05f + sum.treble * 0.38f, 0.28f, 2.05f + sum.treble * 0.38f));
        }
    }

    void AudioFXStudio::recordCommands(Engine &engine)
    {
        if (!active_ || !overlay_cb_ || !engine.hasAudio()) return;
        overlay_cb_->clear();

        ECS::World &world = engine.world();
        const Audio::SpectrumSnapshot spec = engine.audio().busSpectrumByName(spectrum_view_bus_);

        // 1. Expanding 3D beat shockwave rings on stage deck
        for (const auto &sw : shockwaves_)
        {
            const float t = Math::clampf(sw.age / std::max(0.01f, sw.lifetime), 0.0f, 1.0f);
            const float alpha = (1.0f - t) * (1.0f - t) * sw.intensity;
            const Math::Color col(1.0f, 0.38f + 0.45f * (1.0f - t), 0.88f, alpha);
            constexpr int kSegs = 64;
            for (int i = 0; i < kSegs; ++i)
            {
                const float a0 = (static_cast<float>(i) / kSegs) * Math::TWO_PI;
                const float a1 = (static_cast<float>(i + 1) / kSegs) * Math::TWO_PI;
                overlay_cb_->drawLine3D(Math::Vec3(std::cos(a0) * sw.radius, 0.06f, std::sin(a0) * sw.radius),
                                        Math::Vec3(std::cos(a1) * sw.radius, 0.06f, std::sin(a1) * sw.radius),
                                        col, 0.045f);
            }
        }

        // 2. 3D Spatial Audio Gizmos (orbit rings, acoustic rays to listener, directional cone)
        if (show_spatial_gizmos_)
        {
            const Audio::Listener3DState lis = engine.audio().listener3D();
            auto drawSourceGizmo = [&](ECS::Entity ent, float orbit_r, const Math::Color &col)
            {
                const auto *tr = world.getComponent<ECS::TransformComponent>(ent);
                const auto *p3 = world.getComponent<ECS::AudioStreamPlayer3DComponent>(ent);
                if (!tr || !p3 || !p3->playing) return;

                const Math::Vec3 sp = tr->worldPosition();
                // Orbit guide circle
                constexpr int kOrbitSegs = 48;
                const Math::Color ring_col(col.r, col.g, col.b, 0.22f);
                for (int i = 0; i < kOrbitSegs; ++i)
                {
                    const float a0 = (static_cast<float>(i) / kOrbitSegs) * Math::TWO_PI;
                    const float a1 = (static_cast<float>(i + 1) / kOrbitSegs) * Math::TWO_PI;
                    overlay_cb_->drawLine3D(Math::Vec3(std::cos(a0) * orbit_r, sp.y, std::sin(a0) * orbit_r),
                                            Math::Vec3(std::cos(a1) * orbit_r, sp.y, std::sin(a1) * orbit_r),
                                            ring_col, 0.015f);
                }

                // Acoustic ray toward stage center (visualizes live 3D attenuation)
                const float dist = Math::length(sp - lis.position);
                const float att = Math::clampf(p3->unit_size / std::max(1.0f, dist), 0.15f, 1.0f);
                overlay_cb_->drawLine3D(sp, Math::Vec3(0.0f, 1.45f, 0.0f),
                                        Math::Color(col.r, col.g, col.b, 0.45f * att), 0.022f);

                // Directional emission cone wireframe
                if (p3->emission_angle_enabled)
                {
                    const Math::Vec3 fwd = tr->forward();
                    const Math::Vec3 right = tr->right();
                    const Math::Vec3 up = tr->up();
                    const float cone_len = 1.6f;
                    const float rad = Math::toRadians(p3->emission_angle_degrees);
                    const float r_cone = std::sin(rad) * cone_len;
                    const Math::Vec3 base = sp + fwd * (std::cos(rad) * cone_len);
                    constexpr int kConeSpokes = 8;
                    for (int k = 0; k < kConeSpokes; ++k)
                    {
                        const float a0 = (static_cast<float>(k) / kConeSpokes) * Math::TWO_PI;
                        const float a1 = (static_cast<float>(k + 1) / kConeSpokes) * Math::TWO_PI;
                        const Math::Vec3 p0 = base + (right * std::cos(a0) + up * std::sin(a0)) * r_cone;
                        const Math::Vec3 p1 = base + (right * std::cos(a1) + up * std::sin(a1)) * r_cone;
                        overlay_cb_->drawLine3D(sp, p0, Math::Color(col.r, col.g, col.b, 0.35f), 0.014f);
                        overlay_cb_->drawLine3D(p0, p1, Math::Color(col.r, col.g, col.b, 0.42f), 0.014f);
                    }
                }
            };

            drawSourceGizmo(orbit_a_entity_, orbit_radius_a_, Math::Color(0.25f, 1.0f, 0.75f, 1.0f));
            drawSourceGizmo(orbit_b_entity_, orbit_radius_b_, Math::Color(1.0f, 0.62f, 0.22f, 1.0f));
        }

        // 3. Compact top-left 2D telemetry banner
        if (show_hud_banner_)
        {
            overlay_cb_->drawRect(14.0f, 34.0f, 520.0f, 54.0f, Math::Color(0.03f, 0.05f, 0.10f, 0.76f));
            overlay_cb_->drawRectOutline(14.0f, 34.0f, 520.0f, 54.0f,
                                         Math::Color(0.22f, 0.78f, 1.0f, 0.55f), 1.5f);
            // Beat indicator pill
            const float beat_glow = spec.summary.beat_strength;
            overlay_cb_->drawRect(24.0f, 44.0f, 12.0f, 34.0f,
                                  Math::Color(0.20f + 0.80f * beat_glow,
                                              0.92f - 0.45f * beat_glow,
                                              1.0f,
                                              0.45f + 0.55f * beat_glow));

            char line1[256];
            std::snprintf(line1, sizeof(line1), "AUDIO STUDIO | %s", active_track_label_.c_str());
            overlay_cb_->drawText(line1, 44.0f, 41.0f, 15.0f, Math::Color(0.92f, 0.97f, 1.0f, 1.0f));

            char line2[256];
            std::snprintf(line2, sizeof(line2),
                          "%u Hz (%s) | Buses: %d | Voices: %u | Beat #%llu | Particles: %u",
                          engine.audio().sampleRate(),
                          engine.audio().driverName().c_str(),
                          engine.audio().busCount(),
                          engine.audio().activeVoiceCount(),
                          static_cast<unsigned long long>(spec.summary.beat_sequence),
                          totalAliveParticles(engine));
            overlay_cb_->drawText(line2, 44.0f, 64.0f, 13.0f, Math::Color(0.62f, 0.85f, 0.98f, 0.95f));
        }
    }

    //==========================================================================
    // 4-Tab Interactive DAW & Audio-Reactive Particle Editor Panel
    //==========================================================================
    void AudioFXStudio::drawControlPanel(Engine &engine, bool *p_open)
    {
        if (!active_ || !engine.hasAudio()) return;

        // Viewport-adaptive initial placement so even 640x360 windows keep the entire panel visible!
        const ImVec2 disp = ImGui::GetIO().DisplaySize;
        const float margin = 10.0f;
        const float top_y = 30.0f;
        const float win_w = std::clamp(disp.x * 0.39f, std::min(300.0f, disp.x - 2.0f * margin), 500.0f);
        const float win_h = std::clamp(disp.y - top_y - margin, std::min(220.0f, disp.y - top_y), 680.0f);
        const float win_x = std::max(margin, disp.x - win_w - margin);

        ImGui::SetNextWindowPos(ImVec2(win_x, top_y), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2(win_w, win_h), ImGuiCond_FirstUseEver);

        if (!ImGui::Begin("Audio Studio & DAW Mixer", p_open))
        {
            ImGui::End();
            return;
        }

        Audio::AudioServer &as = engine.audio();
        ECS::World &world = engine.world();

        if (!status_message_.empty())
        {
            ImGui::TextColored(ImVec4(0.45f, 0.90f, 1.0f, 1.0f), "%s", status_message_.c_str());
        }

        if (ImGui::BeginTabBar("AudioStudioTabs"))
        {
            //==================================================================
            // TAB 1: Transport & MP3 / WAV / Generator Loader
            //==================================================================
            if (ImGui::BeginTabItem("Transport & MP3"))
            {
                auto *mp = world.getComponent<ECS::AudioStreamPlayerComponent>(main_player_entity_);
                if (mp)
                {
                    sectionHeader("Main Track Transport");
                    if (ImGui::Button(mp->playing && !mp->paused ? "Pause" : "Play", ImVec2(72, 0)))
                    {
                        if (!mp->playing)
                        {
                            mp->playing = true;
                            mp->paused = false;
                        }
                        else
                        {
                            mp->paused = !mp->paused;
                        }
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Stop", ImVec2(64, 0)))
                    {
                        mp->playing = false;
                        mp->paused = false;
                        mp->playback_position = 0.0;
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Restart", ImVec2(72, 0)))
                    {
                        mp->seek_to_seconds = 0.0;
                        mp->play_requested = true;
                        mp->playing = true;
                        mp->paused = false;
                    }
                    ImGui::SameLine();
                    ImGui::Checkbox("Loop", &mp->loop);

                    const double total_len = mp->stream ? mp->stream->lengthSeconds() : 0.0;
                    float pos_f = static_cast<float>(mp->playback_position);
                    if (total_len > 0.0)
                    {
                        char overlay[64];
                        std::snprintf(overlay, sizeof(overlay), "%.2f / %.2f s", pos_f, total_len);
                        if (ImGui::SliderFloat("Seek", &pos_f, 0.0f, static_cast<float>(total_len), overlay))
                        {
                            mp->seek_to_seconds = static_cast<double>(pos_f);
                        }
                    }
                    else
                    {
                        ImGui::Text("Procedural Stream Time: %.2f s (infinite)", pos_f);
                    }

                    // Target bus combo for Main Track
                    if (ImGui::BeginCombo("Target Bus", mp->bus.c_str()))
                    {
                        for (int b = 0; b < as.busCount(); ++b)
                        {
                            const std::string bname = as.getBusName(b);
                            if (ImGui::Selectable(bname.c_str(), mp->bus == bname)) mp->bus = bname;
                        }
                        ImGui::EndCombo();
                    }

                    ImGui::SliderFloat("Volume (dB)", &mp->volume_db, -48.0f, 12.0f, "%.1f dB");
                    ImGui::SliderFloat("Pitch Scale", &mp->pitch_scale, 0.25f, 2.5f, "%.2fx");
                    ImGui::SliderFloat("Stereo Pan", &mp->pan, -1.0f, 1.0f, "%.2f");
                }

                float global_speed = as.playbackSpeedScale();
                if (ImGui::SliderFloat("Server Speed", &global_speed, 0.25f, 2.0f, "%.2fx"))
                {
                    as.setPlaybackSpeedScale(global_speed);
                }

                sectionHeader("Built-in MP3 / WAV / Synth Presets");
                for (int i = 0; i < static_cast<int>(track_presets_.size()); ++i)
                {
                    if (ImGui::Selectable(track_presets_[static_cast<size_t>(i)].label.c_str(), selected_preset_ == i))
                    {
                        selectTrackPreset(engine, i);
                    }
                }

                sectionHeader("Load External MP3 / WAV (or Drag & Drop)");
                ImGui::InputText("File Path", custom_audio_path_, sizeof(custom_audio_path_));
                if (ImGui::Button("Load Audio File"))
                {
                    loadTrackFromFile(engine, custom_audio_path_);
                }

                ImGui::InputText("Scan Folder", browse_dir_buf_, sizeof(browse_dir_buf_));
                ImGui::SameLine();
                if (ImGui::Button("Scan"))
                {
                    refreshDirectoryAudioFiles(browse_dir_buf_);
                }
                if (!browsed_audio_files_.empty())
                {
                    ImGui::BeginChild("FolderAudioList", ImVec2(0, 96), true);
                    for (int i = 0; i < static_cast<int>(browsed_audio_files_.size()); ++i)
                    {
                        const std::string fname = shortFileName(browsed_audio_files_[static_cast<size_t>(i)]);
                        if (ImGui::Selectable(fname.c_str(), selected_browsed_file_ == i))
                        {
                            selected_browsed_file_ = i;
                            loadTrackFromFile(engine, browsed_audio_files_[static_cast<size_t>(i)]);
                        }
                    }
                    ImGui::EndChild();
                }

                ImGui::EndTabItem();
            }

            //==================================================================
            // TAB 2: Multi-Bus DAG Mixer + Solo/Mute/Send + JSON Persistence
            //==================================================================
            if (ImGui::BeginTabItem("Mixer & Buses"))
            {
                ImGui::InputText("##NewBusName", new_bus_name_, sizeof(new_bus_name_));
                ImGui::SameLine();
                if (ImGui::Button("+ Add Bus"))
                {
                    selected_bus_idx_ = as.addBus(new_bus_name_);
                }
                ImGui::SameLine();
                if (ImGui::Button("Reset Default"))
                {
                    const std::string def = ResourceIO::joinPath(asset_dir_, "audio/default_bus_layout.json");
                    if (ResourceIO::fileExists(def))
                        as.loadBusLayoutFile(def);
                    else
                        as.resetDefaultBusLayout();
                    selected_bus_idx_ = std::clamp(selected_bus_idx_, 0, as.busCount() - 1);
                }

                const auto meters = as.getAllBusMeters();
                selected_bus_idx_ = std::clamp(selected_bus_idx_, 0, std::max(0, static_cast<int>(meters.size()) - 1));

                // Horizontal scrollable DAW channel strips
                ImGui::BeginChild("MixerStrips", ImVec2(0, 255), true, ImGuiWindowFlags_HorizontalScrollbar);
                for (int i = 0; i < static_cast<int>(meters.size()); ++i)
                {
                    ImGui::PushID(i);
                    const auto &m = meters[static_cast<size_t>(i)];
                    const bool is_sel = (selected_bus_idx_ == i);

                    ImGui::BeginGroup();
                    if (is_sel) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.52f, 0.82f, 1.0f));
                    if (ImGui::Button(m.name.c_str(), ImVec2(88, 22)))
                    {
                        selected_bus_idx_ = i;
                    }
                    if (is_sel) ImGui::PopStyleColor();

                    // Vertical Volume Fader + Stereo Peak/RMS VU Bar
                    float vol = m.volume_db;
                    if (ImGui::VSliderFloat("##vol", ImVec2(26, 122), &vol, -60.0f, 12.0f, ""))
                    {
                        as.setBusVolumeDb(i, vol);
                    }
                    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0))
                    {
                        as.setBusVolumeDb(i, 0.0f);
                    }

                    ImGui::SameLine();
                    {
                        ImDrawList *dl = ImGui::GetWindowDrawList();
                        const ImVec2 p0 = ImGui::GetCursorScreenPos();
                        const float vu_w = 24.0f, vu_h = 122.0f;
                        dl->AddRectFilled(p0, ImVec2(p0.x + vu_w, p0.y + vu_h), IM_COL32(18, 22, 32, 255), 2.0f);

                        auto normDb = [](float db) { return Math::clampf((db + 60.0f) / 66.0f, 0.0f, 1.0f); };
                        const float nl = normDb(m.peak_left_db);
                        const float nr = normDb(m.peak_right_db);
                        const ImU32 col_l = (m.peak_left_db > -1.0f) ? IM_COL32(255, 80, 90, 255) : IM_COL32(55, 225, 175, 255);
                        const ImU32 col_r = (m.peak_right_db > -1.0f) ? IM_COL32(255, 80, 90, 255) : IM_COL32(65, 195, 255, 255);
                        dl->AddRectFilled(ImVec2(p0.x + 2, p0.y + vu_h * (1.0f - nl)),
                                          ImVec2(p0.x + 11, p0.y + vu_h - 1), col_l);
                        dl->AddRectFilled(ImVec2(p0.x + 13, p0.y + vu_h * (1.0f - nr)),
                                          ImVec2(p0.x + 22, p0.y + vu_h - 1), col_r);
                        ImGui::Dummy(ImVec2(vu_w, vu_h));
                    }

                    ImGui::Text("%+.1f dB", m.volume_db);

                    // Mute / Solo / Bypass toggle row
                    auto toggleBtn = [](const char *lbl, bool active, ImVec4 act_col) -> bool
                    {
                        if (active) ImGui::PushStyleColor(ImGuiCol_Button, act_col);
                        const bool clicked = ImGui::Button(lbl, ImVec2(26, 20));
                        if (active) ImGui::PopStyleColor();
                        return clicked;
                    };
                    if (toggleBtn("M", m.mute, ImVec4(0.85f, 0.22f, 0.22f, 1.0f))) as.setBusMute(i, !m.mute);
                    ImGui::SameLine(0.0f, 4.0f);
                    if (toggleBtn("S", m.solo, ImVec4(0.88f, 0.72f, 0.12f, 1.0f))) as.setBusSolo(i, !m.solo);
                    ImGui::SameLine(0.0f, 4.0f);
                    if (toggleBtn("B", m.bypass_effects, ImVec4(0.25f, 0.62f, 0.90f, 1.0f)))
                        as.setBusBypassEffects(i, !m.bypass_effects);

                    // Cycle-safe Send selector
                    ImGui::SetNextItemWidth(88.0f);
                    if (i == 0)
                    {
                        ImGui::TextDisabled("-> Hardware");
                    }
                    else if (ImGui::BeginCombo("##send", m.send.c_str()))
                    {
                        for (int dst = 0; dst < static_cast<int>(meters.size()); ++dst)
                        {
                            if (dst == i) continue;
                            const std::string &dname = meters[static_cast<size_t>(dst)].name;
                            const bool ok = as.canBusSendTo(i, dname);
                            if (!ok) ImGui::BeginDisabled();
                            if (ImGui::Selectable(dname.c_str(), m.send == dname) && ok)
                            {
                                as.setBusSend(i, dname);
                            }
                            if (!ok) ImGui::EndDisabled();
                        }
                        ImGui::EndCombo();
                    }
                    ImGui::EndGroup();

                    if (i + 1 < static_cast<int>(meters.size())) ImGui::SameLine(0.0f, 10.0f);
                    ImGui::PopID();
                }
                ImGui::EndChild();

                // Selected bus operations (Rename / Move / Delete)
                if (selected_bus_idx_ > 0 && selected_bus_idx_ < as.busCount())
                {
                    if (rename_synced_bus_idx_ != selected_bus_idx_)
                    {
                        std::snprintf(rename_bus_buf_, sizeof(rename_bus_buf_), "%s",
                                      as.getBusName(selected_bus_idx_).c_str());
                        rename_synced_bus_idx_ = selected_bus_idx_;
                    }
                    ImGui::SetNextItemWidth(140.0f);
                    ImGui::InputText("##RenameBus", rename_bus_buf_, sizeof(rename_bus_buf_));
                    ImGui::SameLine();
                    if (ImGui::Button("Rename"))
                    {
                        as.renameBus(selected_bus_idx_, rename_bus_buf_);
                        rename_synced_bus_idx_ = -1;
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("<") && selected_bus_idx_ > 1)
                    {
                        as.moveBus(selected_bus_idx_, selected_bus_idx_ - 1);
                        --selected_bus_idx_;
                        rename_synced_bus_idx_ = -1;
                    }
                    ImGui::SameLine();
                    if (ImGui::Button(">") && selected_bus_idx_ + 1 < as.busCount())
                    {
                        as.moveBus(selected_bus_idx_, selected_bus_idx_ + 1);
                        ++selected_bus_idx_;
                        rename_synced_bus_idx_ = -1;
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Delete Bus"))
                    {
                        as.removeBus(selected_bus_idx_);
                        selected_bus_idx_ = std::clamp(selected_bus_idx_ - 1, 0, as.busCount() - 1);
                        rename_synced_bus_idx_ = -1;
                    }
                }

                sectionHeader("Bus Layout JSON Persistence");
                ImGui::InputText("Layout File", layout_file_path_, sizeof(layout_file_path_));
                if (ImGui::Button("Save JSON"))
                {
                    std::string err;
                    status_message_ = as.saveBusLayoutFile(layout_file_path_, &err)
                                          ? (std::string("Saved bus layout: ") + layout_file_path_)
                                          : ("Save failed: " + err);
                }
                ImGui::SameLine();
                if (ImGui::Button("Load JSON"))
                {
                    std::string err;
                    status_message_ = as.loadBusLayoutFile(layout_file_path_, &err)
                                          ? (std::string("Loaded bus layout: ") + layout_file_path_)
                                          : ("Load failed: " + err);
                    selected_bus_idx_ = std::clamp(selected_bus_idx_, 0, as.busCount() - 1);
                    rename_synced_bus_idx_ = -1;
                }

                ImGui::EndTabItem();
            }

            //==================================================================
            // TAB 3: Ordered DSP Effects Chain Editor (17 Built-in Effects)
            //==================================================================
            if (ImGui::BeginTabItem("DSP Effects"))
            {
                selected_bus_idx_ = std::clamp(selected_bus_idx_, 0, std::max(0, as.busCount() - 1));
                if (ImGui::BeginCombo("Edit Bus", as.getBusName(selected_bus_idx_).c_str()))
                {
                    for (int b = 0; b < as.busCount(); ++b)
                    {
                        if (ImGui::Selectable(as.getBusName(b).c_str(), selected_bus_idx_ == b))
                            selected_bus_idx_ = b;
                    }
                    ImGui::EndCombo();
                }

                ImGui::TextDisabled("One-Click DSP Presets (on Music Bus):");
                if (ImGui::SmallButton("Studio Polish")) applyDspShowcasePreset(engine, 0);
                ImGui::SameLine();
                if (ImGui::SmallButton("Underwater LPF")) applyDspShowcasePreset(engine, 1);
                ImGui::SameLine();
                if (ImGui::SmallButton("Cathedral")) applyDspShowcasePreset(engine, 2);
                ImGui::SameLine();
                if (ImGui::SmallButton("Cyber +12st")) applyDspShowcasePreset(engine, 3);

                ImGui::Separator();
                const auto cur_type = static_cast<Audio::AudioEffectType>(add_effect_type_idx_);
                ImGui::SetNextItemWidth(195.0f);
                if (ImGui::BeginCombo("##AddFxType", Audio::audioEffectDisplayName(cur_type)))
                {
                    for (int t = 0; t < static_cast<int>(Audio::AudioEffectType::Count); ++t)
                    {
                        const auto et = static_cast<Audio::AudioEffectType>(t);
                        if (ImGui::Selectable(Audio::audioEffectDisplayName(et), add_effect_type_idx_ == t))
                            add_effect_type_idx_ = t;
                    }
                    ImGui::EndCombo();
                }
                ImGui::SameLine();
                if (ImGui::Button("+ Add Effect"))
                {
                    as.addBusEffectByType(selected_bus_idx_, cur_type);
                }
                ImGui::SameLine();
                if (ImGui::Button("Clear All"))
                {
                    as.clearBusEffects(selected_bus_idx_);
                }

                const int fx_count = as.getBusEffectCount(selected_bus_idx_);
                ImGui::BeginChild("FxRackScroll", ImVec2(0, 0), true);
                if (fx_count == 0)
                {
                    ImGui::TextDisabled("No active DSP effects on this bus.");
                }
                for (int f = 0; f < fx_count; ++f)
                {
                    ImGui::PushID(f);
                    const auto ftype = as.getBusEffectType(selected_bus_idx_, f);
                    bool en = as.isBusEffectEnabled(selected_bus_idx_, f);
                    if (ImGui::Checkbox("##en", &en))
                    {
                        as.setBusEffectEnabled(selected_bus_idx_, f, en);
                    }
                    ImGui::SameLine();
                    const bool open = ImGui::CollapsingHeader(Audio::audioEffectDisplayName(ftype),
                                                              ImGuiTreeNodeFlags_DefaultOpen);

                    if (ImGui::SmallButton("Up") && f > 0)
                    {
                        as.moveBusEffect(selected_bus_idx_, f, f - 1);
                        ImGui::PopID();
                        break;
                    }
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Down") && f + 1 < fx_count)
                    {
                        as.moveBusEffect(selected_bus_idx_, f, f + 1);
                        ImGui::PopID();
                        break;
                    }
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Remove"))
                    {
                        as.removeBusEffect(selected_bus_idx_, f);
                        ImGui::PopID();
                        break;
                    }

                    if (open)
                    {
                        const auto descs = as.getBusEffectParamDescriptors(selected_bus_idx_, f);
                        for (const auto &d : descs)
                        {
                            float val = as.getBusEffectParam(selected_bus_idx_, f, d.key);
                            std::string fmt = d.integer_step ? "%.0f" : "%.2f";
                            if (!d.unit.empty()) fmt += " " + d.unit;
                            const ImGuiSliderFlags flags = d.logarithmic ? ImGuiSliderFlags_Logarithmic : 0;
                            if (ImGui::SliderFloat(d.label.c_str(), &val, d.min_value, d.max_value, fmt.c_str(), flags))
                            {
                                as.setBusEffectParam(selected_bus_idx_, f, d.key, val);
                            }
                        }
                    }
                    ImGui::Separator();
                    ImGui::PopID();
                }
                ImGui::EndChild();

                ImGui::EndTabItem();
            }

            //==================================================================
            // TAB 4: Spatial 2D/3D Sources + FFT Spectrum + Reactive Particles
            //==================================================================
            if (ImGui::BeginTabItem("Spatial & Particles"))
            {
                if (ImGui::BeginCombo("Spectrum Bus", spectrum_view_bus_.c_str()))
                {
                    for (int b = 0; b < as.busCount(); ++b)
                    {
                        const std::string bn = as.getBusName(b);
                        if (ImGui::Selectable(bn.c_str(), spectrum_view_bus_ == bn))
                            spectrum_view_bus_ = bn;
                    }
                    ImGui::EndCombo();
                }

                const Audio::SpectrumSnapshot spec = as.busSpectrumByName(spectrum_view_bus_);
                {
                    ImDrawList *dl = ImGui::GetWindowDrawList();
                    const ImVec2 p0 = ImGui::GetCursorScreenPos();
                    const float w = std::max(160.0f, ImGui::GetContentRegionAvail().x);
                    const float h = 86.0f;
                    dl->AddRectFilled(p0, ImVec2(p0.x + w, p0.y + h), IM_COL32(14, 18, 28, 255), 4.0f);
                    const float bw = w / static_cast<float>(Audio::kSpectrumBandCount);
                    for (uint32_t b = 0; b < Audio::kSpectrumBandCount; ++b)
                    {
                        const float v = spec.bands[b];
                        const float pk = spec.band_peaks[b];
                        const Math::Color hc = hsvColor(0.53f + (static_cast<float>(b) / 32.0f) * 0.42f, 0.85f, 1.0f);
                        const ImU32 col = IM_COL32(static_cast<int>(hc.r * 255),
                                                   static_cast<int>(hc.g * 255),
                                                   static_cast<int>(hc.b * 255), 235);
                        const float x0 = p0.x + b * bw + 1.0f;
                        const float x1 = p0.x + (b + 1) * bw - 1.0f;
                        dl->AddRectFilled(ImVec2(x0, p0.y + h * (1.0f - v)), ImVec2(x1, p0.y + h - 1.0f), col, 1.5f);
                        const float py = p0.y + h * (1.0f - pk);
                        dl->AddLine(ImVec2(x0, py), ImVec2(x1, py), IM_COL32(255, 245, 220, 220), 1.5f);
                    }
                    ImGui::Dummy(ImVec2(w, h));
                }
                ImGui::Text("Sub:%.2f  Bass:%.2f  Mid:%.2f  Treble:%.2f  Beats:%llu",
                            spec.summary.sub_bass, spec.summary.bass, spec.summary.mid, spec.summary.treble,
                            static_cast<unsigned long long>(spec.summary.beat_sequence));

                sectionHeader("3D Spatial & Doppler Orbit Sources");
                ImGui::Checkbox("Auto-Orbit 3D Sources", &orbit_sources_enabled_);
                ImGui::SameLine();
                ImGui::Checkbox("3D Gizmos", &show_spatial_gizmos_);
                ImGui::SliderFloat("Orbit Speed", &orbit_speed_, 0.0f, 3.0f, "%.2f rad/s");

                if (auto *p3a = world.getComponent<ECS::AudioStreamPlayer3DComponent>(orbit_a_entity_))
                {
                    ImGui::Checkbox("Chime 3D Playing", &p3a->playing);
                    ImGui::SameLine();
                    ImGui::Checkbox("Cone", &p3a->emission_angle_enabled);
                    ImGui::SliderFloat("Chime Vol", &p3a->volume_db, -36.0f, 6.0f, "%.1f dB");
                    ImGui::SliderFloat("Doppler Scale", &p3a->doppler_scale, 0.0f, 3.0f, "%.2f");
                    if (!orbit_sources_enabled_)
                    {
                        if (auto *tr = world.getComponent<ECS::TransformComponent>(orbit_a_entity_))
                        {
                            Math::Vec3 pos = tr->position;
                            if (ImGui::DragFloat3("Chime 3D Pos", &pos.x, 0.1f, -15.0f, 15.0f))
                                tr->setPosition(pos);
                        }
                    }
                }

                sectionHeader("2D Spatial Radar Pad (Click/Drag to Trigger)");
                {
                    ImDrawList *dl = ImGui::GetWindowDrawList();
                    const ImVec2 p0 = ImGui::GetCursorScreenPos();
                    const float pw = std::max(160.0f, ImGui::GetContentRegionAvail().x);
                    const float ph = 84.0f;
                    const ImVec2 center(p0.x + pw * 0.5f, p0.y + ph * 0.5f);
                    dl->AddRectFilled(p0, ImVec2(p0.x + pw, p0.y + ph), IM_COL32(16, 24, 36, 255), 4.0f);
                    dl->AddCircle(center, ph * 0.42f, IM_COL32(60, 120, 170, 120), 32);
                    dl->AddCircleFilled(center, 4.5f, IM_COL32(120, 220, 255, 255));

                    ImGui::InvisibleButton("RadarPad2D", ImVec2(pw, ph));
                    if (ImGui::IsItemActive() && ImGui::IsMouseClicked(0))
                    {
                        const ImVec2 mp = ImGui::GetIO().MousePos;
                        triggerOneShot2D(engine, Math::Vec2((mp.x - center.x) * 2.8f, (mp.y - center.y) * 2.8f));
                    }
                    const ImVec2 dot(std::clamp(center.x + pad_2d_pos_.x / 2.8f, p0.x + 5.0f, p0.x + pw - 5.0f),
                                     std::clamp(center.y + pad_2d_pos_.y / 2.8f, p0.y + 5.0f, p0.y + ph - 5.0f));
                    dl->AddCircleFilled(dot, 6.0f, IM_COL32(255, 110, 210, 255));
                }

                sectionHeader("Audio-Reactive Particle Coupling");
                ImGui::Text("Active Stage Particles: %u", totalAliveParticles(engine));
                if (auto *ar = world.getComponent<ECS::AudioReactiveComponent>(fountain_particles_))
                {
                    ImGui::SliderFloat("Bass Plume Gain", &ar->gain, 0.0f, 3.0f, "%.2fx");
                    ImGui::Checkbox("Beat Burst Fountain", &ar->burst_on_beat);
                }
                if (ImGui::Button("Manual Beat Shockwave Burst!"))
                {
                    if (engine.hasParticles())
                    {
                        engine.particles().burst(world, fountain_particles_, 64);
                        engine.particles().burst(world, ring_particles_, 80);
                    }
                    ShockwaveRing sw{1.0f, 0.0f, 1.15f, 1.0f};
                    shockwaves_.push_back(sw);
                }
                ImGui::SameLine();
                ImGui::Checkbox("HUD Banner", &show_hud_banner_);

                ImGui::EndTabItem();
            }

            ImGui::EndTabBar();
        }

        ImGui::End();
    }

} // namespace Demo
