/*
 * Genesis Render - Vision-driven interactive particle effects implementation.
 */
#include "vision/vision_effects.hpp"

#include <algorithm>
#include <cmath>

namespace Genesis
{
    namespace Vision
    {
        namespace
        {
            constexpr float kPi = 3.14159265358979323846f;

            float saturate(float v) { return std::max(0.0f, std::min(1.0f, v)); }
            float smoothstep(float a, float b, float x)
            {
                if (a > b) return 1.0f - smoothstep(b, a, x);
                const float t = saturate((x - a) / std::max(1e-6f, b - a));
                return t * t * (3.0f - 2.0f * t);
            }

            Math::Color premulAdditive(float r, float g, float b, float intensity)
            {
                const float k = std::max(0.0f, intensity);
                return Math::Color(r * k, g * k, b * k, saturate(k));
            }

            float sdSegment(float px, float py, float ax, float ay, float bx, float by)
            {
                const float vx = bx - ax, vy = by - ay;
                const float wx = px - ax, wy = py - ay;
                const float h = saturate((vx * wx + vy * wy) / std::max(1e-6f, vx * vx + vy * vy));
                const float dx = wx - vx * h;
                const float dy = wy - vy * h;
                return std::sqrt(dx * dx + dy * dy);
            }

            float sdTiltedEllipse(float px, float py, float cx, float cy, float rx, float ry, float rad)
            {
                const float dx = px - cx, dy = py - cy;
                const float cs = std::cos(rad), sn = std::sin(rad);
                const float lx = (dx * cs + dy * sn) / rx;
                const float ly = (-dx * sn + dy * cs) / ry;
                return (std::sqrt(lx * lx + ly * ly) - 1.0f) * std::min(rx, ry);
            }

            RHI::RHITexture *uploadRGBA8Texture(RHI::RHIDevice *device, const char *name,
                                                uint32_t w, uint32_t h, const std::vector<uint8_t> &rgba)
            {
                if (!device || rgba.size() < static_cast<size_t>(w) * static_cast<size_t>(h) * 4u)
                    return nullptr;
                RHI::TextureDesc desc;
                desc.format = RHI::PixelFormat::RGBA8_UNORM;
                desc.width = w;
                desc.height = h;
                desc.usage = static_cast<uint32_t>(RHI::TextureUsageFlagBits::Sampled) |
                             static_cast<uint32_t>(RHI::TextureUsageFlagBits::TransferDst);
                desc.name = name;
                RHI::RHITexture *tex = device->createTexture(desc);
                if (tex)
                {
                    device->writeTexture(tex, rgba.data(), rgba.size(), w, h, 0, 0, 1);
                }
                return tex;
            }

            // Soft radial glow sprite (premultiplied RGB=A so Additive & Premultiplied blends have zero hard edges).
            std::vector<uint8_t> buildSoftGlowRGBA(uint32_t size)
            {
                std::vector<uint8_t> rgba(static_cast<size_t>(size) * static_cast<size_t>(size) * 4u, 0u);
                const float half = static_cast<float>(size) * 0.5f;
                for (uint32_t y = 0; y < size; ++y)
                {
                    for (uint32_t x = 0; x < size; ++x)
                    {
                        const float dx = (static_cast<float>(x) + 0.5f - half) / half;
                        const float dy = (static_cast<float>(y) + 0.5f - half) / half;
                        const float r = std::sqrt(dx * dx + dy * dy);
                        const float core = std::exp(-r * r * 6.5f);
                        const float halo = smoothstep(1.0f, 0.0f, r);
                        const float val = saturate(core * 0.68f + halo * halo * 0.42f);
                        const uint8_t b = static_cast<uint8_t>(std::round(val * 255.0f));
                        const size_t idx = (static_cast<size_t>(y) * size + x) * 4u;
                        rgba[idx + 0] = b;
                        rgba[idx + 1] = b;
                        rgba[idx + 2] = b;
                        rgba[idx + 3] = b;
                    }
                }
                return rgba;
            }

            // Teardrop / turbulent tongue-of-fire sprite for mouth flame plume.
            std::vector<uint8_t> buildFlameRGBA(uint32_t size)
            {
                std::vector<uint8_t> rgba(static_cast<size_t>(size) * static_cast<size_t>(size) * 4u, 0u);
                for (uint32_t y = 0; y < size; ++y)
                {
                    const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(size); // 0=top tip, 1=bottom base
                    for (uint32_t x = 0; x < size; ++x)
                    {
                        const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(size) * 2.0f - 1.0f;
                        // Wider at lower belly (v~0.68), tapering toward top tip (v~0.08)
                        const float width_env = std::max(0.12f, std::sin(saturate(v) * kPi) * (0.55f + 0.45f * v));
                        const float nx = u / width_env;
                        const float ny = (v - 0.58f) / 0.52f;
                        const float d = std::sqrt(nx * nx + ny * ny);
                        const float body = smoothstep(1.05f, 0.05f, d);
                        const float hot = std::exp(-d * d * 4.2f);
                        const float val = saturate(body * 0.62f + hot * 0.48f);
                        const uint8_t b = static_cast<uint8_t>(std::round(val * 255.0f));
                        const size_t idx = (static_cast<size_t>(y) * size + x) * 4u;
                        rgba[idx + 0] = b;
                        rgba[idx + 1] = b;
                        rgba[idx + 2] = b;
                        rgba[idx + 3] = b;
                    }
                }
                return rgba;
            }

