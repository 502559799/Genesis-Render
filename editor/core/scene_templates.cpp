/*
 * Genesis Render Editor - Built-in Scene Templates & 1:1 `3d particles` Replica
 */
#include "editor/core/scene_templates.hpp"
#include "animation/animation_io.hpp"
#include "animation/animation_system.hpp"
#include "animation/skeleton.hpp"
#include "audio/audio_server.hpp"
#include "editor/core/component_registry.hpp"
#include "editor/ui/animation_editor.hpp"
#include "editor/ui/nav_bt_editor.hpp"
#include "navigation/navigation_system.hpp"
#include "navigation/bt_components.hpp"
#include "game/game_ui.hpp"
#include "particles/particle_system.hpp"
#include "particles/vfx_asset.hpp"
#include "resource/resource_types.hpp"
#include "script/js_system.hpp"

#include <cmath>

namespace Genesis
{
    namespace Editor
    {
        namespace
        {
            ECS::Entity createTaggedNode(ECS::World &world, UidGenerator &uids,
                                         const std::string &name, EditorNodeKind kind,
                                         const Math::Vec3 &pos = Math::Vec3(0.0f))
            {
                ECS::Entity e = world.createEntity(name);
                auto &tc = world.addComponent<ECS::TransformComponent>(e);
                tc.setPosition(pos);
                auto &meta = world.addComponent<EditorMetaComponent>(e);
                meta.uid = uids.next();
                meta.kind = kind;
                meta.visible = true;
                return e;
            }
        } // namespace

        void SceneTemplates::resetSceneClean(Engine &engine, UidGenerator &uids)
        {
            if (engine.device()) engine.device()->waitIdle();
            if (engine.hasAudio())
            {
                engine.audio().stopAll();
                engine.audio().setBusLayoutPath("");
            }
            // The world may no longer contain every script that registered commands.
            engine.render().clearScriptCommandBuffers();
            if (engine.hasGameUI())
            {
                engine.gameUI().detach();
                engine.gameUI().clearViewportInputOverride();
            }
            engine.input().clearViewportMouseMap();
            engine.input().clearSyntheticInputs();
            // A discarded synthetic release must not leave a button held in the next game.
            // Use the gameplay input's focus-loss path without resetting the editor UI.
            SDL_Event focus_lost{};
            focus_lost.type = SDL_WINDOWEVENT;
            focus_lost.window.event = SDL_WINDOWEVENT_FOCUS_LOST;
            engine.input().processEvent(focus_lost);
            engine.render().pipelineGraph() = Render::PipelineGraph{};
            engine.render().settings().effect_tier = Render::EffectTier::Inherit;
            engine.render().settings().use_pipeline_graph = false;
            engine.render().settings().pipeline_mode = Render::PipelineMode::Forward;
            engine.render().clearDebugLines();
            engine.world().clear();
            if (engine.hasPhysics()) engine.physics().settings().backend = Physics::Backend::Builtin;
            if (engine.hasScript()) engine.script().onWorldCleared();
            if (engine.hasJS()) engine.js().onWorldCleared();
            engine.render().scene().beginMaterialScope();
            uids.reset(0);
        }

        EditorCameraPersistState SceneTemplates::buildEmptyStarterScene(Engine &engine, UidGenerator &uids)
        {
            resetSceneClean(engine, uids);
            ECS::World &world = engine.world();

            // MainCamera
            {
                ECS::Entity cam_e = createTaggedNode(world, uids, "MainCamera", EditorNodeKind::Camera3D, Math::Vec3(0.0f, 2.2f, 7.5f));
                auto &cam = world.addComponent<ECS::CameraComponent>(cam_e);
                cam.fov_degrees = 55.0f;
                cam.active = true;
                auto &ctrl = world.addComponent<ECS::CameraControllerComponent>(cam_e);
                ctrl.orbit_target = Math::Vec3(0.0f, 1.0f, 0.0f);
                ctrl.orbit_distance = 8.0f;
                ctrl.orbit_yaw_degrees = 24.0f;
                ctrl.orbit_pitch_degrees = 18.0f;
            }

            // Directional Sun
            {
                ECS::Entity sun_e = createTaggedNode(world, uids, "Sun", EditorNodeKind::DirectionalLight3D, Math::Vec3(0.0f, 6.0f, 0.0f));
                const float el = Math::toRadians(45.0f), az = Math::toRadians(35.0f);
                const Math::Vec3 dir(std::cos(el) * std::sin(az), -std::sin(el), std::cos(el) * std::cos(az));
                auto *tc = world.getComponent<ECS::TransformComponent>(sun_e);
                tc->rotation = Math::Quat::lookRotation(dir, Math::Vec3(0.0f, 1.0f, 0.0f));
                tc->local_dirty = true;
                auto &lc = world.addComponent<ECS::LightComponent>(sun_e);
                lc.type = ECS::LightType::Directional;
                lc.intensity = 3.8f;
                lc.color = Math::Color(1.0f, 0.96f, 0.90f, 1.0f);
                lc.cast_shadow = true;
            }

            // Environment
            {
                ECS::Entity env_e = createTaggedNode(world, uids, "WorldEnvironment", EditorNodeKind::WorldEnvironment);
                auto &env = world.addComponent<ECS::EnvironmentComponent>(env_e);
                env.hdr_equirect_path = "textures/sky_equirect.hdr";
                env.env_intensity = 1.05f;
                env.show_skybox = true;
                env.ibl_dirty = true;
            }

            // Ground Plane
            {
                ECS::Entity g = createTaggedNode(world, uids, "Ground", EditorNodeKind::MeshInstance3D);
                setEntityPrimitiveMesh(engine, g, "plane", 16.0f, 16);
                auto mat = makeEntityMaterialUnique(engine, g, "StarterGroundMat");
                if (mat)
                {
                    mat->base_color = Math::Color(0.16f, 0.19f, 0.23f, 1.0f);
                    mat->roughness = 0.88f;
                    mat->touch();
                }
                auto &rb = world.addComponent<ECS::RigidBodyComponent>(g);
                rb.type = ECS::BodyType::Static;
                auto &col = world.addComponent<ECS::ColliderComponent>(g);
                col.shape = ECS::ColliderShape::Plane;
            }

            EditorCameraPersistState st;
            st.orbit_target = Math::Vec3(0.0f, 1.0f, 0.0f);
            st.orbit_distance = 8.0f;
            st.orbit_yaw_deg = 24.0f;
            st.orbit_pitch_deg = 18.0f;
            return st;
        }

