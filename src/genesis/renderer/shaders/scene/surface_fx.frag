#include "common/ubo_layout.h"
#include "common/surface_effect.h"

GS_IN(0, vec3, v_world);
GS_IN(1, vec3, v_normal);
GS_IN(2, vec3, v_local);
GS_IN(3, vec2, v_uv);
GS_OUT(0, vec4, out_color);

GS_TEX2D(1, 1, u_base_color);
GS_TEX2D(1, 5, u_emissive);

void main()
{
    vec4 base = u_base_color_factor;
    if (u_texture_mask.x > 0.5) base *= texture(u_base_color, v_uv);
    vec3 emission = u_emissive_factor.rgb * u_emissive_factor.a;
    if (u_material_extra.x > 0.5) emission *= texture(u_emissive, v_uv).rgb;
    out_color = gsSurfaceEffect(base, normalize(v_normal), v_local, v_world);
    out_color.rgb += emission;
}
