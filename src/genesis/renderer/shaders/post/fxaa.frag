// Single-frame directional edge resolve. Evaluate contrast in perceptual
// luma but blend in the input's original color space.
#include "common/genesis_shader.h"
#include "common/fg_params.h"
#include "common/post_output.h"

GS_IN(0, vec2, v_uv);
GS_OUT(0, vec4, out_color);
GS_TEX2D(0, 1, u_fg_texture);

vec3 sampleColor(vec2 uv) { return textureLod(u_fg_texture, uv, 0.0).rgb; }
float luma(vec3 c)
{
    float y = max(dot(c, vec3(0.299, 0.587, 0.114)), 0.0);
    return u_fg3.x > 0.5 ? y : sqrt(y);
}

vec4 resolveEdge(vec2 uv)
{
    vec2 t = u_fg0.xy;
    vec4 src = textureLod(u_fg_texture, uv, 0.0);
    float m = luma(src.rgb);
    float nw = luma(sampleColor(uv - t));
    float ne = luma(sampleColor(uv + vec2(t.x, -t.y)));
    float sw = luma(sampleColor(uv + vec2(-t.x, t.y)));
    float se = luma(sampleColor(uv + t));
    float lo = min(m, min(min(nw, ne), min(sw, se)));
    float hi = max(m, max(max(nw, ne), max(sw, se)));
    if (hi - lo <= max(clamp(u_fg1.z, 0.0, 1.0), hi * clamp(u_fg1.y, 0.0, 1.0))) return src;

    vec2 d = vec2(sw + se - nw - ne, nw + sw - ne - se);
    float reduce = max((nw + ne + sw + se) * 0.03125, 0.0078125);
    d = clamp(d / (min(abs(d.x), abs(d.y)) + reduce), -8.0, 8.0) * t;
    vec3 inner = 0.5 * (sampleColor(uv - d / 6.0) + sampleColor(uv + d / 6.0));
    vec3 outer = 0.5 * inner + 0.25 * (sampleColor(uv - d * 0.5) + sampleColor(uv + d * 0.5));
    float y = luma(outer);
    vec3 resolved = y < lo || y > hi ? inner : outer;
    src.rgb = mix(src.rgb, resolved, clamp(u_fg1.x, 0.0, 1.0));
    return src;
}

void main()
{
    vec2 uv = v_uv;
    if (u_fg3.y > 0.5) uv.y = 1.0 - uv.y;
    out_color = gsPostOutput(resolveEdge(uv));
}