        EditorCameraPersistState SceneTemplates::buildAuroraShowcase(Engine &engine, UidGenerator &uids)
        {
            EditorCameraPersistState st = buildEmptyStarterScene(engine, uids);
            ECS::World &world = engine.world();

            // Pedestal Cylinder + Golden Torus Crown + Capsule Pillars
            {
                ECS::Entity ped = createTaggedNode(world, uids, "Altar Pedestal", EditorNodeKind::MeshInstance3D, Math::Vec3(0.0f, 0.35f, 0.0f));
                setEntityPrimitiveMesh(engine, ped, "cylinder", 1.8f, 36);
                if (auto *tc = world.getComponent<ECS::TransformComponent>(ped))
                    tc->setScale(Math::Vec3(1.2f, 0.4f, 1.2f));
                if (auto mat = makeEntityMaterialUnique(engine, ped, "AltarStoneMat"))
                {
                    mat->base_color = Math::Color(0.22f, 0.25f, 0.31f, 1.0f);
                    mat->roughness = 0.45f;
                    mat->metallic = 0.25f;
                    mat->setTexture(Render::TextureSlot::BaseColor, "textures/checker_albedo.png");
                    mat->setTexture(Render::TextureSlot::Normal, "textures/panel_normal.png");
                    mat->touch();
                }

                ECS::Entity ring = createTaggedNode(world, uids, "Gyro Torus", EditorNodeKind::MeshInstance3D, Math::Vec3(0.0f, 1.65f, 0.0f));
                setEntityPrimitiveMesh(engine, ring, "torus", 1.15f, 36);
                if (auto mat = makeEntityMaterialUnique(engine, ring, "GyroGoldMat"))
                {
                    mat->base_color = Math::Color(0.96f, 0.76f, 0.34f, 1.0f);
                    mat->metallic = 0.92f;
                    mat->roughness = 0.18f;
                    mat->emissive = Math::Color(0.35f, 0.20f, 0.04f, 1.0f);
                    mat->emissive_strength = 1.4f;
                    mat->touch();
                }
                if (auto *m = metaOf(world, ring))
                {
                    m->motion.enabled = true;
                    m->motion.center = Math::Vec3(0.0f, 1.65f, 0.0f);
                    m->motion.radius_x = 0.0f;
                    m->motion.bob_amplitude = 0.12f;
                    m->motion.bob_speed = 1.6f;
                    m->motion.yaw_deg_per_sec = 42.0f;
                }
            }

            // Two Capsule Obelisks + Warm Point Light
            for (int i = 0; i < 2; ++i)
            {
                const float sx = (i == 0) ? -2.6f : 2.6f;
                ECS::Entity cap = createTaggedNode(world, uids, i == 0 ? "Obelisk West" : "Obelisk East",
                                                   EditorNodeKind::MeshInstance3D, Math::Vec3(sx, 1.15f, -1.2f));
                setEntityPrimitiveMesh(engine, cap, "capsule", 1.0f, 28);
                if (auto *tc = world.getComponent<ECS::TransformComponent>(cap))
                    tc->setScale(Math::Vec3(0.55f, 1.35f, 0.55f));
                if (auto mat = makeEntityMaterialUnique(engine, cap, i == 0 ? "ObeliskMatW" : "ObeliskMatE"))
                {
                    mat->base_color = Math::Color(0.30f, 0.36f, 0.46f, 1.0f);
                    mat->metallic = 0.6f;
                    mat->roughness = 0.32f;
                    mat->touch();
                }
            }

            {
                ECS::Entity core_fire = createTaggedNode(world, uids, "Ember Core Plume", EditorNodeKind::ParticleEmitter3D, Math::Vec3(0.0f, 0.62f, 0.0f));
                ECS::ParticleEmitterComponent pe;
                Particles::applyPreset(pe, Particles::ParticlePreset::Fire);
                pe.texture = "textures/particle_soft.png";
                pe.emission_rate = 95.0f;
                pe.prewarm = 0.6f;
                world.addComponent<ECS::ParticleEmitterComponent>(core_fire, pe);

                ECS::Entity magic_orb = createTaggedNode(world, uids, "Aurora Orbit Sparks", EditorNodeKind::ParticleEmitter3D, Math::Vec3(1.8f, 1.35f, 0.0f));
                ECS::ParticleEmitterComponent pm;
                Particles::applyPreset(pm, Particles::ParticlePreset::Magic);
                pm.texture = "textures/particle_soft.png";
                pm.prewarm = 0.5f;
                world.addComponent<ECS::ParticleEmitterComponent>(magic_orb, pm);
                if (auto *m = metaOf(world, magic_orb))
                {
                    m->motion.enabled = true;
                    m->motion.center = Math::Vec3(0.0f, 1.35f, 0.0f);
                    m->motion.radius_x = 2.0f;
                    m->motion.radius_z = 2.0f;
                    m->motion.angular_speed = 1.15f;
                    m->motion.bob_amplitude = 0.22f;
                    m->motion.bob_speed = 2.2f;
                }
            }

            {
                ECS::Entity pt = createTaggedNode(world, uids, "Ember Warm Light", EditorNodeKind::OmniLight3D, Math::Vec3(0.0f, 2.2f, 0.4f));
                auto &l = world.addComponent<ECS::LightComponent>(pt);
                l.type = ECS::LightType::Point;
                l.color = Math::Color(1.0f, 0.62f, 0.24f, 1.0f);
                l.intensity = 7.5f;
                l.range = 10.0f;
            }

            // 2D CanvasItem HUD Title (validates mixed 2D + 3D workflow & .gpkg export!)
            {
                ECS::Entity hud = createTaggedNode(world, uids, "HUD Studio Banner", EditorNodeKind::Label2D);
                if (auto *m = metaOf(world, hud))
                {
                    m->canvas_pos = Math::Vec2(32.0f, 28.0f);
                    m->canvas_size = Math::Vec2(360.0f, 36.0f);
                    m->canvas_text = "Aurora Ember Studio (3D + 2D Hybrid)";
                    m->canvas_font_size = 22.0f;
                    m->canvas_color = Math::Color(0.82f, 0.92f, 1.0f, 0.92f);
                }
            }

            st.orbit_target = Math::Vec3(0.0f, 1.3f, 0.0f);
            st.orbit_distance = 8.4f;
            st.orbit_yaw_deg = 26.0f;
            st.orbit_pitch_deg = 19.0f;
            return st;
        }

