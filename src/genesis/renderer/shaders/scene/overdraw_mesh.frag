#include "common/genesis_shader.h"
#ifdef GENESIS_WGSL
#define GS_CUSTOM_PER_DRAW_UBO
#endif
#include "common/ubo_layout.h"

GS_IN(0, vec3, v_world_position);
GS_IN(1, vec3, v_normal);
GS_IN(2, vec4, v_tangent);
GS_IN(3, vec2, v_uv0);
GS_IN(4, vec2, v_uv1);
#ifdef GS_SURFACE_LAYER
GS_IN(5, vec3, v_local);
#endif
GS_OUT(0, vec4, out_color);

GS_TEX2D(1, 1, u_base_color);

#ifdef GS_SURFACE_LAYER
#include "common/depth_fade.h"
#include "common/surface_noise.h"
#ifdef GENESIS_MSL
GS_TEX2D(1, 0, u_scene_depth);
#else
GS_TEX2D(2, 2, u_scene_depth);
#endif
#endif

void main()
{
    float alpha = u_base_color_factor.a;
    if (u_texture_mask.x > 0.5 && u_texture_mask.x < 1.5)
        alpha *= texture(u_base_color, v_uv0).a;
    int alpha_mode = int(u_material_params1.y + 0.5);
    if (alpha_mode == GS_ALPHA_MASK && alpha < u_material_params1.x)
        discard;
#ifdef GS_SURFACE_LAYER
    if (u_fx.w > 0.0)
    {
        float z = textureLod(u_scene_depth, gl_FragCoord.xy * u_target.xy, 0.0).r;
        float cov = gsDepthFade(z, gl_FragCoord.z, u_fx.w, u_depth_coeff);
        if (cov <= 0.0) discard;
        alpha *= cov;
    }
    if (u_fx.y >= 1.0) discard;
    if (u_fx.y > 0.0) gsFxEdge(gsFxNoise(gsFxPosition(v_local)));
#endif
    out_color = vec4(1.0, alpha <= 0.01 ? 1.0 : 0.0, 1.0, 1.0);
}
