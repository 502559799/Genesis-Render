// Keep the cutoff and opacity cap with each point across a global depth sort.
#include "common/genesis_shader.h"
GS_IN(0, vec2, v_sigma_uv);
GS_IN(1, vec4, v_color);
GS_IN(2, vec2, v_alpha_limits);
GS_OUT(0, vec4, out_color);

void main()
{
    float r2 = dot(v_sigma_uv, v_sigma_uv);
    if (r2 > 11.1) discard;
    // Projection checks the authored cap. The optional tail cutoff is relative
    // to the uncapped peak and can exceed the cap even for a visible point.
    float raw_alpha = v_color.a * exp(-0.5 * r2);
    if (raw_alpha < v_alpha_limits.x) discard;
    float a = min(v_alpha_limits.y, raw_alpha);
    out_color = vec4(v_color.rgb * a, a);
}
