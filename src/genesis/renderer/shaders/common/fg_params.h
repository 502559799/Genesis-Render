/*
 * FrameGraph screen-space effect parameter block (set 0 / binding 0).
 * Mirrored byte-for-byte by Genesis::Render::FgParamsUBO in render_ubo.hpp.
 *
 * Every FrameGraph effect pass shares this one block; individual shaders
 * consume the vec4 slots they need.  Like the other blocks, the GL dialect
 * binds it by block name (the RHI maps (set=0,binding=0) to a deterministic
 * uniform-block index), Vulkan uses the explicit set/binding layout.
 */
#ifndef GENESIS_FG_PARAMS_H
#define GENESIS_FG_PARAMS_H

GS_UBO(0, 0, FgParams)
{
    mat4 u_fg_inv_proj; // clip/ndc depth -> view space
    mat4 u_fg_proj;     // view -> clip (sample reprojection)
    vec4 u_fg0;         // xy = source texel (1/w,1/h), z = near, w = far
    vec4 u_fg1;         // x = radius, y = bias, z = intensity/threshold, w = power
    vec4 u_fg2;         // xy = blur direction (texel-scaled), z = exposure, w = gamma
    vec4 u_fg3;         // x = tonemap mode, y = flip uv.y, z = bloom strength,
                        // w = depth zero-to-one (1) vs [-1,1] (0)
    vec4 u_fg4;         // x = AO enabled, y = bloom enabled, z = threshold/knee, w = reserved
    vec4 u_fg5;         // reserved
};

#endif // GENESIS_FG_PARAMS_H
