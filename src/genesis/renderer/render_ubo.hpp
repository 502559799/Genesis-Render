/*
 * Genesis Render - GPU uniform block layouts (C++ mirror of the GLSL)
 *
 * !!! Must match src/genesis/renderer/shaders/common/ubo_layout.h (and the
 *     blocks declared inline in the post / batch / ui shaders) exactly !!!
 * Only mat4 / vec4 members are used, so std140 layout is trivial: every
 * member is 16-byte aligned and the struct sizes below are multiples of 16.
 * static_asserts guard against accidental drift.
 */
#ifndef __GENESIS_RENDER_UBO_HPP__
#define __GENESIS_RENDER_UBO_HPP__

#include "foundation_layer/math/math.hpp"
#include "renderer/shaders/common/material_ops.h"

#include <cstdint>
#include <string>

namespace Genesis
{
    namespace Render
    {
        static constexpr uint32_t kMaxLights = 128; // == GS_MAX_LIGHTS

        // Matches GLSL mat4 / vec4 in std140.
        struct alignas(16) GpuMat4
        {
            float m[16];
            static GpuMat4 from(const Math::Mat4 &src)
            {
                GpuMat4 out;
                for (int i = 0; i < 16; ++i) out.m[i] = src.m[i];
                return out;
            }
            static GpuMat4 identity() { return from(Math::Mat4::identity()); }
        };

        struct alignas(16) GpuVec4
        {
            float x = 0, y = 0, z = 0, w = 0;
            GpuVec4() {}
            GpuVec4(float x_, float y_, float z_, float w_) : x(x_), y(y_), z(z_), w(w_) {}
            static GpuVec4 from(const Math::Vec3 &v, float w_) { return GpuVec4(v.x, v.y, v.z, w_); }
            static GpuVec4 from(const Math::Vec4 &v) { return GpuVec4(v.x, v.y, v.z, v.w); }
            static GpuVec4 from(const Math::Color &c) { return GpuVec4(c.r, c.g, c.b, c.a); }
        };

        //==================================================================
        // set 0 / binding 0 (dynamic, one slice per rendered view)
        //==================================================================
        struct PerFrameUBO
        {
            GpuMat4 view;
            GpuMat4 projection;
            GpuMat4 view_projection;
            GpuMat4 inv_view_projection;
            GpuMat4 inv_view;
            GpuVec4 camera_position; // xyz eye, w = vertical fov (radians)
            GpuVec4 frame_params;    // time, delta, frame index, exposure
            GpuVec4 viewport_params; // width, height, 1/w, 1/h
            GpuVec4 backend_params;  // unused, depth zero-to-one, unused, unused
        };
        static_assert(sizeof(PerFrameUBO) == 384, "PerFrameUBO must match the GLSL layout");

        //==================================================================
        // set 0 / binding 1 (dynamic, one slice per frame)
        //==================================================================
        struct GpuLight
        {
            GpuVec4 position_range;  // xyz position, w range
            GpuVec4 direction_cone;  // xyz direction, w unused
            GpuVec4 color_intensity; // rgb linear, w intensity
            GpuVec4 type_params;     // type, cos(inner), cos(outer), enabled
        };
        static_assert(sizeof(GpuLight) == 64, "GpuLight must match the GLSL layout");

        struct LightsUBO
        {
            GpuLight lights[kMaxLights];
            GpuVec4 light_count_params;    // x = total count, y = directional count, z = forward+ enabled, w = fp debug heatmap
            GpuVec4 ambient_color;         // rgb, w = intensity
            GpuMat4 shadow_matrices[4];    // world -> light clip for cascades 0..3
            GpuVec4 shadow_splits;         // view-space far split distances [c0, c1, c2, c3]
            GpuVec4 shadow_cascade_scales; // per-cascade radius scale relative to cascade 0
            GpuVec4 shadow_params;         // enabled, 1/atlas_size, depth bias, normal bias
            GpuVec4 shadow_options;        // pcf radius, strength, cascade count (1..4), debug cascades (0/1)
            GpuVec4 fp_grid_params;        // tile_size, tiles_x, tiles_y, max_lights_per_tile
        };
        static_assert(sizeof(LightsUBO) == 8560, "LightsUBO must match the GLSL layout");

