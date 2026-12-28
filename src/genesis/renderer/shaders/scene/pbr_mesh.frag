/*
 * Genesis Render - PBR mesh pass (fragment)
 *
 * Direct light : Cook-Torrance GGX *or* Blinn-Phong (selected per material via
 *                u_material_params1.w), both with Schlick Fresnel, Smith
 *                geometry and the metallic-roughness workflow.
 * Indirect light: split-sum IBL
 *                - diffuse  : irradiance cubemap sampled with N
 *                - specular : prefiltered cubemap sampled with R at a
 *                             roughness derived mip
 *                - BRDF     : integration LUT (scale, bias)
 *                When no IBL is bound the shader falls back to a procedural
 *                gradient sky so that the scene never renders pure black.
 *
 * Colour textures (base colour / emissive) are uploaded as sRGB formats, so
 * the hardware already returns linear values here.
 */
#include "common/genesis_shader.h"
// WGSL group 2 belongs to the vertex path (direct, instanced or meshlet).
#ifdef GENESIS_WGSL
#define GS_CUSTOM_PER_DRAW_UBO
#endif
#include "common/ubo_layout.h"
#include "common/pbr.h"

GS_IN(0, vec3, v_world_position);
GS_IN(1, vec3, v_normal);
GS_IN(2, vec4, v_tangent);
GS_IN(3, vec2, v_uv0);
GS_IN(4, vec2, v_uv1);
#ifdef GS_MESHLET
GS_IN(5, vec4, v_meshlet_info);
#endif

GS_OUT(0, vec4, out_color);

GS_TEXCUBE(0, 3, u_irradiance_map);
GS_TEXCUBE(0, 4, u_prefilter_map);
GS_TEX2D(0, 5, u_brdf_lut);
GS_TEX2D(0, 6, u_light_grid);
GS_TEX2D(0, 7, u_shadow_map);
GS_TEX2D(1, 1, u_base_color);
GS_TEX2D(1, 2, u_metallic_roughness);
GS_TEX2D(1, 3, u_normal);
GS_TEX2D(1, 4, u_occlusion);
GS_TEX2D(1, 5, u_emissive);

#ifdef GS_MATERIAL_GRAPH
#include "common/material_graph.h"
#endif

vec3 gsProceduralSky(vec3 dir)
{
    float t = gsSaturate(dir.y * 0.5 + 0.5);
    vec3 sky = mix(u_ground_tint.rgb, u_sky_tint.rgb, t);
    // Cheap sun disc so that reflections have a highlight even without IBL.
    float sun = pow(gsSaturate(dot(normalize(dir), normalize(vec3(0.4, 0.6, 0.3)))), 256.0);
    return sky * u_env_params.x + vec3(sun * 8.0);
}

#ifdef GS_ADVANCED
#include "common/advanced_pbr.h"
#define GS_LIGHT_EVAL gsLayeredLight
#else
#define GS_LIGHT_EVAL gsEvaluateDirectLight
#endif

//----------------------------------------------------------------------
#ifdef GS_SURFACE_LAYER
GS_IN(5, vec3, v_local);
#include "common/surface_effect.h"
#endif

// Cascaded directional shadows (CSM, 1..4 cascades packed in a 2x2 atlas).
// The shadow map stores light-space gl_FragCoord.z in its red channel
// (RGBA16F colour target), avoiding depth-compare sampler differences across
// OpenGL, Vulkan, Metal and WebGPU.  Uses 16-tap rotated Vogel Disk PCF
// with cascade-scaled normal/slope bias and smooth inter-cascade blending.
//----------------------------------------------------------------------
mat4 gsShadowMatrix(int c)
{
    if (c == 0) return u_shadow_matrices[0];
    if (c == 1) return u_shadow_matrices[1];
    if (c == 2) return u_shadow_matrices[2];
    return u_shadow_matrices[3];
}