            // 2x2 high-DPI SDF musical note atlas (256x256 total, 128x128 per glyph):
            //   [0] Eighth note (♪)   [1] Beamed eighth pair (♫)
            //   [2] Double-flag (♬)   [3] Harmonic 4-point sparkle (✦)
            std::vector<uint8_t> buildNoteAtlasRGBA(uint32_t atlas_size)
            {
                const uint32_t cell = atlas_size / 2u;
                std::vector<uint8_t> rgba(static_cast<size_t>(atlas_size) * atlas_size * 4u, 0u);

                for (int gy = 0; gy < 2; ++gy)
                {
                    for (int gx = 0; gx < 2; ++gx)
                    {
                        const int glyph = gy * 2 + gx;
                        for (uint32_t ly = 0; ly < cell; ++ly)
                        {
                            // Local coordinates in [-1, 1]^2 (y down)
                            const float py = ((static_cast<float>(ly) + 0.5f) / static_cast<float>(cell)) * 2.0f - 1.0f;
                            for (uint32_t lx = 0; lx < cell; ++lx)
                            {
                                const float px = ((static_cast<float>(lx) + 0.5f) / static_cast<float>(cell)) * 2.0f - 1.0f;
                                float dist = 10.0f;

                                if (glyph == 0)
                                {
                                    // ♪ Single eighth note
                                    dist = std::min(dist, sdTiltedEllipse(px, py, -0.14f, 0.44f, 0.27f, 0.19f, -0.42f));
                                    dist = std::min(dist, sdSegment(px, py, 0.08f, 0.40f, 0.08f, -0.58f) - 0.055f);
                                    // Curved flag approximated by 3 smooth segments
                                    dist = std::min(dist, sdSegment(px, py, 0.08f, -0.58f, 0.42f, -0.36f) - 0.055f);
                                    dist = std::min(dist, sdSegment(px, py, 0.42f, -0.36f, 0.48f, -0.06f) - 0.048f);
                                    dist = std::min(dist, sdSegment(px, py, 0.48f, -0.06f, 0.34f, 0.14f) - 0.036f);
                                }
                                else if (glyph == 1)
                                {
                                    // ♫ Beamed eighth notes
                                    dist = std::min(dist, sdTiltedEllipse(px, py, -0.38f, 0.46f, 0.22f, 0.16f, -0.40f));
                                    dist = std::min(dist, sdTiltedEllipse(px, py, 0.24f, 0.34f, 0.22f, 0.16f, -0.40f));
                                    dist = std::min(dist, sdSegment(px, py, -0.20f, 0.42f, -0.20f, -0.46f) - 0.050f);
                                    dist = std::min(dist, sdSegment(px, py, 0.42f, 0.30f, 0.42f, -0.58f) - 0.050f);
                                    dist = std::min(dist, sdSegment(px, py, -0.20f, -0.46f, 0.42f, -0.58f) - 0.075f);
                                }
                                else if (glyph == 2)
                                {
                                    // ♬ Sixteenth note with double ribbon flag
                                    dist = std::min(dist, sdTiltedEllipse(px, py, -0.16f, 0.46f, 0.26f, 0.18f, -0.42f));
                                    dist = std::min(dist, sdSegment(px, py, 0.06f, 0.42f, 0.06f, -0.60f) - 0.052f);
                                    dist = std::min(dist, sdSegment(px, py, 0.06f, -0.60f, 0.46f, -0.38f) - 0.050f);
                                    dist = std::min(dist, sdSegment(px, py, 0.46f, -0.38f, 0.42f, -0.16f) - 0.040f);
                                    dist = std::min(dist, sdSegment(px, py, 0.06f, -0.34f, 0.44f, -0.12f) - 0.050f);
                                    dist = std::min(dist, sdSegment(px, py, 0.44f, -0.12f, 0.38f, 0.10f) - 0.040f);
                                }
                                else
                                {
                                    // ✦ 4-point harmonic star sparkle
                                    const float ax = std::abs(px), ay = std::abs(py);
                                    const float star = (ax + ay + std::sqrt(ax * ay) * 1.65f) - 0.56f;
                                    dist = star * 0.55f;
                                }

                                // Tight neon rim + crisp anti-aliased musical note glyph body (premultiplied)
                                const float crisp = 1.0f - smoothstep(-0.020f, 0.024f, dist);
                                const float glow = std::exp(-std::max(0.0f, dist) * 11.5f) * 0.34f;
                                // Fade softly near cell border so rotation never clips hard at UV bounds
                                const float border = smoothstep(0.98f, 0.78f, std::max(std::abs(px), std::abs(py)));
                                const float alpha = saturate((crisp + glow * (1.0f - crisp)) * border);
                                const float lum = saturate((crisp * 1.0f + glow * 0.85f) * border);

                                const uint32_t ax_px = static_cast<uint32_t>(gx) * cell + lx;
                                const uint32_t ay_px = static_cast<uint32_t>(gy) * cell + ly;
                                const size_t idx = (static_cast<size_t>(ay_px) * atlas_size + ax_px) * 4u;
                                const uint8_t rgb_b = static_cast<uint8_t>(std::round(lum * 255.0f));
                                const uint8_t a_b = static_cast<uint8_t>(std::round(alpha * 255.0f));
                                rgba[idx + 0] = rgb_b;
                                rgba[idx + 1] = rgb_b;
                                rgba[idx + 2] = rgb_b;
                                rgba[idx + 3] = a_b;
                            }
                        }
                    }
                }
                return rgba;
            }

            // Canonical MediaPipe FaceMesh contour index strips for clean overlay rendering.
            const int kFaceOvalRing[] = {
                10, 338, 297, 332, 284, 251, 389, 356, 454, 323, 361, 288, 397, 365, 379, 378, 400, 377, 152,
                148, 176, 149, 150, 136, 172, 58, 132, 93, 234, 127, 162, 21, 54, 103, 67, 109, 10};
            const int kLipsOuterRing[] = {
                61, 146, 91, 181, 84, 17, 314, 405, 321, 375, 291, 409, 270, 269, 267, 0, 37, 39, 40, 185, 61};
            const int kLeftEyeRing[] = {
                33, 7, 163, 144, 145, 153, 154, 155, 133, 173, 157, 158, 159, 160, 161, 246, 33};
            const int kRightEyeRing[] = {
                362, 382, 381, 380, 374, 373, 390, 249, 263, 466, 388, 387, 386, 385, 384, 398, 362};

