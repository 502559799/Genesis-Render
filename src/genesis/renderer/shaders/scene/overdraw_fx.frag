#include "common/ubo_layout.h"
#include "common/depth_fade.h"
#include "common/surface_noise.h"

GS_IN(0, vec3, v_world);
GS_IN(1, vec3, v_normal);
GS_IN(2, vec3, v_local);
GS_IN(3, vec2, v_uv);
GS_OUT(0, vec4, out_color);

GS_TEX2D(0, 5, u_scene_depth);
GS_TEX2D(1, 1, u_base_color);

void main()
{
    float alpha = u_base_color_factor.a;
    if (u_texture_mask.x > 0.5)
        alpha *= texture(u_base_color, v_uv).a;
    float cov = 1.0;
    if (u_fx.w > 0.0)
    {
        float z = textureLod(u_scene_depth, gl_FragCoord.xy * u_target.xy, 0.0).r;
        cov = gsDepthFade(z, gl_FragCoord.z, u_fx.w, u_depth_coeff);
    }
    if (cov <= 0.0 || u_fx.y >= 1.0) discard;
    if (u_fx.y > 0.0) gsFxEdge(gsFxNoise(gsFxPosition(v_local)));
    out_color = vec4(1.0, alpha * cov <= 0.01 ? 1.0 : 0.0, 1.0, 1.0);
}
