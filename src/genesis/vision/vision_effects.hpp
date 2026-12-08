/*
 * Genesis Render - Vision-driven interactive particle effects.
 *
 * Implements the two required algorithm-driven particle effects across all four
 * RHI backends (OpenGL, Vulkan, Metal, WebGPU) through CommandBuffer 2D batching:
 *   1) Hand Gesture Nebula Field:
 *      - Closed_Fist -> high-stiffness vortex gather into an incandescent core
 *      - Open_Palm   -> shockwave burst & wide luminous nebula spread
 *   2) Facial Expression FX:
 *      - Jaw Open    -> turbulent blackbody flame plume + flying embers from mouth
 *      - Eye Blink   -> SDF musical notes (♪ ♫ ♬) floating from left/right eyes
 */
#ifndef __GENESIS_VISION_EFFECTS_HPP__
#define __GENESIS_VISION_EFFECTS_HPP__

#include "renderer/command_buffer.hpp"
#include "rhi/rhi.hpp"
#include "vision/vision_types.hpp"

#include <cstdint>
#include <random>
#include <vector>

namespace Genesis
{
    namespace Vision
    {
        enum class VisionEffectMode : int
        {
            Gesture = 0, // Hand gesture gather/spread nebula only
            Face = 1,    // Facial mouth-fire + eye-blink musical notes only
            Both = 2,    // Simultaneous hand + face AR stage
        };

        const char *visionEffectModeName(VisionEffectMode mode);

        struct VisionEffectConfig
        {
            VisionEffectMode mode = VisionEffectMode::Both;
            float particle_scale = 1.0f;       // scales particle counts [0.25 .. 2.5]
            float gesture_sensitivity = 1.0f;  // amplifies fist/open response
            float fire_intensity = 1.0f;       // scales flame emission & size
            float note_intensity = 1.0f;       // scales blink note burst count & size
            bool draw_landmarks = true;        // draw 478 face mesh & 21 hand skeleton overlay
            bool mirror_x = false;             // mirror normalized X when displaying selfie camera
        };

        struct ViewportMapping
        {
            float dst_x = 0.0f;
            float dst_y = 0.0f;
            float dst_w = 1280.0f;
            float dst_h = 720.0f;
            bool mirror_x = false;

            Point2 toScreen(float nx, float ny) const
            {
                const float u = mirror_x ? (1.0f - nx) : nx;
                return Point2{dst_x + u * dst_w, dst_y + ny * dst_h};
            }
        };

        class VisionParticleEffects
        {
        public:
            VisionParticleEffects();
            ~VisionParticleEffects();

            VisionParticleEffects(const VisionParticleEffects &) = delete;
            VisionParticleEffects &operator=(const VisionParticleEffects &) = delete;

            // Optional GPU sprite generation (soft glow, flame plume, 2x2 SDF musical note atlas).
            // Safe to skip in pure CPU physics unit tests.
            void ensureGpuResources(RHI::RHIDevice *device);
            void releaseGpuResources(RHI::RHIDevice *device);

            void reset(uint32_t seed = 20261207u);

            VisionEffectConfig &config() { return config_; }
            const VisionEffectConfig &config() const { return config_; }

            // Manual test triggers for interactive UI buttons.
            void triggerManualFist(float duration_sec = 1.2f);
            void triggerManualOpenPalm(float duration_sec = 1.2f);
            void triggerManualFire(float duration_sec = 1.2f);
            void triggerManualBlink(bool left_eye = true, bool right_eye = true);

            // Steps all particle simulations in normalized aspect-corrected coordinates.
            void update(float dt, const VisionResult &vision);

            // Emits batched 2D draw commands (overlays + additive particles + rotated SDF notes).
            void render(Render::CommandBuffer &cb, const VisionResult &vision, const ViewportMapping &view) const;

