#include "common/genesis_shader.h"

GS_TEX2D(0, 1, u_batch_texture);
GS_TEX2D(0, 2, u_scene_depth);
GS_UBO(0, 3, ParticleDepth)
{
    vec4 u_depth_coeff; // inverse projection z,w coefficients for device depth
    vec4 u_depth_params; // inverse target size, world-space fade distance, unused
};
GS_IN(0, vec2, v_uv);
GS_IN(1, vec4, v_color);
GS_IN(2, vec4, v_params);
GS_IN(3, vec4, v_outline);
GS_OUT(0, vec4, out_color);

#include "common/depth_fade.h"

void main()
{
    // Both attachments use the same pixel coordinates, even for sub-viewports.
    float scene = textureLod(u_scene_depth, gl_FragCoord.xy * u_depth_params.xy, 0.0).r;
    float fade = gsDepthFade(scene, gl_FragCoord.z, u_depth_params.z, u_depth_coeff);
    if (fade <= 0.001) discard;
    vec4 color = texture(u_batch_texture, v_uv) * v_color;
    float a = color.a * fade;
    if (v_params.z > 0.0 && a <= v_params.z) discard;
    out_color = vec4(color.rgb, a);
}