        EditorCameraPersistState SceneTemplates::buildOriginalParticlesReplica(Engine &engine,
                                                                               UidGenerator &uids,
                                                                               const std::string &asset_root)
        {
            resetSceneClean(engine, uids);
            ECS::World &world = engine.world();

            // Match `GenesisDemo::buildParticleScene()` render settings
            auto &rsettings = engine.render().settings();
            rsettings.ambient_intensity = 1.15f;
            rsettings.draw_text_components = true;

            // 1. MainCamera (exact match to `buildMinimalRig` + `buildParticleScene`)
            {
                const float yaw_r = Math::toRadians(22.0f);
                const float pitch_r = Math::toRadians(18.0f);
                const Math::Vec3 target(0.0f, 1.2f, 0.0f);
                const float dist = 9.0f;
                const Math::Vec3 eye = target + Math::Vec3(
                    std::cos(pitch_r) * std::sin(yaw_r) * dist,
                    std::sin(pitch_r) * dist,
                    std::cos(pitch_r) * std::cos(yaw_r) * dist);

                ECS::Entity cam_e = createTaggedNode(world, uids, "MainCamera", EditorNodeKind::Camera3D, eye);
                if (auto *tc = world.getComponent<ECS::TransformComponent>(cam_e))
                {
                    tc->rotation = Math::Quat::lookRotation(Math::normalize(target - eye), Math::Vec3(0.0f, 1.0f, 0.0f));
                    tc->local_dirty = true;
                }
                auto &cam = world.addComponent<ECS::CameraComponent>(cam_e);
                cam.fov_degrees = 55.0f;
                cam.far_plane = 300.0f;
                cam.active = true;

                auto &ctrl = world.addComponent<ECS::CameraControllerComponent>(cam_e);
                ctrl.mode = ECS::CameraControllerComponent::Mode::Orbit;
                ctrl.orbit_target = target;
                ctrl.orbit_distance = dist;
                ctrl.orbit_yaw_degrees = 22.0f;
                ctrl.orbit_pitch_degrees = 18.0f;
            }

            // 2. Sun (elevation 45 deg, azimuth 35 deg, intensity 4.0, warm white)
            {
                ECS::Entity sun_e = createTaggedNode(world, uids, "Sun", EditorNodeKind::DirectionalLight3D, Math::Vec3(0.0f, 6.0f, 0.0f));
                const float el = Math::toRadians(45.0f), az = Math::toRadians(35.0f);
                const Math::Vec3 dir(std::cos(el) * std::sin(az), -std::sin(el), std::cos(el) * std::cos(az));
                if (auto *tc = world.getComponent<ECS::TransformComponent>(sun_e))
                {
                    tc->rotation = Math::Quat::lookRotation(dir, Math::Vec3(0.0f, 1.0f, 0.0f));
                    tc->local_dirty = true;
                }
                auto &l = world.addComponent<ECS::LightComponent>(sun_e);
                l.type = ECS::LightType::Directional;
                l.intensity = 4.0f;
                l.color = Math::Color(1.0f, 0.96f, 0.90f, 1.0f);
            }

            // 3. Environment (`textures/sky_equirect.hdr`)
            {
                ECS::Entity env_e = createTaggedNode(world, uids, "Environment", EditorNodeKind::WorldEnvironment);
                auto &env = world.addComponent<ECS::EnvironmentComponent>(env_e);
                const std::string hdr_phys = ResourceIO::joinPath(asset_root, "textures/sky_equirect.hdr");
                env.hdr_equirect_path = ResourceIO::fileExists(hdr_phys) ? "textures/sky_equirect.hdr" : "";
                env.env_intensity = 1.0f;
                env.show_skybox = true;
                env.ibl_dirty = true;
            }

            // 4. Particle Ground (20x20 Plane + Static Plane Collider)
            {
                ECS::Entity ground = createTaggedNode(world, uids, "Particle Ground", EditorNodeKind::MeshInstance3D, Math::Vec3(0.0f));
                setEntityPrimitiveMesh(engine, ground, "plane", 20.0f, 16);
                if (auto mat = makeEntityMaterialUnique(engine, ground, "Particle ground"))
                {
                    mat->base_color = Math::Color(0.12f, 0.15f, 0.19f, 1.0f);
                    mat->roughness = 0.92f;
                    mat->metallic = 0.0f;
                    mat->touch();
                }
                ECS::RigidBodyComponent rb;
                rb.type = ECS::BodyType::Static;
                world.addComponent<ECS::RigidBodyComponent>(ground, rb);
                ECS::ColliderComponent col;
                col.shape = ECS::ColliderShape::Plane;
                world.addComponent<ECS::ColliderComponent>(ground, col);
            }

            // 5. Two Particle Occlusion Pillars (`Particle Occluder 0` & `Particle Occluder 1`)
            for (int i = 0; i < 2; ++i)
            {
                const Math::Vec3 pos(i ? 0.9f : -0.9f, 0.9f, i ? -0.4f : 0.3f);
                ECS::Entity pillar = createTaggedNode(world, uids, "Particle Occluder " + std::to_string(i),
                                                      EditorNodeKind::MeshInstance3D, pos);
                setEntityPrimitiveMesh(engine, pillar, "box", 1.0f, 16);
                if (auto *tc = world.getComponent<ECS::TransformComponent>(pillar))
                    tc->setScale(Math::Vec3(0.45f, 1.8f, 0.45f));
                if (auto mat = makeEntityMaterialUnique(engine, pillar, "Particle occlusion pillar " + std::to_string(i)))
                {
                    mat->base_color = Math::Color(0.32f, 0.36f, 0.42f, 1.0f);
                    mat->roughness = 0.70f;
                    mat->metallic = 0.0f;
                    mat->touch();
                }
                ECS::RigidBodyComponent rb;
                rb.type = ECS::BodyType::Static;
                world.addComponent<ECS::RigidBodyComponent>(pillar, rb);
                ECS::ColliderComponent col;
                col.shape = ECS::ColliderShape::Box;
                col.half_extents = Math::Vec3(0.5f);
                world.addComponent<ECS::ColliderComponent>(pillar, col);
            }

            const std::string soft_tex = "textures/particle_soft.png";

            // 6. Particle Fountain (-2.2, 0.12, 0.0) + 3D SDF Label "collision + additive"
            {
                ECS::Entity e = createTaggedNode(world, uids, "Particle Fountain",
                                                 EditorNodeKind::ParticleEmitter3D, Math::Vec3(-2.2f, 0.12f, 0.0f));
                ECS::ParticleEmitterComponent fountain;
                fountain.capacity = 1400;
                fountain.emission_rate = 150.0f;
                fountain.shape = ECS::EmissionShape::Cone;
                fountain.shape_radius = 0.08f;
                fountain.shape_angle = 32.0f;
                fountain.lifetime_min = 1.6f;
                fountain.lifetime_max = 2.8f;
                fountain.speed_min = 2.8f;
                fountain.speed_max = 4.8f;
                fountain.gravity = Math::Vec3(0.0f, -4.6f, 0.0f);
                fountain.damping = 0.08f;
                fountain.base_size = 0.16f;
                fountain.texture = soft_tex;
                fountain.blend_mode = ECS::BlendMode::Additive;
                fountain.additive = true;
                fountain.color_gradient = {
                    {0.0f,  {1.0f, 0.75f, 0.25f, 0.95f}},
                    {0.55f, {1.0f, 0.25f, 0.05f, 0.75f}},
                    {1.0f,  {0.5f, 0.02f, 0.01f, 0.0f}},
                };
                fountain.size_curve = {{0.0f, 0.65f}, {0.25f, 1.0f}, {1.0f, 0.05f}};
                fountain.collision_enabled = true;
                fountain.collision_radius = 0.035f;
                fountain.bounce = 0.38f;
                fountain.friction = 0.18f;
                fountain.seed = 1337;
                fountain.prewarm = 0.45f;
                world.addComponent<ECS::ParticleEmitterComponent>(e, fountain);

                ECS::TextComponent lbl;
                lbl.text = "collision + additive";
                lbl.size = 0.20f;
                lbl.color = Math::Color(1.0f, 0.65f, 0.25f, 1.0f);
                lbl.offset = Math::Vec3(0.0f, 2.5f, 0.0f);
                lbl.outline = 0.18f;
                lbl.outline_color = Math::Color(0.0f, 0.0f, 0.0f, 0.85f);
                world.addComponent<ECS::TextComponent>(e, lbl);
            }

            // 7. Particle One Shot (0.0, 1.2, -1.7)
            {
                ECS::Entity e = createTaggedNode(world, uids, "Particle One Shot",
                                                 EditorNodeKind::ParticleEmitter3D, Math::Vec3(0.0f, 1.2f, -1.7f));
                ECS::ParticleEmitterComponent burst;
                burst.capacity = 128;
                burst.one_shot = true;
                burst.emission_rate = 0.0f;
                burst.shape = ECS::EmissionShape::SphereSurface;
                burst.shape_radius = 0.12f;
                burst.lifetime_min = 0.8f;
                burst.lifetime_max = 1.4f;
                burst.speed_min = 1.5f;
                burst.speed_max = 3.2f;
                burst.direction = Math::Vec3(0.0f, 1.0f, 0.0f);
                burst.spread = 180.0f;
                burst.gravity = Math::Vec3(0.0f, -1.8f, 0.0f);
                burst.base_size = 0.13f;
                burst.texture = soft_tex;
                burst.color_gradient = {
                    {0.0f, {0.20f, 0.90f, 1.0f, 1.0f}},
                    {1.0f, {0.05f, 0.10f, 0.8f, 0.0f}},
                };
                burst.size_curve = {{0.0f, 1.0f}, {1.0f, 0.0f}};
                burst.seed = 77;
                world.addComponent<ECS::ParticleEmitterComponent>(e, burst);
            }

            // 8. Particle Moving Local (2.0, 1.0, 0.0) + exact sine motion + 3D SDF Label "local-space follower"
            {
                ECS::Entity e = createTaggedNode(world, uids, "Particle Moving Local",
                                                 EditorNodeKind::ParticleEmitter3D, Math::Vec3(2.0f, 1.0f, 0.0f));
                ECS::ParticleEmitterComponent local;
                local.capacity = 400;
                local.emission_rate = 65.0f;
                local.shape = ECS::EmissionShape::Box;
                local.shape_extents = Math::Vec3(0.12f);
                local.local_coords = true;
                local.lifetime_min = 1.8f;
                local.lifetime_max = 1.8f;
                local.speed_min = 0.15f;
                local.speed_max = 0.45f;
                local.direction = Math::Vec3(0.0f, 1.0f, 0.0f);
                local.spread = 45.0f;
                local.base_size = 0.10f;
                local.texture = soft_tex;
                local.color_gradient = {
                    {0.0f, {0.85f, 0.35f, 1.0f, 0.90f}},
                    {1.0f, {0.20f, 0.05f, 0.60f, 0.0f}},
                };
                local.size_curve = {{0.0f, 1.0f}, {1.0f, 0.0f}};
                local.seed = 912;
                world.addComponent<ECS::ParticleEmitterComponent>(e, local);

                ECS::TextComponent lbl;
                lbl.text = "local-space follower";
                lbl.size = 0.20f;
                lbl.color = Math::Color(0.80f, 0.45f, 1.0f, 1.0f);
                lbl.offset = Math::Vec3(0.0f, 1.4f, 0.0f);
                lbl.outline = 0.18f;
                lbl.outline_color = Math::Color(0.0f, 0.0f, 0.0f, 0.85f);
                world.addComponent<ECS::TextComponent>(e, lbl);

                if (auto *m = metaOf(world, e))
                {
                    // Exact match to `2.0 + sin(t * 1.2) * 0.8`, `1.0 + sin(t * 1.7) * 0.2`, `0.0`!
                    m->motion.enabled = true;
                    m->motion.center = Math::Vec3(2.0f, 1.0f, 0.0f);
                    m->motion.radius_x = 0.8f;
                    m->motion.radius_z = 0.0f;
                    m->motion.angular_speed = 1.2f;
                    m->motion.phase = 0.0f;
                    m->motion.bob_amplitude = 0.2f;
                    m->motion.bob_speed = 1.7f;
                    m->motion.bob_phase = 0.0f;
                    m->motion.yaw_deg_per_sec = 0.0f;
                }
            }

            // 9. Particle World Ring (0.0, 2.5, 1.6) + 0.35 rad/s Y-axis spin
            {
                ECS::Entity e = createTaggedNode(world, uids, "Particle World Ring",
                                                 EditorNodeKind::ParticleEmitter3D, Math::Vec3(0.0f, 2.5f, 1.6f));
                ECS::ParticleEmitterComponent world_emitter;
                world_emitter.capacity = 500;
                world_emitter.emission_rate = 80.0f;
                world_emitter.shape = ECS::EmissionShape::Ring;
                world_emitter.shape_radius = 0.55f;
                world_emitter.lifetime_min = 1.0f;
                world_emitter.lifetime_max = 2.0f;
                world_emitter.speed_min = 0.2f;
                world_emitter.speed_max = 0.7f;
                world_emitter.direction = Math::Vec3(0.0f, 1.0f, 0.0f);
                world_emitter.spread = 25.0f;
                world_emitter.base_size = 0.09f;
                world_emitter.texture = soft_tex;
                world_emitter.local_coords = false;
                world_emitter.color_gradient = {
                    {0.0f, {0.35f, 1.0f, 0.55f, 0.85f}},
                    {1.0f, {0.05f, 0.25f, 0.10f, 0.0f}},
                };
                world_emitter.size_curve = {{0.0f, 0.5f}, {0.3f, 1.0f}, {1.0f, 0.0f}};
                world_emitter.seed = 445;
                world.addComponent<ECS::ParticleEmitterComponent>(e, world_emitter);

                if (auto *m = metaOf(world, e))
                {
                    m->motion.enabled = true;
                    m->motion.center = Math::Vec3(0.0f, 2.5f, 1.6f);
                    m->motion.radius_x = 0.0f;
                    m->motion.radius_z = 0.0f;
                    m->motion.bob_amplitude = 0.0f;
                    m->motion.yaw_deg_per_sec = Math::toDegrees(0.35f);
                }
            }

            EditorCameraPersistState st;
            st.orbit_target = Math::Vec3(0.0f, 1.2f, 0.0f);
            st.orbit_distance = 9.0f;
            st.orbit_yaw_deg = 22.0f;
            st.orbit_pitch_deg = 18.0f;
            st.fov_deg = 55.0f;
            return st;
        }