            const int kHandBones[21][2] = {
                {0, 1},  {1, 2},   {2, 3},   {3, 4},
                {0, 5},  {5, 6},   {6, 7},   {7, 8},
                {0, 9},  {9, 10},  {10, 11}, {11, 12},
                {0, 13}, {13, 14}, {14, 15}, {15, 16},
                {0, 17}, {17, 18}, {18, 19}, {19, 20},
                {5, 9},
            };
        } // namespace

        const char *visionEffectModeName(VisionEffectMode mode)
        {
            switch (mode)
            {
            case VisionEffectMode::Gesture: return "Hand Gesture Nebula (Fist Gather / Palm Spread)";
            case VisionEffectMode::Face: return "Face Expression FX (Mouth Fire + Blink Notes)";
            case VisionEffectMode::Both:
            default: return "Combo AR Stage (Hand + Face Simultaneous)";
            }
        }

        VisionParticleEffects::VisionParticleEffects()
        {
            reset(20261207u);
        }

        VisionParticleEffects::~VisionParticleEffects() = default;

        void VisionParticleEffects::ensureGpuResources(RHI::RHIDevice *device)
        {
            if (!device) return;
            if (!linear_sampler_)
            {
                RHI::SamplerDesc sd;
                sd.min_filter = sd.mag_filter = RHI::FilterMode::Linear;
                sd.mipmap_mode = RHI::MipmapMode::Nearest;
                sd.address_u = sd.address_v = sd.address_w = RHI::AddressMode::ClampToEdge;
                sd.name = "vision.fx.sampler";
                linear_sampler_ = device->createSampler(sd);
            }
            if (!soft_glow_tex_)
                soft_glow_tex_ = uploadRGBA8Texture(device, "vision.fx.soft_glow", 64, 64, buildSoftGlowRGBA(64));
            if (!flame_tex_)
                flame_tex_ = uploadRGBA8Texture(device, "vision.fx.flame", 64, 64, buildFlameRGBA(64));
            if (!note_atlas_tex_)
                note_atlas_tex_ = uploadRGBA8Texture(device, "vision.fx.note_atlas", 256, 256, buildNoteAtlasRGBA(256));
        }

        void VisionParticleEffects::releaseGpuResources(RHI::RHIDevice *device)
        {
            if (!device) return;
            if (soft_glow_tex_) { device->destroyTexture(soft_glow_tex_); soft_glow_tex_ = nullptr; }
            if (flame_tex_) { device->destroyTexture(flame_tex_); flame_tex_ = nullptr; }
            if (note_atlas_tex_) { device->destroyTexture(note_atlas_tex_); note_atlas_tex_ = nullptr; }
            if (linear_sampler_) { device->destroySampler(linear_sampler_); linear_sampler_ = nullptr; }
        }

        void VisionParticleEffects::reset(uint32_t seed)
        {
            rng_.seed(seed);
            sim_time_ = 0.0f;
            gesture_particles_.clear();
            fire_particles_.clear();
            note_particles_.clear();
            rings_.clear();

            palm_pos_ = Point2{0.5f, 0.52f};
            palm_scale_ = 0.14f;
            gather_blend_ = 0.35f;
            prev_gather_target_ = 0.35f;
            gesture_visibility_ = 0.85f;
            hand_idle_time_ = 0.0f;

            fire_emit_Carry_ = 0.0f;
            manual_fist_timer_ = 0.0f;
            manual_open_timer_ = 0.0f;
            manual_fire_timer_ = 0.0f;
            pending_manual_blink_l_ = false;
            pending_manual_blink_r_ = false;
            total_blink_bursts_ = 0;

            ensureGesturePool();
        }

        void VisionParticleEffects::triggerManualFist(float duration_sec)
        {
            manual_fist_timer_ = std::max(manual_fist_timer_, duration_sec);
            manual_open_timer_ = 0.0f;
        }

        void VisionParticleEffects::triggerManualOpenPalm(float duration_sec)
        {
            manual_open_timer_ = std::max(manual_open_timer_, duration_sec);
            manual_fist_timer_ = 0.0f;
        }

        void VisionParticleEffects::triggerManualFire(float duration_sec)
        {
            manual_fire_timer_ = std::max(manual_fire_timer_, duration_sec);
        }

        void VisionParticleEffects::triggerManualBlink(bool left_eye, bool right_eye)
        {
            if (left_eye) pending_manual_blink_l_ = true;
            if (right_eye) pending_manual_blink_r_ = true;
        }

        void VisionParticleEffects::ensureGesturePool()
        {
            const float scale = std::max(0.25f, std::min(2.5f, config_.particle_scale));
            const size_t target_count = static_cast<size_t>(std::round(960.0f * scale));
            if (gesture_particles_.size() == target_count) return;

            std::uniform_real_distribution<float> uni(0.0f, 1.0f);
            const size_t old_count = gesture_particles_.size();
            gesture_particles_.resize(target_count);
            for (size_t i = old_count; i < target_count; ++i)
            {
                GestureParticle &p = gesture_particles_[i];
                p.orbit_radius = std::sqrt(uni(rng_)); // uniform disc distribution in [0, 1]
                p.orbit_angle = uni(rng_) * 2.0f * kPi;
                p.angular_speed = (0.45f + uni(rng_) * 1.15f) * (uni(rng_) > 0.2f ? 1.0f : -0.7f);
                p.size = 0.009f + uni(rng_) * 0.015f;
                p.hue_bias = uni(rng_);
                const float r0 = 0.05f + p.orbit_radius * 0.24f;
                p.x = palm_pos_.x + std::cos(p.orbit_angle) * r0;
                p.y = palm_pos_.y + std::sin(p.orbit_angle) * r0;
                p.vx = p.vy = 0.0f;
            }
        }