            // Quantitative inspection hooks for automated tests & telemetry HUD.
            size_t gestureParticleCount() const { return gesture_particles_.size(); }
            size_t activeFireParticleCount() const { return fire_particles_.size(); }
            size_t activeNoteParticleCount() const { return note_particles_.size(); }
            float gestureMeanRadius() const;      // normalized distance from current palm center
            float gestureGatherFactor() const { return gather_blend_; } // 1 = tight fist, 0 = wide open
            float fireMeanVelocityY() const;      // < 0 means rising upward on screen
            uint64_t totalBlinksTriggered() const { return total_blink_bursts_; }

            RHI::RHITexture *softGlowTexture() const { return soft_glow_tex_; }
            RHI::RHITexture *flameTexture() const { return flame_tex_; }
            RHI::RHITexture *noteAtlasTexture() const { return note_atlas_tex_; }

        private:
            struct GestureParticle
            {
                float x = 0.5f, y = 0.5f;
                float vx = 0.0f, vy = 0.0f;
                float orbit_radius = 0.2f; // normalized random seed [0, 1]
                float orbit_angle = 0.0f;
                float angular_speed = 1.0f;
                float size = 0.012f;
                float hue_bias = 0.0f;
            };

            struct FireParticle
            {
                float x = 0.5f, y = 0.6f;
                float vx = 0.0f, vy = -0.3f;
                float age = 0.0f;
                float lifetime = 0.65f;
                float size = 0.03f;
                float seed = 0.0f;
                bool is_spark = false;
            };

            struct NoteParticle
            {
                float x = 0.5f, y = 0.4f;
                float vx = 0.0f, vy = -0.18f;
                float age = 0.0f;
                float lifetime = 1.65f;
                float size = 0.042f;
                float rotation_deg = 0.0f;
                float angular_vel = 0.0f;
                float sway_phase = 0.0f;
                int glyph = 0;      // 0..3 in 2x2 atlas
                bool from_right_eye = false;
            };

            struct ShockRing
            {
                float x = 0.5f, y = 0.5f;
                float radius = 0.02f;
                float max_radius = 0.32f;
                float age = 0.0f;
                float lifetime = 0.55f;
                Math::Color color = Math::Color(0.35f, 0.85f, 1.0f, 1.0f);
            };

            void ensureGesturePool();
            void spawnNoteBurst(float nx, float ny, bool right_eye, float face_scale);
            void renderLandmarksOverlay(Render::CommandBuffer &cb, const VisionResult &vision,
                                        const ViewportMapping &view) const;

            VisionEffectConfig config_;
            std::mt19937 rng_{20261207u};
            float sim_time_ = 0.0f;

            std::vector<GestureParticle> gesture_particles_;
            std::vector<FireParticle> fire_particles_;
            std::vector<NoteParticle> note_particles_;
            std::vector<ShockRing> rings_;

            // Smoothed hand attractor state
            Point2 palm_pos_{0.5f, 0.52f};
            float palm_scale_ = 0.14f;
            float gather_blend_ = 0.35f;   // 0 = spread, 1 = gathered fist
            float prev_gather_target_ = 0.35f;
            float gesture_visibility_ = 0.85f;
            float hand_idle_time_ = 0.0f;

            // Emission accumulators & manual override timers
            float fire_emit_Carry_ = 0.0f;
            float manual_fist_timer_ = 0.0f;
            float manual_open_timer_ = 0.0f;
            float manual_fire_timer_ = 0.0f;
            bool pending_manual_blink_l_ = false;
            bool pending_manual_blink_r_ = false;
            uint64_t total_blink_bursts_ = 0;

            // GPU procedural textures (owned by this instance, freed via releaseGpuResources)
            RHI::RHITexture *soft_glow_tex_ = nullptr;
            RHI::RHITexture *flame_tex_ = nullptr;
            RHI::RHITexture *note_atlas_tex_ = nullptr;
            RHI::RHISampler *linear_sampler_ = nullptr;
        };

    } // namespace Vision
} // namespace Genesis

#endif /* __GENESIS_VISION_EFFECTS_HPP__ */