        //==================================================================
        // set 0 / binding 2 (dynamic, one slice per frame)
        //==================================================================
        struct EnvironmentUBO
        {
            GpuVec4 env_params;   // intensity, cos(rotation), sin(rotation), show skybox
            GpuVec4 ibl_params;   // use IBL, prefilter mip count, sky mode, unused
            GpuVec4 sky_tint;
            GpuVec4 ground_tint;
        };
        static_assert(sizeof(EnvironmentUBO) == 64, "EnvironmentUBO must match the GLSL layout");

        //==================================================================
        // set 1 / binding 0 (dynamic, one slice per material per frame)
        //==================================================================
        struct MaterialUBO
        {
            GpuVec4 base_color_factor; // linear rgba
            GpuVec4 emissive_factor;   // linear rgb, a = strength
            GpuVec4 params0;           // metallic, roughness, normal scale, occlusion strength
            GpuVec4 params1;           // alpha cutoff, alpha mode, double sided, shading model
            GpuVec4 texture_mask;      // base colour, metallic-roughness, normal, occlusion (0/1)
            GpuVec4 extra;             // emissive tex + (coat, coat roughness, transmission) or (SSS, sheen, sheen roughness)
            GpuVec4 uv_transform;      // uv scale xy, uv offset zw
            GpuVec4 color2;            // Lit: IOR, anisotropy, rotation, thickness. SSS/Cloth: tint + thickness
        };
        static_assert(sizeof(MaterialUBO) == 128, "MaterialUBO must match the GLSL layout");
        struct PhysicalMaterialUBO
        {
            MaterialUBO base;
            GpuVec4 sheen; // linear tint times strength, roughness
            GpuVec4 attenuation; // transmittance at reference distance, distance
            GpuVec4 maps; // enabled textures, UV1 channel mask, coat normal scale, background valid
        };
        static_assert(sizeof(PhysicalMaterialUBO) == 176);

        struct MaterialGraphCode
        {
            GpuVec4 outputs;
            GpuVec4 instructions[GS_GRAPH_LIMIT];
        };
        struct GraphMaterialUBO
        {
            PhysicalMaterialUBO surface;
            MaterialGraphCode code;
        };
        static_assert(sizeof(GraphMaterialUBO) == 176 + 16 * (GS_GRAPH_LIMIT + 1));

        //==================================================================
        // set 2 / binding 0 (dynamic offset per draw)
        //==================================================================
        struct PerDrawUBO
        {
            GpuMat4 model;
            GpuMat4 normal_matrix;
            GpuVec4 object_params; // pick id, wireframe, unused, unused
        };
        static_assert(sizeof(PerDrawUBO) == 144, "PerDrawUBO must match the GLSL layout");

        //==================================================================
        // IBL bake passes (set 0 / binding 0 of the bake pipelines)
        //==================================================================
        struct IblParamsUBO
        {
            GpuVec4 a; // face index, roughness, mip level, sample count
            GpuVec4 b; // cos(env rotation), sin(env rotation), unused, unused
        };
        static_assert(sizeof(IblParamsUBO) == 32, "IblParamsUBO must match the GLSL layout");

        //==================================================================
        // Fullscreen post / blit pass (post/effects.frag, set 0 / binding 0)
        //==================================================================
        struct PostParamsUBO
        {
            GpuVec4 a;    // exposure, gamma, tonemap mode, flip uv.y
            GpuVec4 b;    // vignette, saturation, time, effect id
            GpuVec4 c;    // effect parameters (strength, radius / size, extra, extra)
            GpuVec4 d;    // source texel size xy, apply tone mapping (0/1), unused
            GpuVec4 tint; // colour parameter of the effect
        };
        static_assert(sizeof(PostParamsUBO) == 80, "PostParamsUBO must match the GLSL layout");

