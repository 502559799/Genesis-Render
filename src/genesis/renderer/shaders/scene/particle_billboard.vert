// Instance attributes reference the compute output without CPU expansion.
#include "common/genesis_shader.h"
GS_UBO(0, 0, BatchParams)
{
    mat4 u_batch_view_proj;
    vec4 u_batch_params; // projected camera right.xy and up.xy
    vec4 u_batch_cutout; // tight UV bounds (u0, v0, u1, v1)
    vec4 u_batch_extra;  // x = corner chamfer, y = alpha cutoff, z = overdraw weight, w = unused
};
GS_IN(0, vec4, a_position_size);
GS_IN(1, vec4, a_color);
GS_IN(2, vec4, a_spin);
GS_OUT(0, vec2, v_uv);
GS_OUT(1, vec4, v_color);
GS_OUT(2, vec4, v_params);
GS_OUT(3, vec4, v_outline);

void main()
{
#if defined(GENESIS_GLSL)
    int i = gl_VertexID;
#else
    int i = gl_VertexIndex;
#endif
    vec2 st;
    if (i < 6)
    {
        st = vec2((i == 1 || i == 2 || i == 4) ? 1.0 : 0.0,
                  (i == 2 || i >= 4) ? 1.0 : 0.0);
    }
    else
    {
        // 6-triangle chamfered octagon (vertices 6..23) trims empty sprite corners before rasterisation.
        int k = i - 6;
        int tri = k / 3;
        int corner = k - tri * 3;
        int idx = corner == 0 ? 0 : (tri + corner);
        float ch = clamp(u_batch_extra.x, 0.0, 0.48);
        float hi = 1.0 - ch;
        if (idx == 0)      st = vec2(ch, 0.0);
        else if (idx == 1) st = vec2(hi, 0.0);
        else if (idx == 2) st = vec2(1.0, ch);
        else if (idx == 3) st = vec2(1.0, hi);
        else if (idx == 4) st = vec2(hi, 1.0);
        else if (idx == 5) st = vec2(ch, 1.0);
        else if (idx == 6) st = vec2(0.0, hi);
        else               st = vec2(0.0, ch);
    }
    vec2 uv = mix(u_batch_cutout.xy, u_batch_cutout.zw, st);
    vec2 p = (uv - 0.5) * vec2(1,-1) * a_position_size.w;
    float c = cos(a_spin.x), s = sin(a_spin.x);
    vec2 offset = mat2(c,s,-s,c) * p;
    // The WebGPU translator flips Y when writing the position built-in.
    // Complete the offset before that single write on every backend.
    vec4 clip = u_batch_view_proj * vec4(a_position_size.xyz, 1.0);
    clip.xy += u_batch_params.xy * offset.x + u_batch_params.zw * offset.y;
    gl_Position = clip;
    v_color = a_color;
    v_uv = uv;
    v_params = vec4(0.0, 0.0, u_batch_extra.y, u_batch_extra.z);
    v_outline = vec4(0);
}