float gsShadowSplit(int c)
{
    if (c == 0) return u_shadow_splits.x;
    if (c == 1) return u_shadow_splits.y;
    if (c == 2) return u_shadow_splits.z;
    return u_shadow_splits.w;
}

float gsShadowScale(int c)
{
    if (c == 0) return u_shadow_cascade_scales.x;
    if (c == 1) return u_shadow_cascade_scales.y;
    if (c == 2) return u_shadow_cascade_scales.z;
    return u_shadow_cascade_scales.w;
}

float gsSampleCascadeShadow(int c, int cascade_count, vec3 world_pos, vec3 N, vec3 L)
{
    float scale = max(gsShadowScale(c), 1.0);
    float NoL = clamp(dot(N, L), 0.0, 1.0);
    float normal_bias = u_shadow_params.w * scale * (1.0 - 0.45 * NoL);
    float slope_bias = u_shadow_params.z * mix(2.5, 1.0, NoL) * sqrt(scale);

    vec3 biased_pos = world_pos + N * normal_bias;
    vec4 lp = gsShadowMatrix(c) * vec4(biased_pos, 1.0);
    if (abs(lp.w) < 1e-6)
        return 1.0;
    vec3 proj = lp.xyz / lp.w;

    // u_backend_params.y = 1 when depth clip range is [0,1] (VK/Metal/WebGPU),
    // 0 for OpenGL's [-1,1] which must be remapped to [0,1].
    float current_depth = (u_backend_params.y > 0.5) ? proj.z : proj.z * 0.5 + 0.5;
    vec2 tile_uv = proj.xy * 0.5 + 0.5;

    if (tile_uv.x <= 0.0 || tile_uv.x >= 1.0 || tile_uv.y <= 0.0 || tile_uv.y >= 1.0 ||
        current_depth <= 0.0 || current_depth >= 1.0)
        return 1.0;

    vec2 tile_origin = vec2(0.0);
    float tile_scale = 1.0;
    if (cascade_count > 1)
    {
        float col = (c == 1 || c == 3) ? 1.0 : 0.0;
        float row = (c >= 2) ? 1.0 : 0.0;
        tile_origin = vec2(col, row) * 0.5;
        tile_scale = 0.5;
    }

    float atlas_texel = u_shadow_params.y;
    vec2 atlas_uv = tile_origin + tile_uv * tile_scale;
    vec2 uv_min = tile_origin + vec2(atlas_texel * 1.5);
    vec2 uv_max = tile_origin + vec2(tile_scale) - vec2(atlas_texel * 1.5);

    // Constant loop bounds let mobile drivers unroll the disk on both paths.
#ifdef GS_COMPACT_PCF
    const int taps = 4;
#else
    const int taps = 16;
#endif
    float ign = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    float angle0 = ign * 6.28318530718;
    float radius = max(u_shadow_options.x, 0.0) * atlas_texel;

    float lit_sum = 0.0;
    for (int tap = 0; tap < taps; ++tap)
    {
        float r = sqrt((float(tap) + 0.5) / float(taps));
        float theta = float(tap) * 2.3999632297 + angle0;
        vec2 offset = vec2(cos(theta), sin(theta)) * (r * radius);
        vec2 sample_uv = clamp(atlas_uv + offset, uv_min, uv_max);
        float map_depth = textureLod(u_shadow_map, sample_uv, 0.0).r;
        lit_sum += (current_depth - slope_bias <= map_depth) ? 1.0 : 0.0;
    }
    return lit_sum * (1.0 / float(taps));
}

