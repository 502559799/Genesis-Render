/*
 * Genesis Render - Screen Space Ambient Occlusion (FrameGraph pass).
 *
 * Reconstructs view-space position from the device depth buffer using the
 * inverse projection carried by FgParams, estimates a view-space normal from
 * depth derivatives, then samples a hash-rotated hemisphere kernel and
 * range-checks the stored depth.  Output is a grayscale AO factor in rgb
 * (1 = unoccluded) so the same target can be an RGBA8 texture on all backends.
 */
#include "common/genesis_shader.h"
#include "common/fg_params.h"

GS_IN(0, vec2, v_uv);
GS_OUT(0, vec4, out_color);
GS_TEX2D(0, 1, u_fg_texture);

float gsHash12(vec2 p)
{
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

float gsRawDepth(vec2 uv)
{
    return textureLod(u_fg_texture, uv, 0.0).r;
}

vec3 gsViewPos(vec2 uv, float depth)
{
    float ndc_z = (u_fg3.w > 0.5) ? depth : depth * 2.0 - 1.0;
    vec4 clip = vec4(uv * 2.0 - 1.0, ndc_z, 1.0);
    vec4 view = u_fg_inv_proj * clip;
    return view.xyz / max(view.w, 1e-6);
}

float gsSceneViewZ(vec2 uv)
{
    float d = gsRawDepth(uv);
    return gsViewPos(uv, d).z;
}

void main()
{
    const int SAMPLE_COUNT = 12;
    float depth = gsRawDepth(v_uv);

    // Far plane / sky: no occluders.
    if (depth >= 0.99999)
    {
        out_color = vec4(1.0);
        return;
    }

    vec2 texel = u_fg0.xy;
    vec3 origin = gsViewPos(v_uv, depth);

    // Normal from depth gradients (central differences).
    vec3 pL = gsViewPos(v_uv - vec2(texel.x, 0.0), gsRawDepth(v_uv - vec2(texel.x, 0.0)));
    vec3 pR = gsViewPos(v_uv + vec2(texel.x, 0.0), gsRawDepth(v_uv + vec2(texel.x, 0.0)));
    vec3 pD = gsViewPos(v_uv - vec2(0.0, texel.y), gsRawDepth(v_uv - vec2(0.0, texel.y)));
    vec3 pU = gsViewPos(v_uv + vec2(0.0, texel.y), gsRawDepth(v_uv + vec2(0.0, texel.y)));
    vec3 normal = normalize(cross(pR - pL, pU - pD));
    vec3 to_eye = normalize(-origin);
    if (dot(normal, to_eye) < 0.0)
        normal = -normal;

    // Stable tangent frame.
    vec3 helper = abs(normal.y) < 0.99 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
    vec3 tangent = normalize(cross(helper, normal));
    vec3 bitangent = cross(normal, tangent);

    float radius = max(u_fg1.x, 1e-3);
    float bias = u_fg1.y;
    float intensity = u_fg1.z;
    float power = max(u_fg1.w, 1.0);

    float rotation = gsHash12(floor(gl_FragCoord.xy * 0.75) + 17.0) * 6.2831853;
    float occluded = 0.0;

    for (int i = 0; i < SAMPLE_COUNT; ++i)
    {
        float fi = float(i);
        float angle = fi * 2.399963 + rotation; // golden-angle spiral
        float h = mix(0.15, 1.0, gsHash12(vec2(fi, rotation)));
        vec3 local_dir = vec3(cos(angle) * sqrt(max(0.0, 1.0 - h * h)),
                              sin(angle) * sqrt(max(0.0, 1.0 - h * h)),
                              h);
        vec3 sample_dir = tangent * local_dir.x + bitangent * local_dir.y + normal * local_dir.z;

        // Samples closer to the origin carry more weight.
        float scale = 0.25 + 0.75 * (fi / float(SAMPLE_COUNT));
        vec3 sample_pos = origin + sample_dir * radius * scale;

        vec4 clip = u_fg_proj * vec4(sample_pos, 1.0);
        if (clip.w <= 0.0)
            continue;
        vec3 ndc = clip.xyz / clip.w;
        vec2 sample_uv = ndc.xy * 0.5 + 0.5;
        if (sample_uv.x < 0.0 || sample_uv.x > 1.0 || sample_uv.y < 0.0 || sample_uv.y > 1.0)
            continue;

        float scene_z = gsSceneViewZ(sample_uv);
        // Camera looks down -Z: a less-negative scene z means geometry is
        // closer to the eye than the sample point -> occlusion.
        float range_check = smoothstep(0.0, 1.0, radius / max(abs(origin.z - scene_z), 1e-4));
        if (scene_z > sample_pos.z + bias)
            occluded += range_check;
    }

    float ao = 1.0 - occluded / float(SAMPLE_COUNT) * intensity;
    ao = pow(clamp(ao, 0.0, 1.0), power);
    out_color = vec4(vec3(ao), 1.0);
}
