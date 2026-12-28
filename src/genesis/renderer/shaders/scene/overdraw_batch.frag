#include "common/genesis_shader.h"

GS_TEX2D(0, 1, u_batch_texture);

GS_IN(0, vec2, v_uv);
GS_IN(1, vec4, v_color);
GS_IN(2, vec4, v_params);
GS_IN(3, vec4, v_outline);

GS_OUT(0, vec4, out_color);

void main()
{
    vec4 tex = texture(u_batch_texture, v_uv);
    float d = tex.r;
    float aa = max(fwidth(d) * 0.75, 1e-4);
    float w = v_params.w > 0.0 ? v_params.w : 1.0;
    if (v_params.x < 0.5)
    {
        float a = tex.a * v_color.a;
        if (v_params.z > 0.0 && a <= v_params.z) discard;
        out_color = vec4(w, a <= 0.01 ? w : 0.0, 1.0, 1.0);
        return;
    }
    float fill = smoothstep(0.5 - aa, 0.5 + aa, d);
    float a = v_params.y > 0.0
        ? mix(v_outline.a * smoothstep(0.5 - v_params.y - aa, 0.5 - v_params.y + aa, d), v_color.a, fill)
        : v_color.a * fill;
    if (a < 0.003) discard;
    out_color = vec4(w, 0.0, 1.0, 1.0);
}