        EditorCameraPersistState SceneTemplates::buildVfxShowcase(Engine &engine,
                                                                  UidGenerator &uids,
                                                                  const std::string & /*asset_root*/)
        {
            resetSceneClean(engine, uids);
            ECS::World &world = engine.world();
            Render::RenderScene &scene = engine.render().scene();
            auto &rs = engine.render().settings();
            rs.ambient_intensity = 0.65f;
            rs.exposure = 1.15f;
            rs.shadows_enabled = true;
            rs.show_skybox = false;
            rs.use_ibl = false;

            {
                ECS::Entity cam = createTaggedNode(world, uids, "MainCamera", EditorNodeKind::Camera3D,
                                                   Math::Vec3(0.0f, 3.6f, 9.8f));
                auto &cc = world.addComponent<ECS::CameraComponent>(cam);
                cc.fov_degrees = 48.0f;
                cc.active = true;
                cc.clear_color = Math::Color(0.03f, 0.04f, 0.06f, 1.0f);
                auto &ctrl = world.addComponent<ECS::CameraControllerComponent>(cam);
                ctrl.mode = ECS::CameraControllerComponent::Mode::Orbit;
                ctrl.orbit_target = Math::Vec3(0.0f, 1.15f, -0.1f);
                ctrl.orbit_distance = 10.2f;
                ctrl.orbit_yaw_degrees = 8.0f;
                ctrl.orbit_pitch_degrees = 19.0f;
            }
            {
                ECS::Entity sun = createTaggedNode(world, uids, "KeyLight", EditorNodeKind::DirectionalLight3D,
                                                   Math::Vec3(4.0f, 8.0f, 5.0f));
                if (auto *tc = world.getComponent<ECS::TransformComponent>(sun))
                {
                    tc->rotation = Math::Quat::fromEulerYXZ(Math::toRadians(28.0f), Math::toRadians(-46.0f), 0.0f);
                    tc->local_dirty = true;
                }
                auto &lc = world.addComponent<ECS::LightComponent>(sun);
                lc.type = ECS::LightType::Directional;
                lc.color = Math::Color(0.82f, 0.88f, 1.0f, 1.0f);
                lc.intensity = 2.4f;
                lc.cast_shadow = true;
            }
            {
                ECS::Entity ground = createTaggedNode(world, uids, "VFX Stage Floor", EditorNodeKind::MeshInstance3D,
                                                      Math::Vec3(0.0f));
                setEntityPrimitiveMesh(engine, ground, "plane", 24.0f, 24);
                if (auto gm = makeEntityMaterialUnique(engine, ground, "VfxStageFloorMat"))
                {
                    gm->base_color = Math::Color(0.07f, 0.09f, 0.12f, 1.0f);
                    gm->roughness = 0.86f;
                    gm->metallic = 0.08f;
                    gm->touch();
                }
                ECS::RigidBodyComponent rb;
                rb.type = ECS::BodyType::Static;
                world.addComponent<ECS::RigidBodyComponent>(ground, rb);
                ECS::ColliderComponent col;
                col.shape = ECS::ColliderShape::Plane;
                world.addComponent<ECS::ColliderComponent>(ground, col);
            }

            auto addStationLabel = [&](const std::string &name, const Math::Vec3 &pos, const std::string &text,
                                       const Math::Color &col) {
                ECS::Entity lbl = createTaggedNode(world, uids, name, EditorNodeKind::Label3D, pos);
                auto &txt = world.addComponent<ECS::TextComponent>(lbl);
                txt.text = text;
                txt.screen_space = false;
                txt.billboard = true;
                txt.size = 0.24f;
                txt.outline = 0.22f;
                txt.color = col;
            };

            // 1. Multi-layer Explosion + Sub-Emitter Smoke + Shockwave Ring
            Particles::instantiateVfxTemplate(world, Particles::VfxTemplate::ExplosionCombo,
                                              ECS::nullEntity(), "VFX_Explosion", Math::Vec3(-3.3f, 0.25f, 0.0f));
            addStationLabel("Label_Explosion", Math::Vec3(-3.3f, 2.35f, 0.0f),
                            "Explosion + Sub-Emitter", Math::Color(1.0f, 0.65f, 0.24f, 1.0f));

            // 2. Campfire (Fire + Smoke + Embers)
            Particles::instantiateVfxTemplate(world, Particles::VfxTemplate::CampfireCombo,
                                              ECS::nullEntity(), "VFX_Campfire", Math::Vec3(-1.1f, 0.08f, -0.35f));
            addStationLabel("Label_Campfire", Math::Vec3(-1.1f, 2.35f, -0.35f),
                            "Fire + Smoke + Embers", Math::Color(1.0f, 0.48f, 0.18f, 1.0f));

            // 3. Skill Nova (Horizontal Ring + Swirling Arcane Vortex with Particle Trails)
            Particles::instantiateVfxTemplate(world, Particles::VfxTemplate::SkillNovaCombo,
                                              ECS::nullEntity(), "VFX_SkillNova", Math::Vec3(1.1f, 0.08f, -0.25f));
            addStationLabel("Label_SkillNova", Math::Vec3(1.1f, 2.35f, -0.25f),
                            "Skill Nova + Vortex", Math::Color(0.45f, 0.90f, 1.0f, 1.0f));

            // 4. Orbiting Comet (Entity TrailRenderer3D + Particle Ribbon Trails)
            auto comet = Particles::instantiateVfxTemplate(world, Particles::VfxTemplate::CometTrailCombo,
                                                           ECS::nullEntity(), "VFX_CometTrail", Math::Vec3(3.3f, 1.35f, 0.0f));
            ensureWorldEditorMeta(world, uids);
            if (comet.root.valid())
            {
                if (auto *m = metaOf(world, comet.root))
                {
                    m->motion.enabled = true;
                    m->motion.center = Math::Vec3(3.3f, 1.25f, 0.0f);
                    m->motion.radius_x = 0.72f;
                    m->motion.radius_z = 0.72f;
                    m->motion.angular_speed = 2.6f;
                    m->motion.bob_amplitude = 0.35f;
                    m->motion.bob_speed = 2.1f;
                    m->motion.yaw_deg_per_sec = 120.0f;
                }
            }
            addStationLabel("Label_Comet", Math::Vec3(3.3f, 2.35f, 0.0f),
                            "Ribbon Trail + Comet", Math::Color(0.55f, 0.95f, 1.0f, 1.0f));

            EditorCameraPersistState st;
            st.orbit_target = Math::Vec3(0.0f, 1.15f, -0.1f);
            st.orbit_distance = 10.2f;
            st.orbit_yaw_deg = 8.0f;
            st.orbit_pitch_deg = 19.0f;
            st.fov_deg = 48.0f;
            return st;
        }