float gsShadowFactor(vec3 world_pos, vec3 N, vec3 L, out int out_cascade)
{
    out_cascade = -1;
    if (u_shadow_params.x < 0.5)
        return 1.0;

    int cascade_count = clamp(int(u_shadow_options.z + 0.5), 1, 4);
    float view_z = -(u_view * vec4(world_pos, 1.0)).z;
    float max_dist = gsShadowSplit(cascade_count - 1);
    if (view_z <= 0.0 || view_z > max_dist)
        return 1.0;

    int c = cascade_count - 1;
    if (view_z <= u_shadow_splits.x) c = 0;
    else if (cascade_count > 1 && view_z <= u_shadow_splits.y) c = 1;
    else if (cascade_count > 2 && view_z <= u_shadow_splits.z) c = 2;
    out_cascade = c;

    float shadow = gsSampleCascadeShadow(c, cascade_count, world_pos, N, L);

    // Smooth 12% cascade transition band to hide seams between adjacent splits.
    if (c + 1 < cascade_count)
    {
        float split_far = gsShadowSplit(c);
        float split_near = (c == 0) ? 0.0 : gsShadowSplit(c - 1);
        float blend_band = max((split_far - split_near) * 0.12, 0.25);
        if (view_z > split_far - blend_band)
        {
            float t = clamp((view_z - (split_far - blend_band)) / blend_band, 0.0, 1.0);
            float next_shadow = gsSampleCascadeShadow(c + 1, cascade_count, world_pos, N, L);
            shadow = mix(shadow, next_shadow, t);
        }
    }

    float dist_fade = 1.0 - smoothstep(max_dist * 0.88, max_dist, view_z);
    float strength = clamp(u_shadow_options.y, 0.0, 1.0);
    return mix(1.0, mix(1.0, shadow, strength), dist_fade);
}

vec3 gsEvaluateLocalLight(int idx, PbrSurface surface, vec3 world_pos)
{
    int safe_idx = clamp(idx, 0, GS_MAX_LIGHTS - 1);
    GpuLight light = u_lights[safe_idx];
    if (light.type_params.w < 0.5)
        return vec3(0.0);

    int type = int(light.type_params.x + 0.5);
    if (type == GS_LIGHT_DIRECTIONAL)
        return vec3(0.0);

    vec3 delta = light.position_range.xyz - world_pos;
    float dist = max(length(delta), 1e-4);
    float range = light.position_range.w;
    if (range > 0.0 && dist >= range)
        return vec3(0.0);

    vec3 L = delta / dist;
    float attenuation = gsDistanceAttenuation(dist, range);
    if (type == GS_LIGHT_SPOT)
    {
        attenuation *= gsSpotAttenuation(light.direction_cone.xyz, delta,
                                         light.type_params.y, light.type_params.z);
    }
    vec3 radiance = light.color_intensity.rgb * light.color_intensity.a * attenuation;
    return GS_LIGHT_EVAL(surface, L, radiance, u_material_extra, u_material_color2);
}

vec3 gsHeatmapColor(float t)
{
    vec3 c0 = vec3(0.08, 0.14, 0.55);
    vec3 c1 = vec3(0.05, 0.72, 0.88);
    vec3 c2 = vec3(0.18, 0.88, 0.30);
    vec3 c3 = vec3(0.98, 0.82, 0.12);
    vec3 c4 = vec3(0.95, 0.18, 0.14);
    if (t < 0.25) return mix(c0, c1, t * 4.0);
    if (t < 0.50) return mix(c1, c2, (t - 0.25) * 4.0);
    if (t < 0.75) return mix(c2, c3, (t - 0.50) * 4.0);
    return mix(c3, c4, clamp((t - 0.75) * 4.0, 0.0, 1.0));
}

#ifdef GS_MESHLET
vec3 gsMeshletClusterColor(float id)
{
    uint h = uint(max(id, 0.0) + 0.5) * 747796405u + 2891336453u;
    h = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
    h = (h >> 22u) ^ h;
    float r = float(h & 255u) / 255.0;
    float g = float((h >> 8u) & 255u) / 255.0;
    float b = float((h >> 16u) & 255u) / 255.0;
    // Lift saturation and avoid dark/muddy clusters so every 64v/124t patch pops clearly
    vec3 c = vec3(r, g, b) * 0.72 + vec3(0.22);
    return c * c; // approximate sRGB -> linear
}