        void VisionParticleEffects::spawnNoteBurst(float nx, float ny, bool right_eye, float face_scale)
        {
            std::uniform_real_distribution<float> uni(0.0f, 1.0f);
            const float intensity = std::max(0.3f, std::min(2.5f, config_.note_intensity));
            const int count = std::max(4, static_cast<int>(std::round(7.0f * intensity)));
            const float dir_sign = right_eye ? 1.0f : -1.0f;
            const float base_size = std::max(0.052f, face_scale * 0.32f) * std::sqrt(intensity);

            for (int i = 0; i < count; ++i)
            {
                if (note_particles_.size() >= 280) break;
                NoteParticle np;
                np.x = nx + dir_sign * (0.010f + 0.016f * (i % 3)) + (uni(rng_) - 0.5f) * 0.030f;
                np.y = ny - 0.018f - 0.014f * static_cast<float>(i % 3) + (uni(rng_) - 0.5f) * 0.018f;
                // Gentle fan upward and outward from the winking eye
                np.vx = dir_sign * (0.035f + uni(rng_) * 0.095f) + (uni(rng_) - 0.5f) * 0.04f;
                np.vy = -(0.16f + uni(rng_) * 0.15f);
                np.age = 0.0f;
                np.lifetime = 1.45f + uni(rng_) * 0.75f;
                np.size = base_size * (0.82f + uni(rng_) * 0.48f) * (i == count - 1 ? 0.68f : 1.0f);
                np.rotation_deg = (uni(rng_) - 0.5f) * 24.0f;
                np.angular_vel = (uni(rng_) - 0.5f) * 38.0f;
                np.sway_phase = uni(rng_) * 2.0f * kPi;
                np.glyph = (i == count - 1) ? 3 : (i % 3); // musical notes ♪ ♫ ♬ + 1 harmonic sparkle ✦
                np.from_right_eye = right_eye;
                note_particles_.push_back(np);
            }

            ShockRing ring;
            ring.x = nx;
            ring.y = ny;
            ring.radius = 0.008f;
            ring.max_radius = std::max(0.035f, face_scale * 0.18f);
            ring.lifetime = 0.32f;
            ring.color = right_eye ? Math::Color(1.0f, 0.52f, 0.88f, 0.65f)
                                   : Math::Color(0.32f, 0.94f, 1.0f, 0.65f);
            rings_.push_back(ring);
            ++total_blink_bursts_;
        }

