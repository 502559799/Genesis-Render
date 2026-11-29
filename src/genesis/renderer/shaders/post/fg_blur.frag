/*
 * FrameGraph separable Gaussian blur (used for both the SSAO blur and the
 * Bloom pyramid ping-pong).  The caller supplies the direction vector in
 * source-texel units already scaled by the blur radius through u_fg2.xy.
 */
#include "common/genesis_shader.h"
#include "common/fg_params.h"

GS_IN(0, vec2, v_uv);
GS_OUT(0, vec4, out_color);
GS_TEX2D(0, 1, u_fg_texture);

void main()
{
    vec2 d = u_fg2.xy;
    vec3 c = texture(u_fg_texture, v_uv).rgb * 0.2270270270;
    c += texture(u_fg_texture, v_uv + d * 1.3846153846).rgb * 0.3162162162;
    c += texture(u_fg_texture, v_uv - d * 1.3846153846).rgb * 0.3162162162;
    c += texture(u_fg_texture, v_uv + d * 3.2307692308).rgb * 0.0702702703;
    c += texture(u_fg_texture, v_uv - d * 3.2307692308).rgb * 0.0702702703;
    out_color = vec4(c, 1.0);
}
