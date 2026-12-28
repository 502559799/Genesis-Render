// Transparent overdraw debug view:
//   u_fg1.x < 0.5 : prepare target (clear RGB to 0, stash dimmed opaque luminance in A)
//   u_fg1.x >= 0.5: map accumulated effective fillrate cost in R onto a thermal ramp
#include "common/genesis_shader.h"
#include "common/fg_params.h"

GS_IN(0, vec2, v_uv);
GS_OUT(0, vec4, out_color);
GS_TEX2D(0, 1, u_fg_texture);

vec3 heatColor(float cost)
{
    vec3 c0 = vec3(0.03, 0.10, 0.42); // 0.25x (single half-res layer)
    vec3 c1 = vec3(0.05, 0.34, 0.98); // 1x
    vec3 c2 = vec3(0.04, 0.85, 0.92); // 2x
    vec3 c4 = vec3(0.36, 0.98, 0.14); // 4x
    vec3 c6 = vec3(1.55, 0.58, 0.03); // 6x
    vec3 c8 = vec3(2.35, 0.08, 0.05); // 8x
    vec3 c12 = vec3(3.40, 0.22, 2.80); // 12x
    vec3 c20 = vec3(5.00, 4.60, 5.00); // 20x+

    if (cost <= 0.25) return mix(vec3(0.01, 0.03, 0.14), c0, clamp(cost / 0.25, 0.0, 1.0));
    if (cost <= 1.0)  return mix(c0, c1, (cost - 0.25) / 0.75);
    if (cost <= 2.0)  return mix(c1, c2, cost - 1.0);
    if (cost <= 4.0)  return mix(c2, c4, (cost - 2.0) / 2.0);
    if (cost <= 6.0)  return mix(c4, c6, (cost - 4.0) / 2.0);
    if (cost <= 8.0)  return mix(c6, c8, (cost - 6.0) / 2.0);
    if (cost <= 12.0) return mix(c8, c12, (cost - 8.0) / 4.0);
    return mix(c12, c20, clamp((cost - 12.0) / 8.0, 0.0, 1.0));
}

void main()
{
    vec4 src = textureLod(u_fg_texture, v_uv, 0.0);
    if (u_fg1.x < 0.5)
    {
        vec3 mapped = max(src.rgb, vec3(0.0));
        mapped = mapped / (vec3(1.0) + mapped);
        out_color = vec4(0.0, 0.0, 0.0, gsLuminance(mapped));
        return;
    }

    vec3 bg = vec3(max(src.a, 0.0) * 0.24);
    if (src.r <= 0.01)
    {
        out_color = vec4(bg, 1.0);
        return;
    }
    vec3 heat = heatColor(src.r);
    out_color = vec4(mix(bg, heat, 0.90), 1.0);
}