        void VisionParticleEffects::update(float dt, const VisionResult &vision)
        {
            const float step = std::max(0.0f, std::min(dt, 0.1f));
            sim_time_ += step;

            if (manual_fist_timer_ > 0.0f) manual_fist_timer_ = std::max(0.0f, manual_fist_timer_ - step);
            if (manual_open_timer_ > 0.0f) manual_open_timer_ = std::max(0.0f, manual_open_timer_ - step);
            if (manual_fire_timer_ > 0.0f) manual_fire_timer_ = std::max(0.0f, manual_fire_timer_ - step);

            const bool gesture_enabled = (config_.mode == VisionEffectMode::Gesture ||
                                          config_.mode == VisionEffectMode::Both);
            const bool face_enabled = (config_.mode == VisionEffectMode::Face ||
                                       config_.mode == VisionEffectMode::Both);

            // -----------------------------------------------------------------
            // 1. Hand Gesture Particle Field (Closed_Fist Gather <-> Open_Palm Spread)
            // -----------------------------------------------------------------
            if (gesture_enabled)
            {
                ensureGesturePool();
                const float sens = std::max(0.35f, std::min(2.5f, config_.gesture_sensitivity));
                bool has_hand = false;
                float fist_signal = 0.0f;
                float open_signal = 0.0f;
                Point2 target_palm = palm_pos_;
                float target_scale = palm_scale_;

                for (const HandResult &hand : vision.hands)
                {
                    if (!hand.valid) continue;
                    has_hand = true;
                    target_palm = hand.palm_center;
                    target_scale = std::max(0.06f, std::min(0.35f, hand.palm_size));

                    if (hand.gesture.label == "Closed_Fist")
                        fist_signal = std::max(fist_signal, saturate(hand.gesture.score * sens));
                    else if (hand.gesture.label == "Open_Palm")
                        open_signal = std::max(open_signal, saturate(hand.gesture.score * sens));

                    fist_signal = std::max(fist_signal, saturate(hand.fist_score * sens));
                    open_signal = std::max(open_signal, saturate(hand.open_palm_score * sens));

                    // Continuous geometric openness supplements discrete classes smoothly.
                    fist_signal = std::max(fist_signal, saturate((0.35f - hand.openness) * 2.4f * sens));
                    open_signal = std::max(open_signal, saturate((hand.openness - 0.62f) * 2.4f * sens));
                    break;
                }

                if (manual_fist_timer_ > 0.0f)
                {
                    has_hand = true;
                    fist_signal = 1.0f;
                    open_signal = 0.0f;
                }
                else if (manual_open_timer_ > 0.0f)
                {
                    has_hand = true;
                    open_signal = 1.0f;
                    fist_signal = 0.0f;
                }

                if (has_hand)
                {
                    hand_idle_time_ = 0.0f;
                    const float a = std::min(1.0f, step * 16.0f);
                    palm_pos_.x += (target_palm.x - palm_pos_.x) * a;
                    palm_pos_.y += (target_palm.y - palm_pos_.y) * a;
                    palm_scale_ += (target_scale - palm_scale_) * std::min(1.0f, step * 8.0f);
                    gesture_visibility_ = std::min(1.0f, gesture_visibility_ + step * 5.0f);
                }
                else
                {
                    hand_idle_time_ += step;
                    // Gentle idle drift near center when in Gesture-only mode; fade slightly in Combo mode
                    if (config_.mode == VisionEffectMode::Both && hand_idle_time_ > 1.2f)
                        gesture_visibility_ = std::max(0.22f, gesture_visibility_ - step * 0.6f);
                    else
                        gesture_visibility_ = std::min(0.85f, gesture_visibility_ + step * 2.0f);
                }

                // Compute target gather blend: 1.0 = tight fist singularity, 0.0 = wide palm nebula, 0.35 = neutral
                float gather_target = 0.35f;
                if (fist_signal > open_signal + 0.08f)
                    gather_target = 0.35f + 0.65f * fist_signal;
                else if (open_signal > fist_signal + 0.08f)
                    gather_target = 0.35f * (1.0f - open_signal);

                // Detect rapid Fist -> Open Palm release to trigger shockwave burst!
                const bool release_burst = (prev_gather_target_ > 0.68f && gather_target < 0.22f);
                prev_gather_target_ = gather_target;

                const float blend_rate = (gather_target > gather_blend_) ? 9.5f : 7.5f;
                gather_blend_ += (gather_target - gather_blend_) * std::min(1.0f, step * blend_rate);

                if (release_burst)
                {
                    ShockRing wave;
                    wave.x = palm_pos_.x;
                    wave.y = palm_pos_.y;
                    wave.radius = 0.03f;
                    wave.max_radius = 0.42f;
                    wave.lifetime = 0.60f;
                    wave.color = Math::Color(0.32f, 0.88f, 1.0f, 0.95f);
                    rings_.push_back(wave);

                    for (GestureParticle &p : gesture_particles_)
                    {
                        float dx = p.x - palm_pos_.x;
                        float dy = p.y - palm_pos_.y;
                        const float d = std::max(0.015f, std::hypot(dx, dy));
                        const float impulse = 0.65f + 0.55f * p.orbit_radius;
                        p.vx += (dx / d) * impulse;
                        p.vy += (dy / d) * impulse;
                    }
                }

                // Spring-vortex physics per particle:
                //   gather_blend = 1 (Fist) -> tight core radius [0.008 .. 0.042], high spring stiffness
                //   gather_blend = 0 (Open) -> wide nebula radius [0.120 .. 0.390], airy orbital swirl
                const float min_r = 0.115f * (1.0f - gather_blend_) + 0.006f * gather_blend_;
                const float span_r = 0.285f * (1.0f - gather_blend_) + 0.036f * gather_blend_;
                const float stiffness = 10.0f + gather_blend_ * 24.0f;
                const float damping = std::exp(-step * (4.2f + gather_blend_ * 3.2f));
                const float spin_boost = 0.75f + gather_blend_ * 2.15f;

                for (GestureParticle &p : gesture_particles_)
                {
                    p.orbit_angle += p.angular_speed * spin_boost * step;
                    const float breathe = 1.0f + 0.06f * std::sin(sim_time_ * 2.4f + p.hue_bias * 6.28f);
                    const float r = (min_r + p.orbit_radius * span_r) * breathe;
                    const float tx = palm_pos_.x + std::cos(p.orbit_angle) * r;
                    const float ty = palm_pos_.y + std::sin(p.orbit_angle) * r;

                    p.vx = (p.vx + (tx - p.x) * stiffness * step) * damping;
                    p.vy = (p.vy + (ty - p.y) * stiffness * step) * damping;
                    p.x += p.vx * step;
                    p.y += p.vy * step;
                }
            }

            // -----------------------------------------------------------------
            // 2. Facial Expression Particles (Mouth Flame + Eye-Blink Notes)
            // -----------------------------------------------------------------
            if (face_enabled)
            {
                std::uniform_real_distribution<float> uni(0.0f, 1.0f);

                float jaw_amount = 0.0f;
                bool emit_fire = false;
                Point2 mouth_pt{0.5f, 0.62f};
                Point2 le_pt{0.42f, 0.42f};
                Point2 re_pt{0.58f, 0.42f};
                float face_scale = 0.22f;
                bool blink_l = false;
                bool blink_r = false;

                if (!vision.faces.empty() && vision.faces.front().valid)
                {
                    const FaceResult &f = vision.faces.front();
                    mouth_pt = f.mouth_center;
                    le_pt = f.left_eye_center;
                    re_pt = f.right_eye_center;
                    face_scale = std::max(0.10f, std::min(0.48f, f.face_scale));
                    jaw_amount = f.jaw_open;
                    emit_fire = f.mouth_open || (f.jaw_open >= 0.26f);
                    blink_l = f.blink_left_event;
                    blink_r = f.blink_right_event;
                    // Compatibility if a caller sets `f.blink` directly without per-eye flags:
                    if (f.blink && !blink_l && !blink_r)
                    {
                        blink_l = true;
                        blink_r = true;
                    }
                }

                if (manual_fire_timer_ > 0.0f)
                {
                    emit_fire = true;
                    jaw_amount = std::max(jaw_amount, 0.88f);
                }
                if (pending_manual_blink_l_) { blink_l = true; pending_manual_blink_l_ = false; }
                if (pending_manual_blink_r_) { blink_r = true; pending_manual_blink_r_ = false; }

                if (emit_fire)
                {
                    const float power = saturate((jaw_amount - 0.14f) / 0.72f);
                    const float rate = (48.0f + 155.0f * power) *
                                       std::max(0.25f, std::min(2.5f, config_.fire_intensity)) *
                                       std::max(0.35f, std::min(2.2f, config_.particle_scale));
                    fire_emit_Carry_ += rate * step;
                    const int spawn_count = std::min(32, static_cast<int>(fire_emit_Carry_));
                    fire_emit_Carry_ -= static_cast<float>(spawn_count);

                    const float mouth_spread = face_scale * (0.09f + 0.11f * power);
                    for (int i = 0; i < spawn_count; ++i)
                    {
                        if (fire_particles_.size() >= 650) break;
                        const bool spark = (uni(rng_) < 0.20f);
                        FireParticle fp;
                        fp.is_spark = spark;
                        fp.seed = uni(rng_) * 10.0f;
                        fp.x = mouth_pt.x + (uni(rng_) - 0.5f) * mouth_spread;
                        fp.y = mouth_pt.y + (uni(rng_) - 0.5f) * mouth_spread * 0.35f;
                        // Explicitly launch UPWARD (vy < 0 in top-left screen coords) with lively spread!
                        const float cone = (uni(rng_) - 0.5f) * (spark ? 0.34f : 0.18f);
                        const float up_speed = (spark ? 0.36f : 0.20f) + uni(rng_) * (spark ? 0.34f : 0.22f) * (0.6f + 0.7f * power);
                        fp.vx = cone;
                        fp.vy = -up_speed;
                        fp.age = 0.0f;
                        fp.lifetime = spark ? (0.38f + uni(rng_) * 0.35f) : (0.48f + uni(rng_) * 0.44f);
                        fp.size = (spark ? 0.011f : 0.036f) * (0.75f + 0.65f * power) *
                                  (face_scale / 0.22f) * std::sqrt(std::max(0.4f, config_.fire_intensity));
                        fire_particles_.push_back(fp);
                    }
                }

                if (blink_l) spawnNoteBurst(le_pt.x, le_pt.y, false, face_scale);
                if (blink_r) spawnNoteBurst(re_pt.x, re_pt.y, true, face_scale);
            }

            // Advance active fire particles (thermal buoyancy + curl turbulence)
            for (size_t i = 0; i < fire_particles_.size();)
            {
                FireParticle &fp = fire_particles_[i];
                fp.age += step;
                if (fp.age >= fp.lifetime)
                {
                    fire_particles_[i] = fire_particles_.back();
                    fire_particles_.pop_back();
                    continue;
                }
                const float turb = std::sin(sim_time_ * 11.0f + fp.seed + fp.y * 18.0f) * (fp.is_spark ? 0.45f : 0.28f);
                fp.vx = (fp.vx + turb * step) * std::exp(-step * 2.2f);
                fp.vy -= (fp.is_spark ? 0.18f : 0.32f) * step; // additional thermal lift upward!
                fp.x += fp.vx * step;
                fp.y += fp.vy * step;
                ++i;
            }

            // Advance active musical note particles (breeze sway + gentle upward float)
            for (size_t i = 0; i < note_particles_.size();)
            {
                NoteParticle &np = note_particles_[i];
                np.age += step;
                if (np.age >= np.lifetime)
                {
                    note_particles_[i] = note_particles_.back();
                    note_particles_.pop_back();
                    continue;
                }
                const float sway = std::cos(np.age * 4.2f + np.sway_phase) * 0.045f;
                np.x += (np.vx + sway) * step;
                np.y += np.vy * step;
                np.vx *= std::exp(-step * 1.4f);
                np.rotation_deg += np.angular_vel * step;
                ++i;
            }

            // Advance shockwave rings
            for (size_t i = 0; i < rings_.size();)
            {
                ShockRing &r = rings_[i];
                r.age += step;
                if (r.age >= r.lifetime)
                {
                    rings_[i] = rings_.back();
                    rings_.pop_back();
                    continue;
                }
                const float t = r.age / r.lifetime;
                r.radius = 0.02f + (r.max_radius - 0.02f) * (1.0f - (1.0f - t) * (1.0f - t));
                ++i;
            }
        }

