// A trilinear RGB cube, packed as a row of blue slices. Red increases
// left to right within each tile, green goes down the source image.
#include "common/genesis_shader.h"
#include "common/fg_params.h"

GS_IN(0, vec2, v_uv);
GS_OUT(0, vec4, out_color);
GS_TEX2D(0, 1, u_hdr_color);
GS_TEX2D(0, 2, u_ao_texture); // second linear-clamp slot of fg.composite

void main()
{
    vec4 src = textureLod(u_hdr_color, v_uv, 0.0);
    float n = u_fg1.y;
    bool srgb = u_fg1.z > 0.5;
    vec3 key = clamp(src.rgb, 0.0, 1.0);
    vec3 p = (srgb ? gsLinearToSrgb(key) : key) * (n - 1.0);
    vec2 base = (p.xy + vec2(0.5)) / vec2(n * n, n);
    float slice = floor(p.z);
    vec3 lo = textureLod(u_ao_texture, base + vec2(slice / n, 0.0), 0.0).rgb;
    vec3 hi = textureLod(u_ao_texture, base + vec2(min(slice + 1.0, n - 1.0) / n, 0.0), 0.0).rgb;
    vec3 grade = mix(lo, hi, fract(p.z));
    if (srgb) grade = gsSrgbToLinear(grade);
    out_color = vec4(mix(src.rgb, grade, clamp(u_fg1.x, 0.0, 1.0)), src.a);
}
