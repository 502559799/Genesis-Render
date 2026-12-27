// Single-pass disk gather. Radius is measured in pixels at 1080p.
// Preserve silhouettes by rejecting samples across the focus plane and
// neighbors whose smaller blur disks cannot cover the center pixel.
#include "common/genesis_shader.h"
#include "common/fg_params.h"
#include "common/camera_depth.h"

float circleOfConfusion(float z)
{
    float delta = z - max(u_fg1.x, u_fg0.z);
    float distanceToBand = max(0.0, abs(delta) - max(u_fg1.y, 0.0) * 0.5);
    float radius = clamp(u_fg1.z, 0.0, 80.0) * distanceToBand / max(z, 0.001);
    return sign(delta) * min(radius, clamp(u_fg1.w, 0.0, 16.0)) / (1080.0 * u_fg0.y);
}

void main()
{
    vec4 center = textureLod(u_hdr_color, v_uv, 0.0);
    float coc = circleOfConfusion(-viewPosition(v_uv).z);
    float radius = abs(coc);
    out_color = center;
    if (radius < 0.5) return;

    vec3 sum = center.rgb;
    float total = 1.0;
    vec2 dir = vec2(1.0, 0.0);
    const mat2 turn = mat2(-0.737369, 0.675490, -0.675490, -0.737369);
#ifdef GS_COMPACT_DOF
    const int taps = 8;
#else
    const int taps = 16;
#endif
    for (int i = 0; i < taps; ++i)
    {
        float r = radius * sqrt((float(i) + 0.5) / float(taps));
        vec2 uv = v_uv + dir * r * u_fg0.xy;
        // Match the depth footprint. Bilinear color at a depth edge
        // would pull focused foreground pixels into the blurred background.
        uv = (floor(uv / u_fg0.xy) + 0.5) * u_fg0.xy;
        float sampleCoc = circleOfConfusion(-viewPosition(uv).z);
        float w = smoothstep(-0.5, 0.5, sign(coc) * sampleCoc - r);
        sum += w * textureLod(u_hdr_color, uv, 0.0).rgb;
        total += w;
        dir = turn * dir;
    }
    out_color.rgb = mix(center.rgb, sum / total, smoothstep(0.5, 1.5, radius));
}