        void VisionParticleEffects::renderLandmarksOverlay(Render::CommandBuffer &cb,
                                                           const VisionResult &vision,
                                                           const ViewportMapping &view) const
        {
            if (!config_.draw_landmarks) return;

            // 1) Face mesh / contours
            for (const FaceResult &face : vision.faces)
            {
                if (!face.valid) continue;
                if (face.landmarks.size() >= kFaceLandmarkCount)
                {
                    auto draw_strip = [&](const int *indices, int n, const Math::Color &col, float thick) {
                        for (int i = 0; i + 1 < n; ++i)
                        {
                            const Point2 a = view.toScreen(face.landmarks[(size_t)indices[i]].x,
                                                           face.landmarks[(size_t)indices[i]].y);
                            const Point2 b = view.toScreen(face.landmarks[(size_t)indices[i + 1]].x,
                                                           face.landmarks[(size_t)indices[i + 1]].y);
                            cb.drawLine2D(Math::Vec2(a.x, a.y), Math::Vec2(b.x, b.y), col, thick);
                        }
                    };
                    draw_strip(kFaceOvalRing, static_cast<int>(sizeof(kFaceOvalRing) / sizeof(int)),
                               Math::Color(0.32f, 0.86f, 1.0f, 0.52f), 1.6f);
                    draw_strip(kLipsOuterRing, static_cast<int>(sizeof(kLipsOuterRing) / sizeof(int)),
                               Math::Color(1.0f, 0.56f, 0.34f, 0.78f), 2.0f);
                    draw_strip(kLeftEyeRing, static_cast<int>(sizeof(kLeftEyeRing) / sizeof(int)),
                               Math::Color(0.35f, 0.98f, 0.85f, 0.80f), 1.8f);
                    draw_strip(kRightEyeRing, static_cast<int>(sizeof(kRightEyeRing) / sizeof(int)),
                               Math::Color(1.0f, 0.62f, 0.92f, 0.80f), 1.8f);

                    // Subtle sparse 478-point sparkle dots
                    for (size_t i = 0; i < face.landmarks.size(); i += 3)
                    {
                        const Point2 p = view.toScreen(face.landmarks[i].x, face.landmarks[i].y);
                        cb.drawRect(p.x - 1.2f, p.y - 1.2f, 2.4f, 2.4f, Math::Color(0.68f, 0.94f, 1.0f, 0.42f));
                    }
                }
                else if (!face.contours.empty())
                {
                    for (const auto &poly : face.contours)
                    {
                        for (size_t i = 0; i + 1 < poly.size(); ++i)
                        {
                            const Point2 a = view.toScreen(poly[i].x, poly[i].y);
                            const Point2 b = view.toScreen(poly[i + 1].x, poly[i + 1].y);
                            cb.drawLine2D(Math::Vec2(a.x, a.y), Math::Vec2(b.x, b.y),
                                          Math::Color(0.36f, 0.90f, 1.0f, 0.65f), 1.8f);
                        }
                    }
                }
            }

            // 2) 21-joint hand skeleton
            for (const HandResult &hand : vision.hands)
            {
                if (!hand.valid || hand.landmarks.size() < kHandLandmarkCount) continue;
                const Math::Color bone_col = (hand.gesture.label == "Closed_Fist")
                    ? Math::Color(1.0f, 0.68f, 0.24f, 0.85f)
                    : Math::Color(0.28f, 0.95f, 0.86f, 0.85f);
                for (const auto &edge : kHandBones)
                {
                    const Point2 a = view.toScreen(hand.landmarks[(size_t)edge[0]].x, hand.landmarks[(size_t)edge[0]].y);
                    const Point2 b = view.toScreen(hand.landmarks[(size_t)edge[1]].x, hand.landmarks[(size_t)edge[1]].y);
                    cb.drawLine2D(Math::Vec2(a.x, a.y), Math::Vec2(b.x, b.y), bone_col, 2.4f);
                }
                for (int i = 0; i < kHandLandmarkCount; ++i)
                {
                    const Point2 p = view.toScreen(hand.landmarks[(size_t)i].x, hand.landmarks[(size_t)i].y);
                    const bool is_tip = (i == 4 || i == 8 || i == 12 || i == 16 || i == 20);
                    const float s = is_tip ? 7.0f : 5.0f;
                    const Math::Color jc = is_tip ? Math::Color(1.0f, 0.94f, 0.48f, 0.95f)
                                                  : Math::Color(0.92f, 0.98f, 1.0f, 0.90f);
                    cb.drawRect(p.x - s * 0.5f, p.y - s * 0.5f, s, s, jc);
                }
            }
        }