        //==================================================================
        // FrameGraph screen-space effects (SSAO / blur / bloom / composite)
        //
        // One shared std140 block (set 0 / binding 0 of each effect layout).
        // Every effect shader may consume the subset it needs; the block size
        // is fixed so descriptor ranges and the uniform ring stay simple.
        //==================================================================
        struct FgParamsUBO
        {
            GpuMat4 inv_projection; // view-space position reconstruction
            GpuMat4 projection;
            GpuVec4 p0; // xy = source texel (1/w,1/h), z = near, w = far
            GpuVec4 p1; // x = radius, y = bias, z = intensity/threshold, w = power/ratio
            GpuVec4 p2; // x = direction x (blur), y = direction y, z = exposure, w = gamma
            GpuVec4 p3; // x = tonemap mode, y = flip uv.y, z = bloom strength, w = flags
            GpuVec4 p4; // reserved / colour tint
            GpuVec4 p5; // reserved
        };
        static_assert(sizeof(FgParamsUBO) == 224, "FgParamsUBO must match the GLSL FgParams block");

        //==================================================================
        // Batched 2D / 3D primitives and SDF text (ui/batch.*, set 0 / binding 0)
        //==================================================================
        struct BatchParamsUBO
        {
            GpuMat4 view_proj; // world (3D) or target pixel space (2D) -> clip
            GpuVec4 params;    // unused or projected billboard axes
            GpuVec4 cutout = GpuVec4(0.0f, 0.0f, 1.0f, 1.0f); // tight UV bounds (u0, v0, u1, v1)
            GpuVec4 extra = GpuVec4(0.0f, 0.0f, 1.0f, 0.0f);  // chamfer, alpha cutoff, overdraw weight, unused
        };
        static_assert(sizeof(BatchParamsUBO) == 112, "BatchParamsUBO must match the GLSL layout");

        struct SurfaceFxUBO
        {
            GpuVec4 effect, shape, edge, coefficients, target;
        };
        static_assert(sizeof(SurfaceFxUBO) == 80);

        struct ParticleDepthUBO
        {
            GpuVec4 coefficients;
            GpuVec4 params;
        };

        struct ParticleInstance
        {
            GpuVec4 position_size, color, spin;
        };
        static_assert(sizeof(ParticleInstance) == 48);
        constexpr uint32_t kParticleChunkSize = 256; // scene/particle_mesh.vert

        //==================================================================
        // Shading / tone mapping / sky enums (mirror GS_* in the shaders)
        //==================================================================
        enum class ShadingMode : uint32_t
        {
            CookTorrance = 0,
            BlinnPhong = 1,
            Unlit = 2,
        };

        enum class SkyMode : uint32_t
        {
            Procedural = 0,
            Equirect = 1,
            Cubemap = 2,
        };

        enum class TonemapMode : uint32_t
        {
            None = 0,
            Reinhard = 1,
            Aces = 2,
        };

        // Fullscreen effects available to the built-in post stack and to
        // CommandBuffer::blit (mirrors the switch in post/effects.frag).
        enum class PostEffect : uint32_t
        {
            None = 0,
            Invert = 1,
            Grayscale = 2,
            Sepia = 3,
            Blur = 4,
            Edge = 5,
            Pixelate = 6,
            Vignette = 7,
            Scanline = 8,
            Chromatic = 9,
            Tint = 10,
            Posterize = 11,
            Count
        };
        const char *postEffectName(PostEffect effect);
        bool postEffectFromName(const std::string &name, PostEffect &out);

    } // namespace Render
} // namespace Genesis

#endif /* __GENESIS_RENDER_UBO_HPP__ */