        EditorCameraPersistState SceneTemplates::buildAnimationShowcase(Engine &engine,
                                                                        UidGenerator &uids,
                                                                        const std::string &asset_root)
        {
            resetSceneClean(engine, uids);
            ECS::World &world = engine.world();
            auto &rs = engine.render().settings();
            rs.ambient_intensity = 0.72f;
            rs.exposure = 1.12f;
            rs.shadows_enabled = true;
            rs.show_skybox = false;
            rs.use_ibl = false;

            {
                ECS::Entity cam = createTaggedNode(world, uids, "MainCamera", EditorNodeKind::Camera3D,
                                                   Math::Vec3(0.9f, 2.4f, 5.2f));
                auto &cc = world.addComponent<ECS::CameraComponent>(cam);
                cc.fov_degrees = 45.0f;
                cc.active = true;
                cc.clear_color = Math::Color(0.05f, 0.07f, 0.10f, 1.0f);
                auto &ctrl = world.addComponent<ECS::CameraControllerComponent>(cam);
                ctrl.mode = ECS::CameraControllerComponent::Mode::Orbit;
                ctrl.orbit_target = Math::Vec3(0.0f, 1.05f, 0.0f);
                ctrl.orbit_distance = 6.2f;
                ctrl.orbit_yaw_degrees = 8.0f;
                ctrl.orbit_pitch_degrees = 15.0f;
            }
            {
                ECS::Entity sun = createTaggedNode(world, uids, "KeyLight", EditorNodeKind::DirectionalLight3D,
                                                   Math::Vec3(4.0f, 7.0f, 5.0f));
                if (auto *tc = world.getComponent<ECS::TransformComponent>(sun))
                {
                    tc->rotation = Math::Quat::fromEulerYXZ(Math::toRadians(32.0f), Math::toRadians(-46.0f), 0.0f);
                    tc->local_dirty = true;
                }
                auto &lt = world.addComponent<ECS::LightComponent>(sun);
                lt.type = ECS::LightType::Directional;
                lt.color = Math::Color(1.0f, 0.96f, 0.90f, 1.0f);
                lt.intensity = 2.6f;
                lt.cast_shadow = true;
            }
            {
                ECS::Entity rim = createTaggedNode(world, uids, "RimLight", EditorNodeKind::OmniLight3D,
                                                   Math::Vec3(-2.6f, 2.8f, -2.2f));
                auto &lt = world.addComponent<ECS::LightComponent>(rim);
                lt.type = ECS::LightType::Point;
                lt.color = Math::Color(0.36f, 0.76f, 1.0f, 1.0f);
                lt.intensity = 4.5f;
                lt.range = 10.0f;
            }
            {
                ECS::Entity floor = createTaggedNode(world, uids, "StageFloor", EditorNodeKind::MeshInstance3D,
                                                     Math::Vec3(0.0f, 0.0f, 0.0f));
                setEntityPrimitiveMesh(engine, floor, "plane", 14.0f, 2);
                if (auto gm = makeEntityMaterialUnique(engine, floor, "AnimStageFloorMat"))
                {
                    gm->base_color = Math::Color(0.11f, 0.14f, 0.19f, 1.0f);
                    gm->roughness = 0.76f;
                    gm->metallic = 0.08f;
                    gm->touch();
                }
            }

            auto addLabel = [&](const std::string &name, const Math::Vec3 &pos, const std::string &text,
                                const Math::Color &col) {
                ECS::Entity lbl = createTaggedNode(world, uids, name, EditorNodeKind::Label3D, pos);
                auto &txt = world.addComponent<ECS::TextComponent>(lbl);
                txt.text = text;
                txt.screen_space = false;
                txt.billboard = true;
                txt.size = 0.22f;
                txt.outline = 0.22f;
                txt.color = col;
            };

            const std::string humanoid_path = engine.hasAssets()
                ? std::string("models/genesis_humanoid.glb")
                : ResourceIO::joinPath(asset_root, "models/genesis_humanoid.glb");
            // Character A: StateMachine (Locomotion BS1D + Wave + Death + Upper-Body Bone Mask + Events)
            ECS::Entity hero_sm = createTaggedNode(world, uids, "Hero_StateMachine", EditorNodeKind::MeshInstance3D,
                                                   Math::Vec3(-1.6f, 0.0f, 0.0f));
            if (setEntityModelMesh(engine, hero_sm, humanoid_path, false))
            {
                Animation::SkeletonSystem::initializeSkeleton(world, hero_sm);
                if (engine.hasAnimation()) engine.animation().setupModel(world, hero_sm);
                AnimationEditor::applyLocomotionPreset(engine, hero_sm, true);
                if (auto *at = world.getComponent<ECS::AnimationTreeComponent>(hero_sm))
                {
                    at->tree.graph_asset = "animations/humanoid_locomotion.animgraph.json";
                    at->tree.setParameter("speed", 0.55f);
                }
            }
            addLabel("Label_StateMachine", Math::Vec3(-1.6f, 2.45f, 0.0f),
                     "StateMachine + Mask", Math::Color(0.45f, 0.96f, 0.72f, 1.0f));

            // Character B: BlendSpace 2D (Directional Move X / Move Y)
            ECS::Entity hero_bs2 = createTaggedNode(world, uids, "Hero_BlendSpace2D", EditorNodeKind::MeshInstance3D,
                                                    Math::Vec3(1.6f, 0.0f, 0.0f));
            if (setEntityModelMesh(engine, hero_bs2, humanoid_path, false))
            {
                Animation::SkeletonSystem::initializeSkeleton(world, hero_bs2);
                if (engine.hasAnimation()) engine.animation().setupModel(world, hero_bs2);
                AnimationEditor::applyBlendSpace2DPreset(engine, hero_bs2);
            }
            addLabel("Label_BlendSpace2D", Math::Vec3(1.6f, 2.45f, 0.0f),
                     "BlendSpace 2D (XY)", Math::Color(0.45f, 0.85f, 1.0f, 1.0f));

            EditorCameraPersistState st;
            st.orbit_target = Math::Vec3(0.0f, 1.05f, 0.0f);
            st.orbit_distance = 6.2f;
            st.orbit_yaw_deg = 8.0f;
            st.orbit_pitch_deg = 15.0f;
            st.fov_deg = 45.0f;
            return st;
        }