        void VisionParticleEffects::render(Render::CommandBuffer &cb, const VisionResult &vision,
                                           const ViewportMapping &view) const
        {
            renderLandmarksOverlay(cb, vision, view);

            const float min_dim = std::max(64.0f, std::min(view.dst_w, view.dst_h));
            const bool gesture_enabled = (config_.mode == VisionEffectMode::Gesture ||
                                          config_.mode == VisionEffectMode::Both);
            const bool face_enabled = (config_.mode == VisionEffectMode::Face ||
                                       config_.mode == VisionEffectMode::Both);

            // 1) Shockwave rings (polyline circles)
            for (const ShockRing &r : rings_)
            {
                const float t = saturate(r.age / std::max(1e-4f, r.lifetime));
                const float alpha = (1.0f - t) * (1.0f - t) * r.color.a;
                const Point2 center = view.toScreen(r.x, r.y);
                const float rad_px = r.radius * min_dim;
                const Math::Color col(r.color.r, r.color.g, r.color.b, alpha);
                constexpr int kSegs = 36;
                for (int s = 0; s < kSegs; ++s)
                {
                    const float a0 = static_cast<float>(s) / kSegs * 2.0f * kPi;
                    const float a1 = static_cast<float>(s + 1) / kSegs * 2.0f * kPi;
                    cb.drawLine2D(Math::Vec2(center.x + std::cos(a0) * rad_px, center.y + std::sin(a0) * rad_px),
                                  Math::Vec2(center.x + std::cos(a1) * rad_px, center.y + std::sin(a1) * rad_px),
                                  col, 2.5f * (1.0f - 0.5f * t));
                }
            }

            // 2) Hand Gesture Nebula / Singularity Core
            if (gesture_enabled && gesture_visibility_ > 0.02f)
            {
                const Point2 core = view.toScreen(palm_pos_.x, palm_pos_.y);
                if (soft_glow_tex_ && linear_sampler_)
                {
                    // Ambient core halo (intensifies dramatically when fist gathers!)
                    const float core_size = min_dim * (0.14f + 0.16f * gather_blend_);
                    const Math::Color halo_col = premulAdditive(
                        0.22f + 0.78f * gather_blend_,
                        0.72f - 0.16f * gather_blend_,
                        1.0f - 0.72f * gather_blend_,
                        (0.22f + 0.65f * gather_blend_) * gesture_visibility_);
                    cb.drawImageTexture(soft_glow_tex_, linear_sampler_,
                                        core.x - core_size * 0.5f, core.y - core_size * 0.5f,
                                        core_size, core_size, halo_col, false, Render::Blend2D::Additive);
                }

                for (const GestureParticle &p : gesture_particles_)
                {
                    const Point2 sp = view.toScreen(p.x, p.y);
                    const float sz = p.size * min_dim * (1.32f - 0.32f * gather_blend_);
                    // Vivid cyan/violet nebula when spread -> white-gold plasma when gathered into fist!
                    const float cool_r = 0.14f + 0.48f * p.hue_bias;
                    const float cool_g = 0.82f - 0.28f * p.hue_bias;
                    const float cool_b = 1.0f;
                    const float warm_r = 1.0f;
                    const float warm_g = 0.62f + 0.32f * (1.0f - p.orbit_radius);
                    const float warm_b = 0.20f + 0.55f * (1.0f - p.orbit_radius);

                    const float r = cool_r * (1.0f - gather_blend_) + warm_r * gather_blend_;
                    const float g = cool_g * (1.0f - gather_blend_) + warm_g * gather_blend_;
                    const float b = cool_b * (1.0f - gather_blend_) + warm_b * gather_blend_;
                    const float lum = (0.66f + 0.30f * gather_blend_) * gesture_visibility_;
                    const Math::Color col = premulAdditive(r, g, b, lum);

                    if (soft_glow_tex_ && linear_sampler_)
                    {
                        cb.drawImageTexture(soft_glow_tex_, linear_sampler_,
                                            sp.x - sz * 0.5f, sp.y - sz * 0.5f, sz, sz,
                                            col, false, Render::Blend2D::Additive);
                    }
                    else
                    {
                        cb.drawRect(sp.x - sz * 0.25f, sp.y - sz * 0.25f, sz * 0.5f, sz * 0.5f,
                                    Math::Color(r, g, b, saturate(lum)));
                    }
                }
            }

            // 3) Mouth Flame Plume + Embers
            if (face_enabled && !fire_particles_.empty())
            {
                if (!vision.faces.empty() && vision.faces.front().valid && soft_glow_tex_ && linear_sampler_)
                {
                    const FaceResult &f = vision.faces.front();
                    if (f.mouth_open || manual_fire_timer_ > 0.0f)
                    {
                        const Point2 mp = view.toScreen(f.mouth_center.x, f.mouth_center.y);
                        const float glow_sz = min_dim * 0.18f * std::max(0.4f, f.jaw_open);
                        cb.drawImageTexture(soft_glow_tex_, linear_sampler_,
                                            mp.x - glow_sz * 0.5f, mp.y - glow_sz * 0.5f,
                                            glow_sz, glow_sz,
                                            premulAdditive(1.0f, 0.52f, 0.12f, 0.55f),
                                            false, Render::Blend2D::Additive);
                    }
                }

                for (const FireParticle &fp : fire_particles_)
                {
                    const float t = saturate(fp.age / std::max(1e-4f, fp.lifetime));
                    const Point2 sp = view.toScreen(fp.x, fp.y);
                    const float grow = fp.is_spark ? (1.0f - 0.5f * t) : (0.75f + 0.95f * std::sin(t * kPi * 0.85f));
                    const float sz = fp.size * min_dim * grow;

                    // Blackbody temperature ramp: white-hot -> golden yellow -> fiery orange -> crimson ember
                    float r = 1.0f, g = 0.95f, b = 0.78f;
                    if (t < 0.25f)
                    {
                        const float k = t / 0.25f;
                        r = 1.0f;
                        g = 0.96f - 0.16f * k;
                        b = 0.82f - 0.62f * k;
                    }
                    else if (t < 0.65f)
                    {
                        const float k = (t - 0.25f) / 0.40f;
                        r = 1.0f;
                        g = 0.80f - 0.52f * k;
                        b = 0.20f - 0.16f * k;
                    }
                    else
                    {
                        const float k = (t - 0.65f) / 0.35f;
                        r = 0.95f - 0.45f * k;
                        g = 0.28f * (1.0f - k);
                        b = 0.04f * (1.0f - k);
                    }
                    const float fade = (1.0f - t) * (fp.is_spark ? 0.95f : 0.78f);
                    const Math::Color col = premulAdditive(r, g, b, fade);

                    RHI::RHITexture *tex = fp.is_spark ? soft_glow_tex_ : (flame_tex_ ? flame_tex_ : soft_glow_tex_);
                    if (tex && linear_sampler_)
                    {
                        const float tilt_deg = std::atan2(fp.vx, std::max(0.05f, -fp.vy)) * (180.0f / kPi) * 0.55f;
                        cb.drawSprite(tex, linear_sampler_,
                                      sp.x - sz * 0.5f, sp.y - sz * 0.65f, sz, sz * 1.30f,
                                      Math::Vec2(0.0f, 0.0f), Math::Vec2(1.0f, 1.0f),
                                      col, Render::Blend2D::Additive, tilt_deg);
                    }
                    else
                    {
                        cb.drawRect(sp.x - sz * 0.3f, sp.y - sz * 0.3f, sz * 0.6f, sz * 0.6f,
                                    Math::Color(r, g, b, saturate(fade)));
                    }
                }
            }

            // 4) Eye-Blink Musical Note Sprites (♪ ♫ ♬ ✦)
            if (face_enabled && !note_particles_.empty())
            {
                for (const NoteParticle &np : note_particles_)
                {
                    const float t = saturate(np.age / std::max(1e-4f, np.lifetime));
                    const float pop = smoothstep(0.0f, 0.12f, t);
                    const float fade = pop * (1.0f - smoothstep(0.62f, 1.0f, t));
                    const Point2 sp = view.toScreen(np.x, np.y);
                    const float sz = np.size * min_dim * (0.85f + 0.25f * pop);

                    // Left eye: aqua/mint melody; Right eye: rose-magenta/gold harmony
                    Math::Color base_col = np.from_right_eye
                        ? ((np.glyph % 2 == 0) ? Math::Color(1.0f, 0.46f, 0.86f, 1.0f)
                                               : Math::Color(1.0f, 0.84f, 0.34f, 1.0f))
                        : ((np.glyph % 2 == 0) ? Math::Color(0.26f, 0.95f, 1.0f, 1.0f)
                                               : Math::Color(0.45f, 1.0f, 0.72f, 1.0f));
                    const Math::Color col(base_col.r * fade, base_col.g * fade, base_col.b * fade, fade);

                    if (note_atlas_tex_ && linear_sampler_)
                    {
                        const int gx = np.glyph & 1;
                        const int gy = (np.glyph >> 1) & 1;
                        const Math::Vec2 uv0(gx * 0.5f, gy * 0.5f);
                        const Math::Vec2 uv1((gx + 1) * 0.5f, (gy + 1) * 0.5f);
                        cb.drawSprite(note_atlas_tex_, linear_sampler_,
                                      sp.x - sz * 0.5f, sp.y - sz * 0.5f, sz, sz,
                                      uv0, uv1, col, Render::Blend2D::Premultiplied, np.rotation_deg);
                    }
                    else
                    {
                        cb.drawRect(sp.x - sz * 0.3f, sp.y - sz * 0.3f, sz * 0.6f, sz * 0.6f, col);
                    }
                }
            }
        }

        float VisionParticleEffects::gestureMeanRadius() const
        {
            if (gesture_particles_.empty()) return 0.0f;
            double sum = 0.0;
            for (const GestureParticle &p : gesture_particles_)
            {
                sum += std::hypot(p.x - palm_pos_.x, p.y - palm_pos_.y);
            }
            return static_cast<float>(sum / static_cast<double>(gesture_particles_.size()));
        }

        float VisionParticleEffects::fireMeanVelocityY() const
        {
            if (fire_particles_.empty()) return 0.0f;
            double sum = 0.0;
            for (const FireParticle &fp : fire_particles_) sum += fp.vy;
            return static_cast<float>(sum / static_cast<double>(fire_particles_.size()));
        }

    } // namespace Vision
} // namespace Genesis