#endif

void main()
{
    //------------------------------------------------------------------
    // Material gathering
    //------------------------------------------------------------------
    vec4 base_color = u_base_color_factor;
    if (u_texture_mask.x > 0.5)
    {
#if defined(GS_VIRTUAL) || (defined(GS_ADVANCED) && !defined(GS_MESHLET))
#ifdef GS_ADVANCED
        if (u_texture_mask.x > 1.5)
#endif
        {
            // Page table shares the atlas binding. Fetch its bytes at the texel centre.
            vec2 sizePx = vec2(textureSize(u_base_color, 0));
            vec2 uv = fract(v_uv0);
            vec2 indexUV = (floor(uv * 64.0) + 0.5) / sizePx;
            vec4 page = floor(textureLod(u_base_color, indexUV, 0.0) * 255.0 + 0.5);
            vec2 localUV = fract(uv * page.z);
            vec2 pixel = page.xy * 128.0 + vec2(1.0, 65.0) + localUV * 126.0;
            vec4 albedo = textureLod(u_base_color, pixel / sizePx, 0.0);
            albedo.rgb = mix(albedo.rgb / 12.92, pow((albedo.rgb + 0.055) / 1.055, vec3(2.4)),
                             step(vec3(0.04045), albedo.rgb));
            if (page.w > 0.5) {
                vec2 border = min(localUV, 1.0 - localUV);
                float line = 1.0 - smoothstep(0.003, 0.012, min(border.x, border.y));
                albedo.rgb = mix(albedo.rgb, vec3(1.0, 0.31, 0.02), line);
            }
            base_color *= albedo;
        }
#ifdef GS_ADVANCED
        else
            base_color *= texture(u_base_color, v_uv0);
#endif
#else
        base_color *= texture(u_base_color, v_uv0);
#endif
    }

    float metallic = u_material_params0.x;
    float roughness = u_material_params0.y;
    if (u_texture_mask.y > 0.5)
    {
        // glTF convention: G = roughness, B = metallic
        vec4 mr = texture(u_metallic_roughness, v_uv0);
        metallic *= mr.b;
        roughness *= mr.g;
    }

    float occlusion = 1.0;
    if (u_texture_mask.w > 0.5)
    {
        float ao = texture(u_occlusion, v_uv0).r;
        occlusion = mix(1.0, ao, u_material_params0.w);
    }

    vec3 emissive = u_emissive_factor.rgb * u_emissive_factor.a;
    if (u_material_extra.x > 0.5)
        emissive *= texture(u_emissive, v_uv0).rgb;

    // Alpha handling ---------------------------------------------------
    float alpha = base_color.a;
    int alpha_mode = int(u_material_params1.y + 0.5);
    if (alpha_mode == GS_ALPHA_MASK && alpha < u_material_params1.x)
        discard;

    //------------------------------------------------------------------
    // Geometry
    //------------------------------------------------------------------
    vec3 N = normalize(v_normal);
    if (u_texture_mask.z > 0.5)
    {
        vec3 T = normalize(v_tangent.xyz - N * dot(N, v_tangent.xyz));
        vec3 B = cross(N, T) * v_tangent.w;
        vec3 n_ts = texture(u_normal, v_uv0).xyz * 2.0 - 1.0;
        n_ts.xy *= u_material_params0.z;
        N = normalize(mat3(T, B, N) * n_ts);
    }
    vec3 V = normalize(u_camera_position.xyz - v_world_position);
    // Two sided materials flip the normal towards the viewer.
    if (u_material_params1.z > 0.5 && dot(N, V) < 0.0)
        N = -N;

#ifdef GS_MATERIAL_GRAPH
    gsApplyGraph(N, V, base_color.rgb, emissive, roughness, metallic);
#endif
    int shading_model = int(u_material_params1.w + 0.5);
    if (shading_model == GS_SHADING_UNLIT)
    {
        // Unlit: base colour (x texture) + emissive, no lights, no IBL.
        out_color = vec4(max(base_color.rgb * occlusion + emissive, vec3(0.0)), alpha);
#ifdef GS_SURFACE_LAYER
        out_color = gsSurfaceEffect(out_color, N, v_local, v_world_position);
#endif
        return;
    }

    PbrSurface surface = gsMakeSurface(N, V, base_color.rgb, metallic, roughness,
                                       occlusion, emissive, shading_model);

#ifdef GS_ADVANCED
#ifdef GS_PHYSICAL_MAPS
#ifdef GS_SURFACE_LAYER
    // Cloth / SSS reuse the lit extension fields for their own parameters.
    if (shading_model > GS_SHADING_BLINN_PHONG)
    {
        gsExt = u_material_extra;
        gsOptical = u_material_color2;
        gsCoatN = N;
        gsSheen = vec4(0.0);
    }
    else
#endif
    gsGatherPhysical(N, V);
    vec4 optical = gsOptical;
    vec4 lobes = gsExt;
    vec3 coatN = gsCoatN;
#else
    vec4 optical = u_material_color2;
    vec4 lobes = u_material_extra;
    vec3 coatN = N;
#endif
    bool lit = shading_model == GS_SHADING_COOK_TORRANCE || shading_model == GS_SHADING_BLINN_PHONG;
    float transmission = lit ? lobes.w : 0.0;
    float coat = lit ? lobes.y : 0.0;
    float eta = lit ? optical.x : 1.5;
    if (lit)
    {
        float f = (eta - 1.0) / (eta + 1.0);
        surface.F0 = mix(vec3(f * f), surface.albedo, surface.metallic);
        surface.albedo *= 1.0 - transmission;
        if (optical.y > 0.0)
            gsBrushT = gsTangent(N, v_tangent, optical.z);
    }
#endif
    vec3 color = vec3(0.0);
    int debug_cascade = -1;
    int tile_local_count = 0;
    vec2 fp_tile_fract = vec2(0.5);

    //------------------------------------------------------------------
    // Direct lights: directional lights (u_lights[0..dir_count-1])
    //------------------------------------------------------------------
    int total_lights = clamp(int(u_light_count_params.x + 0.5), 0, GS_MAX_LIGHTS);
    int dir_lights = clamp(int(u_light_count_params.y + 0.5), 0, total_lights);
    bool use_fp = (u_light_count_params.z > 0.5) && (u_fp_grid_params.y > 0.5) && (u_fp_grid_params.z > 0.5);

    for (int i = 0; i < GS_MAX_LIGHTS; ++i)
    {
        if (i >= dir_lights)
            break;
        GpuLight light = u_lights[i];
        if (light.type_params.w < 0.5)
            continue;

        vec3 light_dir = light.direction_cone.xyz;
        if (dot(light_dir, light_dir) < 1e-8)
            light_dir = vec3(0.0, -1.0, 0.0);
        vec3 L = -normalize(light_dir);
        vec3 radiance = light.color_intensity.rgb * light.color_intensity.a;
        float shadow_factor = 1.0;
        if (i == 0)
        {
            int cascade_idx = -1;
            shadow_factor = gsShadowFactor(v_world_position, N, L, cascade_idx);
            debug_cascade = cascade_idx;
        }
        color += GS_LIGHT_EVAL(surface, L, radiance * shadow_factor, u_material_extra, u_material_color2);
    }

    //------------------------------------------------------------------
    // Direct lights: local point & spot lights (Forward+ tiled or fallback)
    //------------------------------------------------------------------
    if (total_lights > dir_lights)
    {
        if (use_fp)
        {
            vec4 fp_clip = u_view_projection * vec4(v_world_position, 1.0);
            vec2 fp_uv = clamp((fp_clip.xy / max(abs(fp_clip.w), 1e-5)) * 0.5 + 0.5, vec2(0.0), vec2(0.99999));
            float tile_size = max(u_fp_grid_params.x, 1.0);
            float tiles_x = max(u_fp_grid_params.y, 1.0);
            float tiles_y = max(u_fp_grid_params.z, 1.0);
            vec2 tile_f = fp_uv * u_viewport_params.xy / tile_size;
            fp_tile_fract = fract(tile_f);
            int tx = clamp(int(floor(tile_f.x)), 0, int(tiles_x) - 1);
            int ty = clamp(int(floor(tile_f.y)), 0, int(tiles_y) - 1);
            float grid_w = tiles_x * 8.0;
            float v_coord = (float(ty) + 0.5) / tiles_y;
            float base_x = float(tx * 8);

            vec4 header = textureLod(u_light_grid, vec2((base_x + 0.5) / grid_w, v_coord), 0.0);
            tile_local_count = clamp(int(header.r * 255.0 + 0.5), 0, 31);

            for (int k = 0; k < 8; ++k)
            {
                int slot_base = k * 4;
                if (slot_base > tile_local_count)
                    break;
                vec4 pack = (k == 0)
                                ? header
                                : textureLod(u_light_grid, vec2((base_x + float(k) + 0.5) / grid_w, v_coord), 0.0);
                int idx0 = int(pack.r * 255.0 + 0.5);
                int idx1 = int(pack.g * 255.0 + 0.5);
                int idx2 = int(pack.b * 255.0 + 0.5);
                int idx3 = int(pack.a * 255.0 + 0.5);
                if (k > 0 && slot_base <= tile_local_count)
                    color += gsEvaluateLocalLight(idx0, surface, v_world_position);
                if (slot_base + 1 <= tile_local_count)
                    color += gsEvaluateLocalLight(idx1, surface, v_world_position);
                if (slot_base + 2 <= tile_local_count)
                    color += gsEvaluateLocalLight(idx2, surface, v_world_position);
                if (slot_base + 3 <= tile_local_count)
                    color += gsEvaluateLocalLight(idx3, surface, v_world_position);
            }
        }
        else
        {
            for (int i = 0; i < GS_MAX_LIGHTS; ++i)
            {
                int idx = dir_lights + i;
                if (idx >= total_lights)
                    break;
                color += gsEvaluateLocalLight(idx, surface, v_world_position);
            }
            tile_local_count = total_lights - dir_lights;
        }
    }

    //------------------------------------------------------------------
    // Ambient term (flat, non IBL)
    //------------------------------------------------------------------
#ifdef GS_ADVANCED
    vec3 direct = color;
    color = vec3(0.0);
#endif
    color += u_ambient_color.rgb * u_ambient_color.w * surface.albedo * surface.ao;

    //------------------------------------------------------------------
    // Indirect light (IBL, split sum)
    //------------------------------------------------------------------
    vec3 R = reflect(-V, N);
#ifdef GS_ADVANCED
    if (lit && optical.y > 0.0)
    {
        // Bend the reflection towards the normal of a cylinder aligned with the brush.
        vec3 bent = V - gsBrushT * dot(gsBrushT, V);
        float weight = optical.y * (1.0 - surface.roughness);
        if (dot(bent, bent) > 1e-6)
            R = reflect(-V, normalize(mix(N, normalize(bent), weight)));
    }
    float coatF = coat * gsFresnelSchlick(max(dot(coatN, V), 0.0), vec3(0.04)).r;
    bool indexMatched = eta == 1.0 && surface.metallic == 0.0;
#endif
    vec3 irradiance;
    vec3 prefiltered;
    vec2 brdf;
    float NoV = max(dot(N, V), 1e-5);

    // u_ibl_params.x = indirect lighting enabled
    // u_ibl_params.z = sky mode (>=2 means the cubemaps are baked and usable)
    if (u_ibl_params.x > 0.5)
    {
        if (u_ibl_params.z > 1.5)
        {
            irradiance = texture(u_irradiance_map, N).rgb;
            float mip_levels = max(u_ibl_params.y, 1.0);
            float lod = surface.roughness * (mip_levels - 1.0);
            prefiltered = textureLod(u_prefilter_map, R, lod).rgb;
            brdf = texture(u_brdf_lut, vec2(NoV, surface.roughness)).rg;
        }
        else
        {
            // No baked IBL yet: fall back to the analytic procedural sky so the
            // scene is never pure black while assets are loading.
            irradiance = gsProceduralSky(N);
            prefiltered = gsProceduralSky(R);
            brdf = gsEnvBRDFApprox(NoV, surface.roughness);
        }
#ifdef GS_ADVANCED
        if (indexMatched)
            color += irradiance * surface.albedo * surface.ao * u_env_params.x;
        else
#endif
            color += gsEvaluateIBL(surface, irradiance, prefiltered, brdf) * u_env_params.x;
#ifdef GS_PHYSICAL_MAPS
        float rim = pow(1.0 - min(NoV, 1.0), 3.0);
        color += gsSheen.rgb * irradiance * rim * (0.25 + 0.5 * gsSheen.a) * surface.ao * u_env_params.x;
#endif
    }

    //------------------------------------------------------------------
    // Transmission, emissive and coat environment reflection
    //------------------------------------------------------------------
#ifdef GS_ADVANCED
    if (transmission > 0.0)
    {
        vec3 fresnel = indexMatched ? vec3(0.0) : gsFresnelSchlick(NoV, surface.F0);
        vec3 through = (vec3(1.0) - fresnel)
                     * (1.0 - surface.metallic) * transmission * base_color.rgb;
#ifdef GS_PHYSICAL_MAPS
        if (u_attenuation.w > 0.0 && optical.w > 0.0)
            through *= pow(clamp(u_attenuation.rgb, vec3(1e-6), vec3(1.0)), vec3(optical.w / u_attenuation.w));
        if (u_map_params.w > 0.5)
#endif
#ifdef GS_TRANSMISSION
        {
            color += through * gsRefractedColor(v_world_position, N, V, eta, surface.roughness, optical.w);
            if (alpha_mode != GS_ALPHA_BLEND) alpha = 1.0;
        }
#endif
#ifdef GS_PHYSICAL_MAPS
        else
#endif
#if !defined(GS_TRANSMISSION) || defined(GS_PHYSICAL_MAPS)
        {
        // A swapchain without a sampleable attachment still supports a thin
        // dielectric via premultiplied, scalar throughput.
        float coverage = alpha_mode == GS_ALPHA_BLEND ? alpha : 1.0;
        alpha = coverage * (1.0 - gsSaturate(gsLuminance(through)) * (1.0 - coatF));
        }
#endif
    }
    color = direct + (color + surface.emissive) * (1.0 - coatF);
    if (coat > 0.0 && u_ibl_params.x > 0.5)
    {
        float r = max(lobes.z, GS_MIN_ROUGHNESS);
        vec3 coatR = reflect(-V, coatN);
        vec3 env = u_ibl_params.z > 1.5
                 ? textureLod(u_prefilter_map, coatR, r * max(u_ibl_params.y - 1.0, 0.0)).rgb
                 : gsProceduralSky(coatR);
        vec2 ab = gsEnvBRDFApprox(max(dot(coatN, V), 1e-5), r);
        color += coat * env * (0.04 * ab.x + ab.y) * surface.ao * u_env_params.x;
    }
#ifdef GS_PHYSICAL_MAPS
    if (u_map_params.w < 0.5 && transmission > 0.0 && alpha_mode == GS_ALPHA_BLEND) color *= base_color.a;
#elif !defined(GS_TRANSMISSION)
    if (transmission > 0.0 && alpha_mode == GS_ALPHA_BLEND) color *= base_color.a;
#endif
#else
    color += surface.emissive;
#endif

    //------------------------------------------------------------------
    // Optional debug visualizations (CSM cascades / Forward+ tile heatmap)
    //------------------------------------------------------------------
    if (u_shadow_options.w > 0.5 && u_shadow_params.x > 0.5)
    {
        vec3 cascade_tint = vec3(0.35, 0.45, 0.65);
        if (debug_cascade == 0) cascade_tint = vec3(0.15, 0.95, 0.35);
        else if (debug_cascade == 1) cascade_tint = vec3(0.98, 0.85, 0.15);
        else if (debug_cascade == 2) cascade_tint = vec3(1.00, 0.45, 0.12);
        else if (debug_cascade == 3) cascade_tint = vec3(0.90, 0.20, 0.88);
        color = mix(color, cascade_tint * max(gsLuminance(color) + 0.35, 0.4), 0.42);
    }

    if (u_light_count_params.w > 0.5)
    {
        float heat = clamp(float(tile_local_count) / 10.0, 0.0, 1.0);
        vec3 heat_col = gsHeatmapColor(heat);
        float edge = (fp_tile_fract.x < 0.05 || fp_tile_fract.y < 0.05) ? 0.18 : 0.0;
        color = mix(color, heat_col * 1.15 + vec3(edge), 0.58);
    }

#ifdef GS_MESHLET
    int meshlet_debug = int(v_meshlet_info.z + 0.5);
    if (meshlet_debug == 1)
    {
        vec3 cluster = gsMeshletClusterColor(v_meshlet_info.x);
        float ndv = clamp(abs(dot(N, V)), 0.0, 1.0);
        float shade = 0.32 + 0.68 * (0.55 * ndv + 0.45 * max(dot(N, normalize(vec3(0.45, 0.8, 0.35))), 0.0));
        color = cluster * shade * 1.15;
    }
    else if (meshlet_debug == 2)
    {
        // Exact per-meshlet normal-cone backface culling heatmap (ACES/linear calibrated):
        //   slate blue : cone culling disabled (wide cone / double-sided / mirrored scale)
        //   green      : safe front-facing (cone_ratio ~ 0)
        //   yellow     : approaching silhouette / grazing (cone_ratio ~ 0.55)
        //   orange     : near culling cliff, barely surviving (cone_ratio -> 1.0)
        //   vivid red  : cone_ratio >= 1.0 (exact culled set: dot(v, axis) >= cutoff*dist + radius)
        float cone_valid = v_meshlet_info.y;
        float cone_ratio = v_meshlet_info.w;
        vec3 heat;
        if (cone_valid < 0.5)
        {
            heat = gsSrgbToLinear(vec3(0.34, 0.56, 0.84));
        }
        else if (cone_ratio >= 1.0)
        {
            heat = gsSrgbToLinear(vec3(0.98, 0.08, 0.10)) * 1.2;
        }
        else
        {
            float r = clamp(cone_ratio, 0.0, 1.0);
            vec3 c_front = vec3(0.08, 0.76, 0.22);
            vec3 c_mid   = vec3(0.98, 0.80, 0.08);
            vec3 c_edge  = vec3(0.98, 0.36, 0.05);
            vec3 srgb_heat = (r < 0.55)
                ? mix(c_front, c_mid, r / 0.55)
                : mix(c_mid, c_edge, (r - 0.55) / 0.45);
            heat = gsSrgbToLinear(srgb_heat);
        }
        float ndv = clamp(abs(dot(N, V)), 0.0, 1.0);
        float shade = 0.48 + 0.52 * (0.55 * ndv + 0.45 * max(dot(N, normalize(vec3(0.45, 0.8, 0.35))), 0.0));
        color = heat * shade;
    }
#endif
    out_color = vec4(max(color, vec3(0.0)), alpha);
#ifdef GS_SURFACE_LAYER
    out_color = gsSurfaceEffect(out_color, N, v_local, v_world_position);
#endif
}