        EditorCameraPersistState SceneTemplates::buildNavBtShowcase(Engine &engine,
                                                                    UidGenerator &uids,
                                                                    const std::string &asset_root)
        {
            resetSceneClean(engine, uids);
            ECS::World &world = engine.world();
            auto &rs = engine.render().settings();
            rs.ambient_intensity = 0.72f;
            rs.exposure = 1.12f;
            rs.shadows_enabled = true;
            rs.show_skybox = false;
            rs.use_ibl = false;

            {
                ECS::Entity cam = createTaggedNode(world, uids, "MainCamera", EditorNodeKind::Camera3D,
                                                   Math::Vec3(0.0f, 10.5f, 12.5f));
                auto &cc = world.addComponent<ECS::CameraComponent>(cam);
                cc.fov_degrees = 46.0f;
                cc.active = true;
                cc.clear_color = Math::Color(0.04f, 0.06f, 0.09f, 1.0f);
                auto &ctrl = world.addComponent<ECS::CameraControllerComponent>(cam);
                ctrl.mode = ECS::CameraControllerComponent::Mode::Orbit;
                ctrl.orbit_target = Math::Vec3(0.0f, 0.6f, 0.0f);
                ctrl.orbit_distance = 16.5f;
                ctrl.orbit_yaw_degrees = 14.0f;
                ctrl.orbit_pitch_degrees = 38.0f;
            }
            {
                ECS::Entity sun = createTaggedNode(world, uids, "KeyLight", EditorNodeKind::DirectionalLight3D,
                                                   Math::Vec3(6.0f, 11.0f, 7.0f));
                if (auto *tc = world.getComponent<ECS::TransformComponent>(sun))
                {
                    tc->rotation = Math::Quat::fromEulerYXZ(Math::toRadians(30.0f), Math::toRadians(-50.0f), 0.0f);
                    tc->local_dirty = true;
                }
                auto &lt = world.addComponent<ECS::LightComponent>(sun);
                lt.type = ECS::LightType::Directional;
                lt.color = Math::Color(1.0f, 0.96f, 0.90f, 1.0f);
                lt.intensity = 2.6f;
                lt.cast_shadow = true;
            }
            {
                ECS::Entity floor = createTaggedNode(world, uids, "ArenaFloor", EditorNodeKind::MeshInstance3D, Math::Vec3(0.0f));
                setEntityPrimitiveMesh(engine, floor, "plane", 18.0f, 18);
                if (auto m = makeEntityMaterialUnique(engine, floor, "NavArenaFloorMat"))
                {
                    m->base_color = Math::Color(0.11f, 0.14f, 0.19f, 1.0f);
                    m->roughness = 0.82f;
                    m->metallic = 0.08f;
                    m->touch();
                }
            }
            auto addWall = [&](const std::string &name, const Math::Vec3 &pos, const Math::Vec3 &scale, const Math::Color &col) {
                ECS::Entity w = createTaggedNode(world, uids, name, EditorNodeKind::MeshInstance3D, pos);
                setEntityPrimitiveMesh(engine, w, "box", 1.0f, 1);
                if (auto *tc = world.getComponent<ECS::TransformComponent>(w)) { tc->scale = scale; tc->local_dirty = true; }
                if (auto m = makeEntityMaterialUnique(engine, w, name + "Mat"))
                {
                    m->base_color = col;
                    m->roughness = 0.55f;
                    m->metallic = 0.15f;
                    m->touch();
                }
                return w;
            };
            addWall("Wall_NorthLeft",  Math::Vec3(-3.8f, 0.75f,  0.0f), Math::Vec3(4.2f, 1.5f, 0.8f), Math::Color(0.24f, 0.30f, 0.40f, 1.0f));
            addWall("Wall_NorthRight", Math::Vec3( 3.8f, 0.75f,  0.0f), Math::Vec3(4.2f, 1.5f, 0.8f), Math::Color(0.24f, 0.30f, 0.40f, 1.0f));
            addWall("Wall_PillarSW",   Math::Vec3(-4.2f, 0.75f,  3.8f), Math::Vec3(1.6f, 1.5f, 1.6f), Math::Color(0.28f, 0.34f, 0.44f, 1.0f));
            addWall("Wall_PillarNE",   Math::Vec3( 4.2f, 0.75f, -3.8f), Math::Vec3(1.6f, 1.5f, 1.6f), Math::Color(0.28f, 0.34f, 0.44f, 1.0f));

            // Dynamic Gate in center choke point
            ECS::Entity gate = addWall("DynamicGate", Math::Vec3(0.0f, 0.85f, 0.0f), Math::Vec3(3.2f, 1.7f, 0.65f),
                                       Math::Color(0.92f, 0.46f, 0.16f, 1.0f));
            {
                ECS::NavObstacleComponent obs;
                obs.shape = ECS::NavObstacleShape::Box;
                obs.half_extents = Math::Vec3(0.5f, 0.5f, 0.5f); // scaled by tc->scale
                obs.carve = true;
                world.addComponent<ECS::NavObstacleComponent>(gate, obs);
            }

            // NavMesh Volume
            {
                ECS::Entity nv = createTaggedNode(world, uids, "NavMeshVolume", EditorNodeKind::Node3D, Math::Vec3(0.0f));
                ECS::NavMeshVolumeComponent nm;
                nm.settings.cell_size = 0.45f;
                nm.settings.agent_radius = 0.38f;
                nm.settings.bounds_min = Math::Vec3(-8.5f, -1.0f, -8.5f);
                nm.settings.bounds_max = Math::Vec3(8.5f, 4.0f, 8.5f);
                nm.settings.auto_bounds = false;
                nm.debug_draw = true;
                world.addComponent<ECS::NavMeshVolumeComponent>(nv, nm);
            }

            // Target Beacon
            {
                ECS::Entity beacon = createTaggedNode(world, uids, "TargetBeacon", EditorNodeKind::MeshInstance3D,
                                                      Math::Vec3(5.6f, 0.55f, 4.6f));
                setEntityPrimitiveMesh(engine, beacon, "sphere", 0.45f, 20);
                if (auto m = makeEntityMaterialUnique(engine, beacon, "TargetBeaconMat"))
                {
                    m->base_color = Math::Color(0.22f, 0.92f, 1.0f, 1.0f);
                    m->emissive = Math::Color(0.18f, 0.78f, 0.95f, 1.0f);
                    m->emissive_strength = 1.6f;
                    m->touch();
                }
            }

            const std::string humanoid_path = engine.hasAssets()
                ? std::string("models/genesis_humanoid.glb")
                : ResourceIO::joinPath(asset_root, "models/genesis_humanoid.glb");
            auto spawnAgent = [&](const std::string &name, const Math::Vec3 &pos, float speed) {
                ECS::Entity e = createTaggedNode(world, uids, name, EditorNodeKind::MeshInstance3D, pos);
                if (setEntityModelMesh(engine, e, humanoid_path, false))
                {
                    Animation::SkeletonSystem::initializeSkeleton(world, e);
                    if (engine.hasAnimation()) engine.animation().setupModel(world, e);
                    AnimationEditor::applyLocomotionPreset(engine, e, false);
                }
                ECS::NavAgentComponent ag;
                ag.max_speed = speed;
                ag.avoidance_enabled = true;
                ag.sync_animation_speed = true;
                ag.debug_draw = true;
                world.addComponent<ECS::NavAgentComponent>(e, ag);
                return e;
            };

            ECS::Entity g1 = spawnAgent("Guard_Alpha", Math::Vec3(-6.2f, 0.0f, -4.5f), 3.1f);
            NavBtEditor::applyPatrolGuardPreset(engine, g1, {{-6.2f, 0.0f, -4.5f}, {0.5f, 0.0f, -5.2f}, {-6.5f, 0.0f, 4.8f}}, "TargetBeacon");

            ECS::Entity g2 = spawnAgent("Guard_Beta", Math::Vec3(6.2f, 0.0f, -5.0f), 2.9f);
            NavBtEditor::applyPatrolGuardPreset(engine, g2, {{6.2f, 0.0f, -5.0f}, {6.4f, 0.0f, 4.8f}, {-0.5f, 0.0f, 5.2f}}, "TargetBeacon");

            ECS::Entity ch = spawnAgent("Chaser_Gamma", Math::Vec3(-5.5f, 0.0f, -5.5f), 3.5f);
            NavBtEditor::applyChaserPreset(engine, ch, "TargetBeacon");

            if (engine.hasNavigation()) engine.navigation().bakeNavMesh(world);

            EditorCameraPersistState st;
            st.orbit_target = Math::Vec3(0.0f, 0.6f, 0.0f);
            st.orbit_distance = 16.5f;
            st.orbit_yaw_deg = 14.0f;
            st.orbit_pitch_deg = 38.0f;
            st.fov_deg = 46.0f;
            return st;
        }

