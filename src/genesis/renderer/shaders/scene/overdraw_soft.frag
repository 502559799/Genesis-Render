#include "common/genesis_shader.h"
#include "common/depth_fade.h"

GS_TEX2D(0, 1, u_batch_texture);
GS_TEX2D(0, 2, u_scene_depth);
GS_UBO(0, 3, ParticleDepth)
{
    vec4 u_depth_coeff;
    vec4 u_depth_params;
};
GS_IN(0, vec2, v_uv);
GS_IN(1, vec4, v_color);
GS_IN(2, vec4, v_params);
GS_IN(3, vec4, v_outline);
GS_OUT(0, vec4, out_color);

void main()
{
    float scene = textureLod(u_scene_depth, gl_FragCoord.xy * u_depth_params.xy, 0.0).r;
    float fade = gsDepthFade(scene, gl_FragCoord.z, u_depth_params.z, u_depth_coeff);
    if (fade <= 0.001) discard;
    float a = texture(u_batch_texture, v_uv).a * v_color.a * fade;
    if (v_params.z > 0.0 && a <= v_params.z) discard;
    float w = v_params.w > 0.0 ? v_params.w : 1.0;
    out_color = vec4(w, a <= 0.01 ? w : 0.0, 1.0, 1.0);
}
