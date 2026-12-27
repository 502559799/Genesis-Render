// Planar screen-space reflection. The receiver is the visible surface
// at a selected world height. Never replace IBL on a miss or an occluder.
#include "common/genesis_shader.h"
#include "common/fg_params.h"
#include "common/camera_depth.h"

vec2 projectPoint(vec3 p)
{
    vec4 clip = u_fg_proj * vec4(p, 1.0);
    return clip.xy / max(clip.w, 1e-5) * 0.5 + 0.5;
}

// The depth sampler is nearest. Use the selected texel's center when
// reconstructing height, or a grazing ray can spuriously hit its own plane.
vec3 surfaceAt(vec2 uv)
{
    vec2 pixel = (floor(clamp(uv, vec2(0.0), 1.0 - u_fg0.xy) / u_fg0.xy) + 0.5) * u_fg0.xy;
    return viewPosition(pixel);
}

void main()
{
    vec4 src = textureLod(u_hdr_color, v_uv, 0.0);
    out_color = src;
    vec3 p = viewPosition(v_uv);
    vec3 n = normalize(u_fg2.xyz);
    float height = dot(n, p) + u_fg2.w;
    float tolerance = max(0.001, abs(p.z) * 0.0004);
    if (u_fg2.w <= 0.0 || abs(height) > tolerance || -p.z >= u_fg0.w * 0.9999) return;
    vec3 incident = u_fg3.x > 0.5 ? vec3(0.0, 0.0, -1.0) : normalize(p);
    if (dot(n, incident) >= -0.001) return;
    vec3 ray = reflect(incident, n);
    float reach = clamp(u_fg1.z, 0.01, 500.0);
    // Advance in screen pixels. A fixed world-space stride skips thin
    // silhouettes and undersamples nearby reflectors. Homogeneous weights
    // recover the view-space distance at each projected sample.
    if (ray.z > 0.0) reach = min(reach, (-p.z - u_fg0.z) / ray.z);
    vec3 end = p + reach * ray;
    vec2 delta = projectPoint(end) - v_uv;
    vec2 room = mix(v_uv, 1.0 - v_uv, greaterThan(delta, vec2(0.0)));
    vec2 limits = room / max(abs(delta), vec2(1e-6));
    float span = min(1.0, min(limits.x, limits.y));
    float pixels = max(abs(delta.x) / u_fg0.x, abs(delta.y) / u_fg0.y) * span;
    if (pixels < 1.0) return;
    float steps = min(ceil(pixels), clamp(u_fg3.y, 8.0, 96.0));
    float ratio = u_fg3.x > 0.5 ? 1.0 : end.z / p.z;
    float prev = 0.0;
    bool inFront = true;
    float thickness = clamp(u_fg1.w, 0.001, 2.0);
    for (int i = 1; i <= 96; ++i)
    {
        if (float(i) > steps) break;
        float t = float(i) * span / steps;
        float travel = reach * t / mix(ratio, 1.0, t);
        vec2 uv = v_uv + t * delta;
        float rayZ = p.z + travel * ray.z;
        // A subpixel step can still read the origin texel. Exclude
        // the receiver itself from both the march and the refinement.
        vec3 samplePos = surfaceAt(uv);
        bool behind = samplePos.z > rayZ && dot(n, samplePos) + u_fg2.w > tolerance;
        if (behind && inFront)
        {
            float a = prev, b = travel;
            for (int j = 0; j < 5; ++j)
            {
                float mid = (a + b) * 0.5;
                vec3 probe = p + mid * ray;
                vec3 candidate = surfaceAt(projectPoint(probe));
                if (candidate.z > probe.z && dot(n, candidate) + u_fg2.w > tolerance) b = mid;
                else a = mid;
            }
            vec3 hit = p + b * ray;
            vec2 hitUV = projectPoint(hit);
            vec3 surface = surfaceAt(hitUV);
            if (abs(surface.z - hit.z) > thickness || dot(n, surface) + u_fg2.w < tolerance)
            {
                // A discontinuity crossed the ray without intersecting it.
                // Resume only after returning in front of visible geometry.
                inFront = false;
                prev = travel;
                continue;
            }
            vec2 edge = min(hitUV, 1.0 - hitUV);
            float fade = smoothstep(0.0, 0.055, min(edge.x, edge.y)) * (1.0 - smoothstep(0.7, 1.0, b / reach));
            float fresnel = 0.45 + 0.55 * pow(clamp(1.0 + dot(n, incident), 0.0, 1.0), 5.0);
            vec3 reflected = textureLod(u_hdr_color, hitUV, 0.0).rgb;
            out_color.rgb = mix(src.rgb, reflected, clamp(u_fg1.x, 0.0, 1.0) * fade * fresnel);
            break;
        }
        inFront = !behind;
        prev = travel;
    }
}