        EditorCameraPersistState SceneTemplates::buildAudioShowcase(Engine &engine,
                                                                    UidGenerator &uids,
                                                                    const std::string &asset_root)
        {
            const std::string scene_path = ResourceIO::joinPath(asset_root, "scenes/audio_spatial_studio.scene.json");
            EditorCameraPersistState st;
            st.orbit_target = Math::Vec3(0.0f, 1.4f, -0.8f);
            st.orbit_distance = 13.5f;
            st.orbit_yaw_deg = 22.0f;
            st.orbit_pitch_deg = 26.0f;
            st.fov_deg = 48.0f;

            if (ResourceIO::fileExists(scene_path))
            {
                std::string name;
                EditorCameraPersistState loaded_cam;
                if (SceneIoBridge::loadSceneFromFile(engine, scene_path, asset_root, uids, &name, &loaded_cam))
                {
                    return st;
                }
            }

            // Minimal procedural fallback if scene file is absent in custom workspace
            resetSceneClean(engine, uids);
            auto &world = engine.world();
            ECS::Entity cam = createTaggedNode(world, uids, "MainCamera", EditorNodeKind::Camera3D,
                                               Math::Vec3(0.0f, 3.2f, 9.5f));
            auto &c = world.addComponent<ECS::CameraComponent>(cam);
            c.active = true;
            c.fov_degrees = 48.0f;
            world.addComponent<ECS::AudioListener3DComponent>(cam);

            ECS::Entity zone = createTaggedNode(world, uids, "HallReverbZone", EditorNodeKind::Node3D,
                                                Math::Vec3(-3.4f, 1.8f, -1.5f));
            ECS::AudioReverbZoneComponent rz;
            rz.shape = Audio::ReverbZoneShape::Box;
            rz.half_extents = Math::Vec3(3.0f, 1.8f, 3.2f);
            rz.blend_distance = 1.5f;
            rz.reverb_bus = "Reverb";
            rz.debug_draw = true;
            world.addComponent<ECS::AudioReverbZoneComponent>(zone, rz);

            ECS::Entity src = createTaggedNode(world, uids, "OrbitingBeacon", EditorNodeKind::MeshInstance3D,
                                               Math::Vec3(-0.4f, 1.6f, -3.2f));
            setEntityPrimitiveMesh(engine, src, "sphere", 0.45f, 24);
            ECS::AudioStreamPlayer3DComponent ap;
            ap.bus = "SFX";
            ap.occlusion_enabled = true;
            ap.emission_angle_enabled = true;
            ap.debug_draw = true;
            ap.autoplay = true;
            ap.loop = true;
            world.addComponent<ECS::AudioStreamPlayer3DComponent>(src, ap);
            return st;
        }
    } // namespace Editor
} // namespace Genesis
