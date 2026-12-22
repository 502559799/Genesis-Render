/*
 * Genesis Render Editor - Built-in Scene Templates & 1:1 `3d particles` Replica
 */
#ifndef __GENESIS_EDITOR_CORE_SCENE_TEMPLATES_HPP__
#define __GENESIS_EDITOR_CORE_SCENE_TEMPLATES_HPP__

#include "editor/bridge/scene_io_bridge.hpp"
#include "editor/core/editor_meta.hpp"
#include "engine/engine.hpp"

#include <string>

namespace Genesis
{
    namespace Editor
    {
        class SceneTemplates
        {
        public:
            // Clears `engine.world()` + `engine.render().scene()` safely after GPU waitIdle.
            static void resetSceneClean(Engine &engine, UidGenerator &uids);

            // Minimal clean starter scene (Camera + Sun + Environment + Ground Plane).
            static EditorCameraPersistState buildEmptyStarterScene(Engine &engine, UidGenerator &uids);

            // Rich default editor showcase ("Aurora Ember Studio"): 3D PBR stage +
            // multi-emitter VFX + point lights + 2D HUD overlay (demonstrates mixed 2D+3D!).
            static EditorCameraPersistState buildAuroraShowcase(Engine &engine, UidGenerator &uids);

            // Exact 1:1 replication of `GenesisDemo::buildParticleScene()` (`--scene particles`,
            // `demo/demo_feature_scenes.cpp:107-226`), including:
            //   - MainCamera (Orbit target (0,1.2,0), dist 9.0, yaw 22, pitch 18, fov 55)
            //   - Sun (45 deg elevation, 35 deg azimuth, intensity 4.0) + Environment HDR
            //   - Particle Ground (20x20 plane + Static Plane Collider)
            //   - Particle Occluder 0 & 1 (scaled boxes + Static Box Colliders)
            //   - Particle Fountain (1400 cap, cone 32 deg, additive, world collision + label)
            //   - Particle One Shot (128 cap, sphere surface burst + periodic 2.2s replay burst)
            //   - Particle Moving Local (400 cap, local-space box + sine motion + label)
            //   - Particle World Ring (500 cap, world-space ring + 0.35 rad/s Y-axis spin)
            static EditorCameraPersistState buildOriginalParticlesReplica(Engine &engine,
                                                                          UidGenerator &uids,
                                                                          const std::string &asset_root = "assets");

            // P4-1 Visual VFX Showcase: Explosion + Sub-Emitter, Campfire + Smoke,
            // Skill Nova + Vortex, and Orbiting Comet with TrailRenderer3D.
            static EditorCameraPersistState buildVfxShowcase(Engine &engine,
                                                             UidGenerator &uids,
                                                             const std::string &asset_root = "assets");

            // P4-2 Animation State Machine & BlendSpace Showcase: rigged humanoid with
            // StateMachine (Locomotion BS1D + Wave + Death + Upper-Body Mask + Events)
            // and companion rigged humanoid with BlendSpace 2D.
            static EditorCameraPersistState buildAnimationShowcase(Engine &engine,
                                                                   UidGenerator &uids,
                                                                   const std::string &asset_root = "assets");

            // P4-3 Navigation & Behavior Tree Showcase: maze with NavMesh, dynamic obstacle gate,
            // patrolling/chasing rigged agents with crowd avoidance and AnimationTree speed sync.
            static EditorCameraPersistState buildNavBtShowcase(Engine &engine,
                                                               UidGenerator &uids,
                                                               const std::string &asset_root = "assets");

            // P4-4 Spatial Audio & Audio Mixer Showcase: orbiting 3D Doppler + occlusion
            // emitter, toggleable acoustic barrier wall, Hall AudioReverbZone, AudioReactive
            // spectrum particle pillars, and 6-bus spatial_studio.bus.json with snapshots/ducking.
            static EditorCameraPersistState buildAudioShowcase(Engine &engine,
                                                               UidGenerator &uids,
                                                               const std::string &asset_root = "assets");
        };

    } // namespace Editor
} // namespace Genesis

#endif /* __GENESIS_EDITOR_CORE_SCENE_TEMPLATES_HPP__ */
